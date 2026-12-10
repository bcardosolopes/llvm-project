//===- DeleteDeadLoops.cpp - Erase loops whose work nothing uses ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Erases a structured loop (`cir.while`, `cir.do`, `cir.for`) that has no
// effect anyone can observe, as LLVM's loop-deletion does on LLVM IR. A
// loop is dead when:
//
// - it and every loop nested in it carry the `mustprogress` loop hint, so
//   that the program may assume it ends ([intro.progress]): without the hint
//   a loop with no effect may be an intended infinite loop and stays, and so
//   does any loop around it;
// - each operation in it has no memory effect, or is a non-volatile,
//   non-atomic load, or a non-volatile, non-atomic store into a local that is
//   dead after the loop; a call, an atomic, inline assembly, a throw or any
//   other effect keeps the loop;
// - it leaves only through its condition or a `cir.break`: a `cir.return` or
//   a `cir.goto` in it keeps it.
//
// A local (a `cir.alloca` of the function) is dead after the loop when its
// address has no use but loads, stores and lifetime markers, and every load
// outside the loop runs before the loop: in a block that holds the loop's
// ancestor, at an earlier point, with no loop between the local's region and
// the loop to run that load again. Loads of the local inside the loop need no
// such rule: they read only what the loop stored, and the whole loop goes.
//
// ClangIR's structured loops carry no SSA values, so the locals a loop counts
// with stay in memory until FlattenCFG. This lets a loop that only steps such
// a local go before the inliner sizes its function: libc++'s
// `vector<int>::__base_destruct_at_end` is such a loop once the trivial
// `destroy` is inlined.
//
// A function with `cir.goto`, labels, indirect branches or coroutine
// suspension points is left alone: their control flow is not structured.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/DeleteDeadLoops.h"

#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/ModRef.h"

#include <memory>

#define DEBUG_TYPE "cir-delete-dead-loops"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRDELETEDEADLOOPS
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

ALWAYS_ENABLED_STATISTIC(NumDeadLoops, "delete-dead-loops: loops erased");

namespace {

bool mustProgress(Operation *loop) {
  auto hint = loop->getAttrOfType<DictionaryAttr>("loopHint");
  if (!hint)
    return false;
  auto mp = hint.getAs<BoolAttr>("mustprogress");
  return mp && mp.getValue();
}

bool hasUnstructuredControlFlow(cir::FuncOp func) {
  if (func.getCoroutine())
    return true;
  WalkResult result = func.walk([](Operation *op) {
    if (mlir::isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp,
                  cir::BlockAddressOp, cir::AwaitOp>(op))
      return WalkResult::interrupt();
    return WalkResult::advance();
  });
  return result.wasInterrupted();
}

/// The local `addr` names, if it is a `cir.alloca` of the function.
cir::AllocaOp localSlot(Value addr) {
  return addr.getDefiningOp<cir::AllocaOp>();
}

/// Whether `op`, outside `loop`, runs only before `loop` starts: the first
/// block that holds an ancestor of both holds `op`'s ancestor earlier.
bool runsBefore(Operation *op, Operation *loop) {
  for (Operation *ancestor = loop; ancestor;
       ancestor = ancestor->getParentOp()) {
    Block *block = ancestor->getBlock();
    if (!block)
      return false;
    Operation *opAncestor = block->findAncestorOpInBlock(*op);
    if (!opAncestor)
      continue;
    return opAncestor != ancestor && opAncestor->isBeforeInBlock(ancestor);
  }
  return false;
}

/// Whether a loop lies between the region of `slot` and `loop`.
bool loopBetween(cir::AllocaOp slot, Operation *loop) {
  Region *slotRegion = slot->getParentRegion();
  for (Operation *ancestor = loop->getParentOp();
       ancestor && slotRegion->isAncestor(ancestor->getParentRegion());
       ancestor = ancestor->getParentOp())
    if (mlir::isa<cir::LoopOpInterface>(ancestor))
      return true;
  return false;
}

/// Whether nothing reads the local `slot` after `loop`.
bool deadAfter(cir::AllocaOp slot, Operation *loop,
               llvm::DenseMap<Operation *, bool> &cache) {
  auto [it, inserted] = cache.try_emplace(slot, false);
  if (!inserted)
    return it->second;
  if (!slot->getParentRegion()->isAncestor(loop->getParentRegion()))
    return false;
  bool readOutside = false;
  for (OpOperand &use : slot.getResult().getUses()) { // debug-uses: skipped
    Operation *user = use.getOwner();
    if (cir::isDebugOp(user) ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getValue() == slot.getResult())
        return false;
      continue;
    }
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (loop->isAncestor(user))
        continue;
      if (!runsBefore(user, loop))
        return false;
      readOutside = true;
      continue;
    }
    return false;
  }
  if (readOutside && loopBetween(slot, loop))
    return false;
  it->second = true;
  return true;
}

/// Memoized check for pure, non-convergent, scalar/vector LLVM intrinsics
/// (`cir.llvm.intrinsic`, e.g. `nvvm.read.ptx.sreg.tid.x`, `nvvm.fma.rn.f`,
/// `x86.sse2.pmovmskb.128`, `x86.sse42.crc32.*`) whose LLVM TableGen attributes
/// prove zero memory effects, no unwinding, termination, and no
/// synchronization or callbacks.
struct PureIntrinsicCache {
  std::unique_ptr<llvm::LLVMContext> ctx;
  llvm::StringMap<bool> cache;

  static bool isScalarOrVec(Type t) {
    auto isScalar = [](Type s) {
      return mlir::isa<cir::IntType, cir::BoolType, cir::SingleType,
                       cir::DoubleType, cir::FP16Type, cir::BF16Type,
                       cir::LongDoubleType>(s);
    };
    if (isScalar(t))
      return true;
    if (auto vec = mlir::dyn_cast<cir::VectorType>(t))
      return isScalar(vec.getElementType());
    return false;
  }

  bool isPure(cir::LLVMIntrinsicCallOp intr, cir::FuncOp enclosingFunc) {
    if (!intr || intr->getNumResults() == 0)
      return false;
    if (intr->hasAttr("cir.call_strictfp") ||
        intr->hasAttr("fpExceptionBehavior") || intr->hasAttr("roundingMode") ||
        intr->hasAttr("cir.fp_exception") || intr->hasAttr("cir.rounding_mode"))
      return false;
    if (auto fnExtra = enclosingFunc.getExtraAttrs();
        fnExtra && fnExtra->getElements().get("strictfp"))
      return false;
    if (!llvm::all_of(intr->getOperandTypes(), isScalarOrVec) ||
        !llvm::all_of(intr->getResultTypes(), isScalarOrVec))
      return false;
    llvm::StringRef name = intr.getIntrinsicName();
    if (auto it = cache.find(name); it != cache.end())
      return it->second;
    bool res = false;
    bool syncName =
        name.starts_with("nvvm.barrier") || name.starts_with("nvvm.bar.") ||
        name.starts_with("nvvm.membar.") || name.starts_with("nvvm.fence.") ||
        name.starts_with("nvvm.mbarrier.") ||
        name.starts_with("nvvm.cp.async.") ||
        name.starts_with("nvvm.atomic.") ||
        name.starts_with("nvvm.shfl.sync.") ||
        name.starts_with("nvvm.vote.sync.") ||
        name.starts_with("nvvm.match.sync.") ||
        name.starts_with("nvvm.redux.sync.") ||
        name.starts_with("nvvm.wgmma.") || name.starts_with("nvvm.tcgen05.") ||
        name.starts_with("nvvm.cluster.") || name == "nvvm.elect.sync" ||
        name.starts_with("amdgcn.s.barrier") ||
        name.starts_with("amdgcn.s.waitcnt") ||
        name.starts_with("amdgcn.s.sendmsg");
    if (!syncName) {
      llvm::Intrinsic::ID id =
          llvm::Intrinsic::lookupIntrinsicID(("llvm." + name).str());
      if (id != llvm::Intrinsic::not_intrinsic) {
        if (!ctx)
          ctx = std::make_unique<llvm::LLVMContext>();
        llvm::AttributeSet fn = llvm::Intrinsic::getFnAttributes(*ctx, id);
        res = !fn.hasAttribute(llvm::Attribute::Convergent) &&
              !fn.hasAttribute(llvm::Attribute::NoReturn) &&
              fn.getMemoryEffects() == llvm::MemoryEffects::none() &&
              fn.hasAttribute(llvm::Attribute::NoUnwind) &&
              fn.hasAttribute(llvm::Attribute::WillReturn) &&
              fn.hasAttribute(llvm::Attribute::NoFree) &&
              fn.hasAttribute(llvm::Attribute::NoSync) &&
              fn.hasAttribute(llvm::Attribute::NoCallback);
      }
    }
    cache.try_emplace(name, res);
    return res;
  }
};

/// Whether `call` invokes a direct, non-throwing, terminating, synchronization-
/// and free-free, non-convergent, non-strictfp function whose `memory`
/// attribute allows at most reads (no `mod` bit in any of the four locations).
bool isEffectFreeReadOnlyCall(cir::CallOp call, cir::FuncOp enclosingFunc,
                              SymbolTableCollection &symbols) {
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call->hasAttr("cir.share_synthetic_cleanup") ||
      call->hasAttr("cir.call_strictfp") || call->hasAttr("convergent") ||
      call->hasAttr("strictfp"))
    return false;
  if (auto callExtra = call.getExtraAttrs()) {
    DictionaryAttr ca = callExtra->getElements();
    if (ca.get("convergent") || ca.get("strictfp"))
      return false;
  }
  if (auto fnExtra = enclosingFunc.getExtraAttrs();
      fnExtra && fnExtra->getElements().get("strictfp"))
    return false;
  Operation *parent = enclosingFunc->getParentOp();
  if (!parent)
    return false;
  // The collection builds the module's table once per pass run, at the
  // first call that needs it: SymbolTable::lookupNearestSymbolFrom scans the
  // module for each call.
  auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
      parent, call.getCalleeAttr());
  if (!callee)
    return false;
  auto extra = callee.getExtraAttrs();
  if (!extra)
    return false;
  DictionaryAttr attrs = extra->getElements();
  if (!attrs.get("nothrow") || !attrs.get("willreturn") ||
      !attrs.get("nofree") || !attrs.get("nosync") || attrs.get("convergent") ||
      attrs.get("strictfp"))
    return false;
  auto mem = mlir::dyn_cast_or_null<DenseI32ArrayAttr>(attrs.get("memory"));
  if (!mem || mem.size() != 4)
    return false;
  constexpr int32_t kMod = 2;
  for (int32_t loc : mem.asArrayRef())
    if (loc < 0 || loc > 3 || (loc & kMod) != 0)
      return false;
  return true;
}

/// Whether `loop` has no effect that its erasure would change.
bool isDead(Operation *loop, cir::FuncOp enclosingFunc,
            SymbolTableCollection &symbols, PureIntrinsicCache &intrCache) {
  if (!mustProgress(loop))
    return false;
  llvm::DenseMap<Operation *, bool> deadSlots;
  WalkResult result = loop->walk([&](Operation *op) {
    if (op == loop || cir::isDebugOp(op))
      return WalkResult::advance();
    // A nested loop that may be meant to run forever keeps every loop around
    // it, as LLVM's loop deletion requires of subloops.
    if (mlir::isa<cir::LoopOpInterface>(op))
      return mustProgress(op) ? WalkResult::advance() : WalkResult::interrupt();
    if (mlir::isa<cir::YieldOp, cir::ConditionOp, cir::BreakOp, cir::ContinueOp,
                  cir::ScopeOp, cir::IfOp, cir::TernaryOp, cir::LifetimeStartOp,
                  cir::LifetimeEndOp>(op))
      return WalkResult::advance();
    if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (load.getIsVolatile() || load.getMemOrder())
        return WalkResult::interrupt();
      return WalkResult::advance();
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (store.getIsVolatile() || store.getMemOrder())
        return WalkResult::interrupt();
      // A local of the loop's own scopes dies with the loop: the
      // `cir.alloca` case checks that every use of it is in the loop.
      cir::AllocaOp slot = localSlot(store.getAddr());
      if (!slot || store.getValue() == slot.getResult() ||
          (!loop->isAncestor(slot) && !deadAfter(slot, loop, deadSlots)))
        return WalkResult::interrupt();
      return WalkResult::advance();
    }
    if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op)) {
      // A local of the loop's own scopes: every use is in the loop.
      // debug-uses: skipped below
      for (OpOperand &use : alloca.getResult().getUses()) { // debug-uses: ok
        Operation *user = use.getOwner();
        if (!loop->isAncestor(user))
          return WalkResult::interrupt();
        if (!cir::isDebugOp(user) &&
            !mlir::isa<cir::LoadOp, cir::StoreOp, cir::LifetimeStartOp,
                       cir::LifetimeEndOp>(user))
          return WalkResult::interrupt();
      }
      return WalkResult::advance();
    }
    if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op))
      return intrCache.isPure(intr, enclosingFunc) ? WalkResult::advance()
                                                   : WalkResult::interrupt();
    if (auto call = mlir::dyn_cast<cir::CallOp>(op))
      return isEffectFreeReadOnlyCall(call, enclosingFunc, symbols)
                 ? WalkResult::advance()
                 : WalkResult::interrupt();
    if (op->getNumRegions() == 0 && mlir::isMemoryEffectFree(op) &&
        !mlir::isa<cir::CallOp, cir::ReturnOp, cir::GotoOp>(op))
      return WalkResult::advance();
    return WalkResult::interrupt();
  });
  return !result.wasInterrupted();
}

struct DeleteDeadLoopsPass
    : public impl::CIRDeleteDeadLoopsBase<DeleteDeadLoopsPass> {
  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    if (func.isDeclaration() || hasUnstructuredControlFlow(func))
      return;
    // Innermost loops first, so that an outer loop sees its inner dead loops
    // gone.
    llvm::SmallVector<Operation *> loops;
    func.walk<WalkOrder::PostOrder>([&](cir::LoopOpInterface loop) {
      loops.push_back(loop.getOperation());
    });
    PureIntrinsicCache intrCache;
    SymbolTableCollection symbols;
    llvm::SmallPtrSet<Operation *, 8> erased;
    for (Operation *loop : loops) {
      bool insideErased = false;
      for (Operation *p = loop->getParentOp(); p; p = p->getParentOp())
        if (erased.contains(p)) {
          insideErased = true;
          break;
        }
      if (insideErased || !isDead(loop, func, symbols, intrCache))
        continue;
      erased.insert(loop);
      loop->erase();
      ++NumDeadLoops;
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRDeleteDeadLoopsPass() {
  return std::make_unique<DeleteDeadLoopsPass>();
}
