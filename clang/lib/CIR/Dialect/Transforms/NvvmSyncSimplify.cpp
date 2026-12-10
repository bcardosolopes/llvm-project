//===- NvvmSyncSimplify.cpp - Simplify NVPTX barriers, votes & shuffles ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// On NVPTX modules (gated on `llvm::Triple::isNVPTX()`), simplifies NVVM
// synchronization, vote, and shuffle intrinsics:
// 1. Demotes constant-predicate CTA reduction barriers (`nvvm.barrier0.{and,or,
//    popc}`, `nvvm.barrier.cta.red.{and,or,popc}{.aligned}.all`) to plain CTA
//    sync barriers while folding their known scalar result.
// 2. Simplifies legacy non-sync warp votes (`nvvm.vote.{all,any,uni,ballot}`,
//    keeping `ballot(true)` conservative) and zero-offset non-sync warp
//    shuffles (`nvvm.shfl.{bfly,up,down}.{i32,f32}`). Strictly leaves `.sync`
//    warp ops (`nvvm.vote.*.sync`, `nvvm.shfl.sync.*`) untouched because on
//    sm_70+ threads may rendezvous across distinct instructions with the same
//    mask/qualifiers.
// 3. Eliminates back-to-back redundant full-CTA barriers whose FIRST barrier is
//    aligned (`nvvm.barrier.cta.sync.aligned.all` / `nvvm.barrier0`) and
//    dominated `nvvm.membar.{cta,gl,sys}` fences in the same straight-line
//    block when separated strictly by pure thread-local operations (never
//    merging two non-aligned `barrier.cta.sync.all` or two `bar.warp.sync`,
//    and never across shared/global/escaped memory, calls, control flow,
//    atomics, volatiles, or clock/timer reads).
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/Builders.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/TargetParser/Triple.h"

#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_NVVMSYNCSIMPLIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

std::optional<llvm::APInt> getConstInt(Value v) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  if (auto ia = dyn_cast<cir::IntAttr>(cst.getValue()))
    return ia.getValue();
  return std::nullopt;
}

std::optional<bool> getConstBool(Value v) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  if (auto ba = dyn_cast<cir::BoolAttr>(cst.getValue()))
    return ba.getValue();
  if (auto ia = dyn_cast<cir::IntAttr>(cst.getValue()))
    return !ia.getValue().isZero();
  return std::nullopt;
}

Value makeScalarConst(OpBuilder &b, Location loc, Type ty, int64_t val) {
  if (isa<cir::BoolType>(ty))
    return cir::ConstantOp::create(b, loc,
                                   cir::BoolAttr::get(b.getContext(), val != 0))
        .getResult();
  if (auto it = dyn_cast<cir::IntType>(ty))
    return cir::ConstantOp::create(b, loc, cir::IntAttr::get(it, val))
        .getResult();
  return {};
}

/// True for NVPTX special-register intrinsics that are invariant thread/block
/// geometry identifiers (strictly excluding time-dependent registers such as
/// `clock`, `clock64`, `globaltimer`, and performance counters `pm*`).
bool isGeometrySregIntrinsic(llvm::StringRef name) {
  return name == "nvvm.read.ptx.sreg.tid.x" ||
         name == "nvvm.read.ptx.sreg.tid.y" ||
         name == "nvvm.read.ptx.sreg.tid.z" ||
         name == "nvvm.read.ptx.sreg.ntid.x" ||
         name == "nvvm.read.ptx.sreg.ntid.y" ||
         name == "nvvm.read.ptx.sreg.ntid.z" ||
         name == "nvvm.read.ptx.sreg.ctaid.x" ||
         name == "nvvm.read.ptx.sreg.ctaid.y" ||
         name == "nvvm.read.ptx.sreg.ctaid.z" ||
         name == "nvvm.read.ptx.sreg.nctaid.x" ||
         name == "nvvm.read.ptx.sreg.nctaid.y" ||
         name == "nvvm.read.ptx.sreg.nctaid.z" ||
         name == "nvvm.read.ptx.sreg.laneid" ||
         name == "nvvm.read.ptx.sreg.warpsize" ||
         name == "nvvm.read.ptx.sreg.lanemask.eq" ||
         name == "nvvm.read.ptx.sreg.lanemask.le" ||
         name == "nvvm.read.ptx.sreg.lanemask.lt" ||
         name == "nvvm.read.ptx.sreg.lanemask.ge" ||
         name == "nvvm.read.ptx.sreg.lanemask.gt";
}

/// Returns true iff `alloca` never escapes (used solely by direct non-volatile,
/// non-atomic loads/stores, address-arithmetic sub-offsets that themselves do
/// not escape, lifetime markers, and debug ops).
bool isNonEscapingLocalAlloca(cir::AllocaOp alloca) {
  // Only default/private address space allocas are thread-local.
  if (auto pt = dyn_cast<cir::PointerType>(alloca.getType())) {
    if (pt.getAddrSpace())
      return false;
  } else {
    return false;
  }
  SmallVector<Value, 8> worklist{alloca.getResult()};
  DenseSet<Value> visited;
  while (!worklist.empty()) {
    Value cur = worklist.pop_back_val();
    if (!visited.insert(cur).second)
      continue;
    for (Operation *u : cir::nonDebugUsers(cur)) {
      if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
        continue;
      if (auto ld = dyn_cast<cir::LoadOp>(u)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        continue;
      }
      if (auto st = dyn_cast<cir::StoreOp>(u)) {
        // Must be the store destination, NOT the stored value (which escapes).
        if (st.getAddr() != cur || st.getValue() == cur || st.getIsVolatile() ||
            st.getMemOrder())
          return false;
        continue;
      }
      if (isa<cir::GetMemberOp, cir::PtrStrideOp, cir::BaseClassAddrOp,
              cir::DerivedClassAddrOp>(u)) {
        for (Value r : u->getResults())
          worklist.push_back(r);
        continue;
      }
      if (auto cast = dyn_cast<cir::CastOp>(u)) {
        if (cast.getKind() == cir::CastKind::bitcast ||
            cast.getKind() == cir::CastKind::array_to_ptrdecay) {
          worklist.push_back(cast.getResult());
          continue;
        }
      }
      return false;
    }
  }
  return true;
}

/// Traces `addr` back to its underlying `cir.alloca` through pure offset/cast
/// ops, returning nullptr if it does not originate from an `alloca`.
cir::AllocaOp traceLocalAlloca(Value addr) {
  for (unsigned depth = 0; depth < 8; ++depth) {
    if (auto a = addr.getDefiningOp<cir::AllocaOp>())
      return a;
    if (auto gm = addr.getDefiningOp<cir::GetMemberOp>()) {
      addr = gm.getAddr();
      continue;
    }
    if (auto ps = addr.getDefiningOp<cir::PtrStrideOp>()) {
      addr = ps.getBase();
      continue;
    }
    if (auto bca = addr.getDefiningOp<cir::BaseClassAddrOp>()) {
      addr = bca.getDerivedAddr();
      continue;
    }
    if (auto dca = addr.getDefiningOp<cir::DerivedClassAddrOp>()) {
      addr = dca.getBaseAddr();
      continue;
    }
    if (auto c = addr.getDefiningOp<cir::CastOp>();
        c && (c.getKind() == cir::CastKind::bitcast ||
              c.getKind() == cir::CastKind::array_to_ptrdecay)) {
      addr = c.getSrc();
      continue;
    }
    return {};
  }
  return {};
}

BlockArgument
traceNoAliasKernelParam(Value addr, cir::FuncOp fn,
                        const DenseSet<Operation *> &privateAllocas) {
  if (fn.getBody().empty()) // debug-ops: entry block check
    return {};
  Block &entry = fn.getBody().front();
  for (unsigned depth = 0; depth < 16; ++depth) {
    if (auto barg = dyn_cast<BlockArgument>(addr)) {
      if (barg.getOwner() == &entry &&
          fn.getArgAttr(barg.getArgNumber(), "cir.noalias"))
        return barg;
      return {};
    }
    if (auto ld = addr.getDefiningOp<cir::LoadOp>();
        ld && !ld.getIsVolatile() && !ld.getMemOrder()) {
      auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || !privateAllocas.contains(slot.getOperation()))
        return {};
      Value stored;
      for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
        if (auto st = dyn_cast<cir::StoreOp>(u)) {
          if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
              st.getMemOrder() || stored)
            return {};
          stored = st.getValue();
        }
      }
      if (!stored)
        return {};
      addr = stored;
      continue;
    }
    if (auto ps = addr.getDefiningOp<cir::PtrStrideOp>()) {
      addr = ps.getBase();
      continue;
    }
    if (auto ge = addr.getDefiningOp<cir::GetElementOp>()) {
      addr = ge.getBase();
      continue;
    }
    if (auto gm = addr.getDefiningOp<cir::GetMemberOp>()) {
      addr = gm.getAddr();
      continue;
    }
    if (auto bca = addr.getDefiningOp<cir::BaseClassAddrOp>()) {
      addr = bca.getDerivedAddr();
      continue;
    }
    if (auto dca = addr.getDefiningOp<cir::DerivedClassAddrOp>()) {
      addr = dca.getBaseAddr();
      continue;
    }
    if (auto c = addr.getDefiningOp<cir::CastOp>();
        c && (c.getKind() == cir::CastKind::bitcast ||
              c.getKind() == cir::CastKind::array_to_ptrdecay)) {
      addr = c.getSrc();
      continue;
    }
    return {};
  }
  return {};
}

struct NoAliasParamInfo {
  DenseSet<Value> readOnlyParams;
  DenseMap<Value, SmallVector<Operation *, 4>> writeOnlyParamStores;
};

NoAliasParamInfo
classifyNoAliasParams(cir::FuncOp fn,
                      const DenseSet<Operation *> &privateAllocas) {
  NoAliasParamInfo info;
  if (fn.getCallingConv() != cir::CallingConv::PTXKernel ||
      fn.getBody().empty()) // debug-ops: entry block check
    return info;
  Block &entry = fn.getBody().front();
  for (BlockArgument arg : entry.getArguments()) {
    if (!isa<cir::PointerType>(arg.getType()) ||
        !fn.getArgAttr(arg.getArgNumber(), "cir.noalias"))
      continue;
    bool sawLoad = false;
    bool sawStore = false;
    bool escaped = false;
    SmallVector<Operation *, 4> stores;
    SmallVector<Value, 16> worklist{arg};
    DenseSet<Value> visited;
    visited.insert(arg);
    while (!worklist.empty() && !escaped) {
      Value cur = worklist.pop_back_val();
      for (Operation *u : cir::nonDebugUsers(cur)) {
        if (auto ld = dyn_cast<cir::LoadOp>(u)) {
          if (ld.getAddr() != cur || ld.getIsVolatile() || ld.getMemOrder()) {
            escaped = true;
            break;
          }
          sawLoad = true;
        } else if (auto st = dyn_cast<cir::StoreOp>(u)) {
          if (st.getIsVolatile() || st.getMemOrder()) {
            escaped = true;
            break;
          }
          if (st.getAddr() == cur) {
            sawStore = true;
            stores.push_back(st);
          } else if (st.getValue() == cur) {
            auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            if (!slot || !privateAllocas.contains(slot.getOperation())) {
              escaped = true;
              break;
            }
            unsigned nStores = 0;
            for (Operation *su : cir::nonDebugUsers(slot.getResult())) {
              if (auto sst = dyn_cast<cir::StoreOp>(su)) {
                if (sst.getAddr() != slot.getResult() || sst.getIsVolatile() ||
                    sst.getMemOrder() || ++nStores > 1) {
                  escaped = true;
                  break;
                }
              } else if (auto sld = dyn_cast<cir::LoadOp>(su)) {
                if (sld.getIsVolatile() || sld.getMemOrder()) {
                  escaped = true;
                  break;
                }
                if (visited.insert(sld.getResult()).second)
                  worklist.push_back(sld.getResult());
              } else if (!isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(su)) {
                escaped = true;
                break;
              }
            }
          } else {
            escaped = true;
            break;
          }
        } else if (auto ps = dyn_cast<cir::PtrStrideOp>(u)) {
          if (ps.getBase() != cur) {
            escaped = true;
            break;
          }
          if (visited.insert(ps.getResult()).second)
            worklist.push_back(ps.getResult());
        } else if (auto ge = dyn_cast<cir::GetElementOp>(u)) {
          if (ge.getBase() != cur) {
            escaped = true;
            break;
          }
          if (visited.insert(ge.getResult()).second)
            worklist.push_back(ge.getResult());
        } else if (auto gm = dyn_cast<cir::GetMemberOp>(u)) {
          if (gm.getAddr() != cur) {
            escaped = true;
            break;
          }
          if (visited.insert(gm.getResult()).second)
            worklist.push_back(gm.getResult());
        } else if (auto bca = dyn_cast<cir::BaseClassAddrOp>(u)) {
          if (visited.insert(bca.getResult()).second)
            worklist.push_back(bca.getResult());
        } else if (auto dca = dyn_cast<cir::DerivedClassAddrOp>(u)) {
          if (visited.insert(dca.getResult()).second)
            worklist.push_back(dca.getResult());
        } else if (auto c = dyn_cast<cir::CastOp>(u);
                   c && (c.getKind() == cir::CastKind::bitcast ||
                         c.getKind() == cir::CastKind::array_to_ptrdecay)) {
          if (visited.insert(c.getResult()).second)
            worklist.push_back(c.getResult());
        } else {
          escaped = true;
          break;
        }
      }
    }
    if (escaped)
      continue;
    if (sawLoad && !sawStore)
      info.readOnlyParams.insert(arg);
    else if (sawStore && !sawLoad)
      info.writeOnlyParamStores[arg] = std::move(stores);
  }
  return info;
}

/// True when `op` is strictly thread-local with zero cross-thread memory
/// visibility, zero control-flow divergence, and zero time-dependent side
/// effects, so it cannot observe or require a barrier between two identical
/// straight-line barriers/fences.
bool isBarrierTransparentOp(Operation *op, cir::FuncOp fn,
                            const DenseSet<Operation *> &privateAllocas,
                            const NoAliasParamInfo &noAlias) {
  if (op->getNumRegions() != 0)
    return false;
  if (cir::isDebugOp(op))
    return true;
  if (isa<cir::GetGlobalOp>(op))
    return isMemoryEffectFree(op);
  if (isa<cir::ConstantOp, cir::AllocaOp, cir::BinOp, cir::UnaryOp,
          cir::ShiftOp, cir::CmpOp, cir::CastOp, cir::SelectOp,
          cir::GetElementOp, cir::GetMemberOp, cir::PtrStrideOp,
          cir::BaseClassAddrOp, cir::DerivedClassAddrOp, cir::LifetimeStartOp,
          cir::LifetimeEndOp, cir::ExpectOp, cir::YieldOp>(op))
    return true;
  if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op))
    return intr.getNumOperands() == 0 &&
           isGeometrySregIntrinsic(intr.getIntrinsicName());
  if (auto ld = dyn_cast<cir::LoadOp>(op)) {
    if (ld.getIsVolatile() || ld.getMemOrder())
      return false;
    cir::AllocaOp base = traceLocalAlloca(ld.getAddr());
    if (base && privateAllocas.contains(base.getOperation()))
      return true;
    if (!noAlias.readOnlyParams.empty()) {
      BlockArgument param =
          traceNoAliasKernelParam(ld.getAddr(), fn, privateAllocas);
      if (param && noAlias.readOnlyParams.contains(param))
        return true;
    }
    return false;
  }
  if (auto st = dyn_cast<cir::StoreOp>(op)) {
    if (st.getIsVolatile() || st.getMemOrder())
      return false;
    cir::AllocaOp base = traceLocalAlloca(st.getAddr());
    return base && privateAllocas.contains(base.getOperation());
  }
  return false;
}

unsigned membarLevel(llvm::StringRef name) {
  if (name == "nvvm.membar.cta")
    return 1;
  if (name == "nvvm.membar.gl")
    return 2;
  if (name == "nvvm.membar.sys")
    return 3;
  return 0;
}

struct CtaSyncAll {
  bool aligned = false;
  int64_t id = 0;
};

/// True when `intr` has no non-void result: MLIR lit tests often write 0
/// results (`-> ()`), while ClangIR's real CUDA frontend emits 1 `!cir.void`
/// result (`-> !void`). Erasing requires `use_empty()` as well.
bool isVoidIntrinsicResult(cir::LLVMIntrinsicCallOp intr) {
  if (intr.getNumResults() == 0)
    return true;
  return intr.getNumResults() == 1 &&
         isa<cir::VoidType>(intr.getResult().getType());
}

std::optional<CtaSyncAll> classifyCtaSyncAll(cir::LLVMIntrinsicCallOp intr) {
  if (!isVoidIntrinsicResult(intr))
    return std::nullopt;
  llvm::StringRef name = intr.getIntrinsicName();
  if (name == "nvvm.barrier0" && intr.getNumOperands() == 0)
    return CtaSyncAll{/*aligned=*/true, /*id=*/0};
  if ((name == "nvvm.barrier.cta.sync.aligned.all" ||
       name == "nvvm.barrier.cta.sync.all") &&
      intr.getNumOperands() == 1) {
    if (auto id = getConstInt(intr.getOperand(0)))
      return CtaSyncAll{name == "nvvm.barrier.cta.sync.aligned.all",
                        id->getSExtValue()};
  }
  return std::nullopt;
}

struct NvvmSyncSimplifyPass
    : public impl::NvvmSyncSimplifyBase<NvvmSyncSimplifyPass> {
  void runOnOperation() override {
    ModuleOp mod = getOperation();
    auto tripleAttr =
        mod->getAttrOfType<StringAttr>(cir::CIRDialect::getTripleAttrName());
    if (!tripleAttr || !llvm::Triple(tripleAttr.getValue()).isNVPTX())
      return;

    OpBuilder builder(mod.getContext());

    mod.walk([&](cir::FuncOp fn) {
      if (fn.isDeclaration() || fn.getBody().empty() ||
          fn.getOptNone() || // debug-ops: empty function body check
          cir::findUnmodeledControlFlow(fn))
        return;

      // Step 1: Demote constant-predicate CTA reduction barriers and simplify
      // constant-predicate warp votes / zero-offset warp shuffles.
      SmallVector<Operation *> toErase;
      fn.getBody().walk([&](cir::LLVMIntrinsicCallOp intr) {
        llvm::StringRef name = intr.getIntrinsicName();
        builder.setInsertionPoint(intr);

        // 1a. Legacy `nvvm.barrier0.{and,or,popc}(i32 pred) -> i32`
        if (intr.getNumOperands() == 1 && intr.getNumResults() == 1 &&
            (name == "nvvm.barrier0.and" || name == "nvvm.barrier0.or" ||
             name == "nvvm.barrier0.popc")) {
          auto pred = getConstBool(intr.getOperand(0));
          if (!pred)
            return;
          if (name == "nvvm.barrier0.popc" && *pred)
            return; // popc(true) equals runtime CTA size; cannot fold.
          int64_t folded = (name == "nvvm.barrier0.popc") ? 0 : (*pred ? 1 : 0);
          Value c = makeScalarConst(builder, intr.getLoc(),
                                    intr.getResult().getType(), folded);
          if (!c)
            return;
          auto i32Ty = cir::IntType::get(builder.getContext(), 32, true);
          Value id0 = cir::ConstantOp::create(builder, intr.getLoc(),
                                              cir::IntAttr::get(i32Ty, 0))
                          .getResult();
          cir::LLVMIntrinsicCallOp::create(
              builder, intr.getLoc(),
              builder.getStringAttr("nvvm.barrier.cta.sync.aligned.all"),
              Type(), ValueRange{id0});
          intr.getResult().replaceAllUsesWith(c);
          toErase.push_back(intr);
          ++numBarriersDemoted;
          return;
        }

        // 1b. `nvvm.barrier.cta.red.{and,or,popc}.aligned.all(%id, pred)`.
        // Strictly `.aligned.all` ONLY: non-aligned `barrier.cta.red.*.all`
        // allows threads to rendezvous on the same barrier id from different
        // instructions with different predicates, so a local constant predicate
        // is NOT CTA-uniform there.
        if (intr.getNumOperands() == 2 && intr.getNumResults() == 1) {
          int kind = 0; // 1=and, 2=or, 3=popc
          if (name == "nvvm.barrier.cta.red.and.aligned.all")
            kind = 1;
          else if (name == "nvvm.barrier.cta.red.or.aligned.all")
            kind = 2;
          else if (name == "nvvm.barrier.cta.red.popc.aligned.all")
            kind = 3;
          if (kind != 0) {
            auto pred = getConstBool(intr.getOperand(1));
            if (!pred)
              return;
            if (kind == 3 && *pred)
              return;
            int64_t folded = (kind == 3) ? 0 : (*pred ? 1 : 0);
            Value c = makeScalarConst(builder, intr.getLoc(),
                                      intr.getResult().getType(), folded);
            if (!c)
              return;
            cir::LLVMIntrinsicCallOp::create(
                builder, intr.getLoc(),
                builder.getStringAttr("nvvm.barrier.cta.sync.aligned.all"),
                Type(), ValueRange{intr.getOperand(0)});
            intr.getResult().replaceAllUsesWith(c);
            toErase.push_back(intr);
            ++numBarriersDemoted;
            return;
          }
        }

        // 1d. Legacy non-sync `nvvm.vote.{all,any,uni,ballot}(c)`
        if (intr.getNumOperands() == 1 && intr.getNumResults() == 1 &&
            (name == "nvvm.vote.all" || name == "nvvm.vote.any" ||
             name == "nvvm.vote.uni" || name == "nvvm.vote.ballot")) {
          auto pred = getConstBool(intr.getOperand(0));
          if (!pred)
            return;
          if (name == "nvvm.vote.ballot" && *pred)
            return;
          int64_t folded = 0;
          if (name == "nvvm.vote.uni")
            folded = 1;
          else if (name == "nvvm.vote.ballot")
            folded = 0;
          else
            folded = *pred ? 1 : 0;
          Value c = makeScalarConst(builder, intr.getLoc(),
                                    intr.getResult().getType(), folded);
          if (!c)
            return;
          intr.getResult().replaceAllUsesWith(c);
          toErase.push_back(intr);
          ++numWarpOpsSimplified;
          return;
        }

        // 1f. Legacy non-sync `nvvm.shfl.{bfly,up,down}.{i32,f32}(v, 0, c)`
        if (intr.getNumOperands() == 3 && intr.getNumResults() == 1 &&
            (name == "nvvm.shfl.bfly.i32" || name == "nvvm.shfl.bfly.f32" ||
             name == "nvvm.shfl.up.i32" || name == "nvvm.shfl.up.f32" ||
             name == "nvvm.shfl.down.i32" || name == "nvvm.shfl.down.f32")) {
          auto off = getConstInt(intr.getOperand(1));
          Value val = intr.getOperand(0);
          if (!off || !off->isZero() ||
              val.getType() != intr.getResult().getType())
            return;
          intr.getResult().replaceAllUsesWith(val);
          toErase.push_back(intr);
          ++numWarpOpsSimplified;
          return;
        }
      });

      for (Operation *op : toErase)
        op->erase();
      toErase.clear();

      // Step 2: Collect non-escaping thread-local allocas, then eliminate
      // back-to-back redundant aligned-first CTA barriers and dominated
      // `nvvm.membar.{cta,gl,sys}` fences across straight-line blocks and
      // structured `cir.scope` / `cir.if` regions.
      DenseSet<Operation *> privateAllocas;
      fn.getBody().walk([&](cir::AllocaOp a) {
        if (isNonEscapingLocalAlloca(a))
          privateAllocas.insert(a.getOperation());
      });

      struct SyncState {
        std::optional<CtaSyncAll> lastCtaSync;
        unsigned lastMembar = 0;
        void clear() {
          lastCtaSync.reset();
          lastMembar = 0;
        }
      };

      NoAliasParamInfo noAlias = classifyNoAliasParams(fn, privateAllocas);

      auto scanBlock = [&](auto &&self, Block &block,
                           SyncState state) -> SyncState {
        for (Operation &op : block) {
          if (auto sc = dyn_cast<cir::ScopeOp>(op)) {
            if (sc.getScopeRegion().hasOneBlock()) {
              state = self(self, sc.getScopeRegion().front(), state);
            } else {
              for (Block &b : sc.getScopeRegion())
                self(self, b, SyncState{});
              state.clear();
            }
            continue;
          }
          if (auto ifOp = dyn_cast<cir::IfOp>(op)) {
            // `nvvm.membar.*` is a single-thread fence with no cross-thread
            // rendezvous, so `lastMembar` safely dominates into `cir.if` arms;
            // CTA barriers NEVER carry into divergent `cir.if` regions.
            SyncState branchIn{/*lastCtaSync=*/std::nullopt, state.lastMembar};
            SyncState thenOut;
            if (ifOp.getThenRegion().hasOneBlock()) {
              thenOut = self(self, ifOp.getThenRegion().front(), branchIn);
            } else {
              for (Block &b : ifOp.getThenRegion())
                self(self, b, SyncState{});
            }
            SyncState elseOut = branchIn;
            if (!ifOp.getElseRegion().empty()) {
              if (ifOp.getElseRegion().hasOneBlock()) {
                elseOut = self(self, ifOp.getElseRegion().front(), branchIn);
              } else {
                for (Block &b : ifOp.getElseRegion())
                  self(self, b, SyncState{});
                elseOut.clear();
              }
            }
            state.lastCtaSync.reset();
            state.lastMembar = std::min(thenOut.lastMembar, elseOut.lastMembar);
            continue;
          }
          if (op.getNumRegions() != 0) {
            for (Region &r : op.getRegions())
              for (Block &b : r)
                self(self, b, SyncState{});
            state.clear();
            continue;
          }

          if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
            if (auto cta = classifyCtaSyncAll(intr)) {
              // Require the FIRST barrier to be `.aligned`: two consecutive
              // non-aligned `barrier.cta.sync.all` ops may match threads at
              // distinct instructions on sm_70+ and must never be merged.
              if (state.lastCtaSync && state.lastCtaSync->aligned &&
                  state.lastCtaSync->id == cta->id &&
                  op.use_empty()) { // debug-uses: void intrinsic result
                toErase.push_back(&op);
                ++numRedundantSyncsRemoved;
                continue;
              }
              // Per PTX ISA memory model, `membar.cta` is `fence.sc.cta`
              // (sequentially consistent total order), whereas a CTA barrier
              // only establishes acquire-release synchronization among
              // participants — so a barrier clears `lastMembar` rather than
              // subsuming a following `membar.cta`.
              state.clear();
              if (cta->aligned)
                state.lastCtaSync = *cta;
              continue;
            }
            if (unsigned ml = membarLevel(intr.getIntrinsicName());
                ml != 0 && intr.getNumOperands() == 0 &&
                isVoidIntrinsicResult(intr)) {
              if (state.lastMembar >= ml &&
                  op.use_empty()) { // debug-uses: void intrinsic result
                toErase.push_back(&op);
                ++numRedundantSyncsRemoved;
                continue;
              }
              state.lastMembar = ml;
              state.lastCtaSync.reset();
              continue;
            }
          }

          if (!isBarrierTransparentOp(&op, fn, privateAllocas, noAlias))
            state.clear();
        }
        return state;
      };

      for (Block &b : fn.getBody())
        scanBlock(scanBlock, b, SyncState{});

      for (Operation *op : toErase)
        op->erase();
      toErase.clear();

      // Step 3 (ptx_kernel only): Dead leading and trailing CTA barriers.
      if (fn.getCallingConv() == cir::CallingConv::PTXKernel &&
          fn.getBody().hasOneBlock()) {
        Block &top = fn.getBody().front();

        // 3a. Leading dead CTA-only barrier/fence (`bar.sync` / `membar.cta`)
        // before any non-transparent op in this CTA (never `membar.gl`/`sys`).
        for (Operation &op : top) {
          if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
            auto cta = classifyCtaSyncAll(intr);
            bool isLeadingDeadCta =
                (cta && cta->aligned &&
                 op.use_empty()) || // debug-uses: void intrinsic result
                (membarLevel(intr.getIntrinsicName()) == 1 &&
                 intr.getNumOperands() == 0 && isVoidIntrinsicResult(intr) &&
                 op.use_empty()); // debug-uses: void intrinsic result
            if (isLeadingDeadCta) {
              toErase.push_back(&op);
              ++numRedundantSyncsRemoved;
              continue;
            }
          }
          if (!isBarrierTransparentOp(&op, fn, privateAllocas, noAlias))
            break;
        }

        // 3b. Trailing dead aligned CTA barrier (`bar.sync`) before kernel
        // exit when every op after it up to `cir.return` (including inside
        // non-loop single-block `cir.if`/`cir.scope` epilogue guards) is either
        // barrier-transparent or a non-volatile/non-atomic store to a strictly
        // post-barrier write-only `noalias` kernel parameter.
        if (isa<cir::ReturnOp>(top.getTerminator())) { // debug-ops: terminator
          SmallVector<Operation *, 32> topOps;
          for (Operation &op : top)
            topOps.push_back(&op);
          DenseSet<Operation *> seenTailStores;
          bool tailClean = true;

          auto checkTailSubtree = [&](auto &&self, Operation *root) -> bool {
            if (cir::isDebugOp(root) || isa<cir::ReturnOp>(root))
              return true;
            if (auto st = dyn_cast<cir::StoreOp>(root)) {
              if (st.getIsVolatile() || st.getMemOrder())
                return false;
              cir::AllocaOp base = traceLocalAlloca(st.getAddr());
              if (base && privateAllocas.contains(base.getOperation()))
                return true;
              BlockArgument param =
                  traceNoAliasKernelParam(st.getAddr(), fn, privateAllocas);
              if (param && noAlias.writeOnlyParamStores.count(param)) {
                seenTailStores.insert(st);
                return true;
              }
              return false;
            }
            if (auto ifOp = dyn_cast<cir::IfOp>(root)) {
              for (Region &r : ifOp->getRegions()) {
                if (r.empty()) // debug-ops: region presence
                  continue;
                if (!r.hasOneBlock())
                  return false;
                if (!isa<cir::YieldOp>(
                        r.front().getTerminator())) // debug-ops: terminator
                  return false;
                for (Operation &inner : r.front())
                  if (!self(self, &inner))
                    return false;
              }
              return true;
            }
            if (auto sc = dyn_cast<cir::ScopeOp>(root)) {
              if (!sc.getScopeRegion().hasOneBlock())
                return false;
              if (!isa<cir::YieldOp>(
                      sc.getScopeRegion()
                          .front()
                          .getTerminator())) // debug-ops: terminator
                return false;
              for (Operation &inner : sc.getScopeRegion().front())
                if (!self(self, &inner))
                  return false;
              return true;
            }
            return isBarrierTransparentOp(root, fn, privateAllocas, noAlias);
          };

          for (int idx = static_cast<int>(topOps.size()) - 2;
               idx >= 0 && tailClean; --idx) {
            Operation *op = topOps[idx];
            if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
              if (auto cta = classifyCtaSyncAll(intr);
                  cta && cta->aligned &&
                  op->use_empty()) { // debug-uses: void intrinsic result
                bool allOutputsStrictPost = true;
                for (Operation *stOp : seenTailStores) {
                  auto st = cast<cir::StoreOp>(stOp);
                  BlockArgument param =
                      traceNoAliasKernelParam(st.getAddr(), fn, privateAllocas);
                  auto it = noAlias.writeOnlyParamStores.find(param);
                  if (it == noAlias.writeOnlyParamStores.end()) {
                    allOutputsStrictPost = false;
                    break;
                  }
                  for (Operation *allSt : it->second) {
                    if (!seenTailStores.contains(allSt)) {
                      allOutputsStrictPost = false;
                      break;
                    }
                  }
                  if (!allOutputsStrictPost)
                    break;
                }
                if (allOutputsStrictPost) {
                  if (!llvm::is_contained(toErase, op)) {
                    toErase.push_back(op);
                    ++numRedundantSyncsRemoved;
                  }
                  continue;
                }
                break;
              }
            }
            if (!checkTailSubtree(checkTailSubtree, op))
              tailClean = false;
          }
        }

        for (Operation *op : toErase)
          op->erase();
      }
    });
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createNvvmSyncSimplifyPass() {
  return std::make_unique<NvvmSyncSimplifyPass>();
}
