//===- MemOpSimplify.cpp - Alias & live-slot overwrite memory opts in CIR -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Alias- and dead-store-based CIR memory optimizations (complementing
// `DeadSlots`, which removes writes to unread stack slots, and local
// canonicalizations in `CIRSimplify`):
//   1. Converts provably disjoint `cir.libc.memmove` into `cir.libc.memcpy`
//      (distinct `cir.alloca` slots, `cir.alloca` vs `cir.global` or entry
//      parameter, distinct concrete defined `cir.global` objects, distinct
//      entry parameters where the written destination carries `noalias`, or
//      non-overlapping fields of a non-union struct with in-bounds length).
//   2. Removes immediately overwritten live-slot `cir.libc.memset` (by wider or
//      equal `memset`, disjoint `memcpy`, or disjoint full-object `cir.copy`),
//      `cir.libc.memcpy` (by wider or equal `memset` or disjoint `memcpy`),
//      non-volatile `cir.copy` (by disjoint same-type `cir.copy`, wider/equal
//      `memset`, or disjoint `memcpy`), and same-type non-volatile non-atomic
//      `cir.store` (by same-address `cir.store`) in the same basic block when
//      only memory-effect-free ops lie between them.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <cstdint>
#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_MEMOPSIMPLIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

std::optional<uint64_t> getConstUInt(Value v) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  auto ia = dyn_cast<cir::IntAttr>(cst.getValue());
  if (!ia)
    return std::nullopt;
  auto it = dyn_cast<cir::IntType>(ia.getType());
  if (!it || it.getWidth() > 64)
    return std::nullopt;
  if (it.isSigned() && ia.getValue().isNegative())
    return std::nullopt;
  return ia.getValue().getZExtValue();
}

Value stripSameAddressCasts(Value v) {
  for (unsigned hop = 0; hop < 8 && v; ++hop) {
    if (auto c = v.getDefiningOp<cir::CastOp>()) {
      auto k = c.getKind();
      if (k == cir::CastKind::bitcast ||
          k == cir::CastKind::array_to_ptrdecay) {
        v = c.getSrc();
        continue;
      }
    }
    break;
  }
  return v;
}

struct UnderlyingObj {
  enum class Kind { None, Alloca, Global, EntryArg };
  Kind kind = Kind::None;
  Operation *op = nullptr;
  unsigned argIdx = 0;
  bool concreteGlobal = false;
  bool isNoAlias = false;
};

/// Finds the underlying storage object (`cir.alloca`, `cir.global`, or
/// entry-block `BlockArgument`) through strictly in-object subobject
/// derivations (`bitcast`, `array_to_ptrdecay`, `get_member`,
/// `base_class_addr`, `derived_class_addr`, in-bounds `get_element`, and
/// `inbounds` `ptr_stride`).
UnderlyingObj getUnderlyingObject(Value v, cir::FuncOp fn,
                                  SymbolTable &symTable) {
  Block &entry = fn.getBody().front();
  for (unsigned hop = 0; hop < 12 && v; ++hop) {
    if (auto alloca = v.getDefiningOp<cir::AllocaOp>())
      return {UnderlyingObj::Kind::Alloca, alloca.getOperation(), 0, false,
              false};
    if (auto gg = v.getDefiningOp<cir::GetGlobalOp>()) {
      auto glob = symTable.lookup<cir::GlobalOp>(gg.getName());
      bool concrete = glob && !glob.isDeclaration() && glob.getInitialValue();
      return {UnderlyingObj::Kind::Global, glob ? glob.getOperation() : nullptr,
              0, concrete, false};
    }
    if (auto ba = dyn_cast<BlockArgument>(v)) {
      if (ba.getOwner() == &entry) {
        unsigned idx = ba.getArgNumber();
        bool noalias = fn.getArgAttr(idx, "cir.noalias") != nullptr ||
                       fn.getArgAttr(idx, "llvm.noalias") != nullptr;
        return {UnderlyingObj::Kind::EntryArg, nullptr, idx, false, noalias};
      }
      return {};
    }
    if (auto c = v.getDefiningOp<cir::CastOp>()) {
      auto k = c.getKind();
      if (k == cir::CastKind::bitcast ||
          k == cir::CastKind::array_to_ptrdecay) {
        v = c.getSrc();
        continue;
      }
      return {};
    }
    if (auto gm = v.getDefiningOp<cir::GetMemberOp>()) {
      v = gm.getAddr();
      continue;
    }
    if (auto bca = v.getDefiningOp<cir::BaseClassAddrOp>()) {
      v = bca.getDerivedAddr();
      continue;
    }
    if (auto dca = v.getDefiningOp<cir::DerivedClassAddrOp>()) {
      v = dca.getBaseAddr();
      continue;
    }
    if (auto ge = v.getDefiningOp<cir::GetElementOp>()) {
      auto arrPt = dyn_cast<cir::PointerType>(ge.getBase().getType());
      auto arrTy =
          arrPt ? dyn_cast<cir::ArrayType>(arrPt.getPointee()) : nullptr;
      auto idx = getConstUInt(ge.getIndex());
      if (arrTy && idx && *idx < arrTy.getSize()) {
        v = ge.getBase();
        continue;
      }
      return {};
    }
    if (auto ps = v.getDefiningOp<cir::PtrStrideOp>()) {
      if (cir::bitEnumContainsAll(ps.getNoWrapFlags(),
                                  cir::GEPNoWrapFlags::inbounds)) {
        v = ps.getBase();
        continue;
      }
      return {};
    }
    return {};
  }
  return {};
}

/// True when `writtenDst` and `readSrc` (accessed for `accessLen` bytes, if
/// statically known) are provably non-overlapping.
/// True when `alloca`'s address never escapes (no store of the address as a
/// value, no pass to a call, no `ptr_to_int` cast, and no unknown user).
bool isNonEscapingAlloca(cir::AllocaOp alloca) {
  SmallVector<Value, 8> worklist{alloca.getResult()};
  DenseSet<Value> visited;
  while (!worklist.empty()) {
    Value cur = worklist.pop_back_val();
    if (!visited.insert(cur).second)
      continue;
    for (Operation *u : cir::nonDebugUsers(cur)) {
      if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::LoadOp,
              cir::MemSetOp, cir::MemCpyOp, cir::MemMoveOp, cir::CopyOp>(u))
        continue;
      if (auto st = dyn_cast<cir::StoreOp>(u)) {
        // Storing *into* `cur` is safe; storing `cur` itself as a value
        // escapes!
        if (st.getAddr() != cur || st.getValue() == cur)
          return false;
        continue;
      }
      if (isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp,
              cir::BaseClassAddrOp, cir::DerivedClassAddrOp>(u)) {
        for (Value r : u->getResults())
          worklist.push_back(r);
        continue;
      }
      if (auto c = dyn_cast<cir::CastOp>(u)) {
        auto k = c.getKind();
        if (k == cir::CastKind::bitcast ||
            k == cir::CastKind::array_to_ptrdecay) {
          worklist.push_back(c.getResult());
          continue;
        }
      }
      return false;
    }
  }
  return true;
}

bool areProvablyDisjoint(Value writtenDst, Value readSrc, cir::FuncOp fn,
                         SymbolTable &symTable, const DataLayout &dl,
                         const DenseSet<Operation *> &nonEscapingAllocas,
                         std::optional<uint64_t> dstLen = std::nullopt,
                         std::optional<uint64_t> srcLen = std::nullopt) {
  if (!srcLen)
    srcLen = dstLen;
  UnderlyingObj objDst = getUnderlyingObject(writtenDst, fn, symTable);
  UnderlyingObj objSrc = getUnderlyingObject(readSrc, fn, symTable);
  if (objDst.kind != UnderlyingObj::Kind::None &&
      objSrc.kind != UnderlyingObj::Kind::None) {
    if (objDst.kind == UnderlyingObj::Kind::Alloca &&
        objSrc.kind == UnderlyingObj::Kind::Alloca && objDst.op != objSrc.op)
      return true;
    // A non-escaping local stack allocation inside `fn` cannot alias any global
    // or any pointer parameter passed into `fn` at entry.
    if (objDst.kind == UnderlyingObj::Kind::Alloca &&
        nonEscapingAllocas.contains(objDst.op) &&
        (objSrc.kind == UnderlyingObj::Kind::Global ||
         objSrc.kind == UnderlyingObj::Kind::EntryArg))
      return true;
    if (objSrc.kind == UnderlyingObj::Kind::Alloca &&
        nonEscapingAllocas.contains(objSrc.op) &&
        (objDst.kind == UnderlyingObj::Kind::Global ||
         objDst.kind == UnderlyingObj::Kind::EntryArg))
      return true;
    if (objDst.kind == UnderlyingObj::Kind::Global &&
        objSrc.kind == UnderlyingObj::Kind::Global && objDst.concreteGlobal &&
        objSrc.concreteGlobal && objDst.op != objSrc.op)
      return true;
    // Two distinct entry parameters cannot overlap when the written destination
    // carries `noalias` (C99 restrict / LLVM noalias).
    if (objDst.kind == UnderlyingObj::Kind::EntryArg &&
        objSrc.kind == UnderlyingObj::Kind::EntryArg &&
        objDst.argIdx != objSrc.argIdx && objDst.isNoAlias)
      return true;
  }

  // Distinct non-overlapping fields of the same non-union struct (with exact
  // matching record pointer type on both `get_member` bases — never type-punned
  // across distinct struct/union layouts!) when the access length is statically
  // known to fit inside both field sizes.
  if (dstLen && srcLen && *dstLen > 0 && *srcLen > 0) {
    auto gmDst =
        stripSameAddressCasts(writtenDst).getDefiningOp<cir::GetMemberOp>();
    auto gmSrc =
        stripSameAddressCasts(readSrc).getDefiningOp<cir::GetMemberOp>();
    if (gmDst && gmSrc &&
        gmDst.getAddr().getType() == gmSrc.getAddr().getType() &&
        stripSameAddressCasts(gmDst.getAddr()) ==
            stripSameAddressCasts(gmSrc.getAddr()) &&
        gmDst.getIndex() != gmSrc.getIndex()) {
      auto recPt = dyn_cast<cir::PointerType>(gmDst.getAddr().getType());
      auto recTy =
          recPt ? dyn_cast<cir::RecordType>(recPt.getPointee()) : nullptr;
      if (recTy && !recTy.isUnion() && recTy.isComplete()) {
        uint64_t idxA = gmDst.getIndex();
        uint64_t idxB = gmSrc.getIndex();
        auto members = recTy.getMembers();
        if (idxA < members.size() && idxB < members.size()) {
          uint64_t offA = recTy.getElementOffset(dl, idxA);
          uint64_t offB = recTy.getElementOffset(dl, idxB);
          uint64_t szA = dl.getTypeSize(members[idxA]).getFixedValue();
          uint64_t szB = dl.getTypeSize(members[idxB]).getFixedValue();
          if (*dstLen <= szA && *srcLen <= szB &&
              (offA + szA <= offB || offB + szB <= offA))
            return true;
        }
      }
    }
  }
  return false;
}

Operation *nextMemoryOpInBlock(Operation *op) {
  for (Operation *cur = cir::nextNonDebugOp(op); cur;
       cur = cir::nextNonDebugOp(cur)) {
    if (cur->hasTrait<OpTrait::IsTerminator>())
      return nullptr;
    // A `cir.get_global` that may run a thread_local's initializer has
    // memory effects, so the walk stops there.
    if (cir::isMemoryEffectFreeIgnoringDebug(cur))
      continue;
    return cur;
  }
  return nullptr;
}

/// Resolves `ptr` as a constant non-negative byte offset inside `baseDst`
/// (already stripped via `stripSameAddressCasts`) by walking `bitcast`,
/// `array_to_ptrdecay`, `cir.get_member`, `cir.base_class_addr`, and
/// constant-index `cir.get_element` chains (bounded to 12 hops).
std::optional<uint64_t> resolveByteOffsetInBase(Value ptr, Value baseDst,
                                                const DataLayout &dl) {
  uint64_t totalOff = 0;
  Value cur = ptr;
  for (unsigned hop = 0; hop < 12; ++hop) {
    if (stripSameAddressCasts(cur) == baseDst)
      return totalOff;
    if (auto cast = cur.getDefiningOp<cir::CastOp>()) {
      auto k = cast.getKind();
      if (k == cir::CastKind::bitcast ||
          k == cir::CastKind::array_to_ptrdecay) {
        cur = cast.getSrc();
        continue;
      }
      return std::nullopt;
    }
    if (auto gm = cur.getDefiningOp<cir::GetMemberOp>()) {
      auto basePt = dyn_cast<cir::PointerType>(gm.getAddr().getType());
      auto recTy = basePt ? dyn_cast<cir::RecordType>(basePt.getPointee())
                          : cir::RecordType();
      if (!recTy || !recTy.isComplete())
        return std::nullopt;
      uint64_t fOff = 0;
      if (!recTy.isUnion()) {
        uint64_t idx = gm.getIndex();
        if (idx >= recTy.getMembers().size())
          return std::nullopt;
        fOff = recTy.getElementOffset(dl, idx);
      }
      if (totalOff > std::numeric_limits<uint64_t>::max() - fOff)
        return std::nullopt;
      totalOff += fOff;
      cur = gm.getAddr();
      continue;
    }
    if (auto bca = cur.getDefiningOp<cir::BaseClassAddrOp>()) {
      if (bca.getOffset().isNegative())
        return std::nullopt;
      uint64_t bOff = bca.getOffset().getZExtValue();
      if (totalOff > std::numeric_limits<uint64_t>::max() - bOff)
        return std::nullopt;
      totalOff += bOff;
      cur = bca.getDerivedAddr();
      continue;
    }
    if (auto ge = cur.getDefiningOp<cir::GetElementOp>()) {
      auto idx = getConstUInt(ge.getIndex());
      auto basePt = dyn_cast<cir::PointerType>(ge.getBase().getType());
      auto arrTy = basePt ? dyn_cast<cir::ArrayType>(basePt.getPointee())
                          : cir::ArrayType();
      if (!idx || !arrTy || *idx >= arrTy.getSize())
        return std::nullopt;
      Type elemTy = arrTy.getElementType();
      if (auto rec = dyn_cast<cir::RecordType>(elemTy);
          rec && !rec.isComplete())
        return std::nullopt;
      uint64_t elemSz = dl.getTypeSize(elemTy).getFixedValue();
      uint64_t elemAlign =
          std::max<uint64_t>(1, dl.getTypeABIAlignment(elemTy));
      uint64_t stride = llvm::alignTo(elemSz, elemAlign);
      if (stride > 0 && *idx > std::numeric_limits<uint64_t>::max() / stride)
        return std::nullopt;
      uint64_t eOff = (*idx) * stride;
      if (totalOff > std::numeric_limits<uint64_t>::max() - eOff)
        return std::nullopt;
      totalOff += eOff;
      cur = ge.getBase();
      continue;
    }
    return std::nullopt;
  }
  return stripSameAddressCasts(cur) == baseDst
             ? std::optional<uint64_t>(totalOff)
             : std::nullopt;
}

/// True when `v` is a constant whose every in-memory byte equals `byteVal`
/// (endian-independent: every byte is identical).
bool isRepeatedByteConst(Value v, uint8_t byteVal, const DataLayout &dl) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return false;
  Attribute attr = cst.getValue();
  if (isa<cir::ZeroAttr>(attr))
    return byteVal == 0;
  if (auto ia = dyn_cast<cir::IntAttr>(attr)) {
    auto intTy = dyn_cast<cir::IntType>(ia.getType());
    if (!intTy)
      return false;
    unsigned w = intTy.getWidth();
    if (w != 8 && w != 16 && w != 32 && w != 64)
      return false;
    uint64_t expected = 0;
    for (unsigned i = 0; i < w / 8; ++i)
      expected |= (static_cast<uint64_t>(byteVal) << (8 * i));
    return ia.getValue().getZExtValue() == expected;
  }
  if (auto ba = dyn_cast<cir::BoolAttr>(attr))
    return byteVal == 0 && !ba.getValue();
  if (auto pa = dyn_cast<cir::ConstPtrAttr>(attr)) {
    auto pt = dyn_cast<cir::PointerType>(pa.getType());
    return byteVal == 0 && pa.isNullValue() && pt && !pt.getAddrSpace();
  }
  if (auto fa = dyn_cast<cir::FPAttr>(attr)) {
    // Only `+0.0` has all-zero IEEE bits (never `-0.0`, whose sign bit is 1).
    return byteVal == 0 &&
           isa<cir::SingleType, cir::DoubleType>(fa.getType()) &&
           fa.getValue().bitcastToAPInt().isZero();
  }
  return false;
}

/// Builds a typed scalar constant whose every in-memory byte equals `byteVal`,
/// or returns `Value()` if `resTy` cannot be safely synthesized.
Value emitRepeatedByteConst(OpBuilder &b, Location loc, Type resTy,
                            uint8_t byteVal, const DataLayout &dl) {
  if (auto intTy = dyn_cast<cir::IntType>(resTy)) {
    unsigned w = intTy.getWidth();
    if ((w != 8 && w != 16 && w != 32 && w != 64) ||
        dl.getTypeSize(resTy).getFixedValue() != w / 8)
      return Value();
    uint64_t val = 0;
    for (unsigned i = 0; i < w / 8; ++i)
      val |= (static_cast<uint64_t>(byteVal) << (8 * i));
    return cir::ConstantOp::create(b, loc,
                                   cir::IntAttr::get(intTy, APInt(w, val)))
        .getResult();
  }
  if (byteVal != 0)
    return Value();
  if (auto boolTy = dyn_cast<cir::BoolType>(resTy)) {
    if (dl.getTypeSize(resTy).getFixedValue() != 1)
      return Value();
    return cir::ConstantOp::create(b, loc,
                                   cir::BoolAttr::get(b.getContext(), false))
        .getResult();
  }
  if (auto ptrTy = dyn_cast<cir::PointerType>(resTy)) {
    if (ptrTy.getAddrSpace())
      return Value();
    return cir::ConstantOp::create(
               b, loc, cir::ConstPtrAttr::get(ptrTy, b.getI64IntegerAttr(0)))
        .getResult();
  }
  if (isa<cir::SingleType>(resTy)) {
    return cir::ConstantOp::create(
               b, loc,
               cir::FPAttr::get(resTy,
                                APFloat::getZero(APFloat::IEEEsingle(), false)))
        .getResult();
  }
  if (isa<cir::DoubleType>(resTy)) {
    return cir::ConstantOp::create(
               b, loc,
               cir::FPAttr::get(resTy,
                                APFloat::getZero(APFloat::IEEEdouble(), false)))
        .getResult();
  }
  return Value();
}

struct MemOpSimplifyPass : public impl::MemOpSimplifyBase<MemOpSimplifyPass> {
  void runOnOperation() override {
    ModuleOp mod = getOperation();
    SymbolTable symTable(mod);
    DataLayout dl(mod);
    OpBuilder builder(mod.getContext());

    mod.walk([&](cir::FuncOp fn) {
      if (fn.isDeclaration() || fn.getBody().empty() ||
          fn.getOptNone() || // debug-ops: empty function body check
          cir::findUnmodeledControlFlow(fn))
        return;

      // Precompute non-escaping local `cir.alloca`s once per function.
      DenseSet<Operation *> nonEscapingAllocas;
      fn.getBody().walk([&](cir::AllocaOp alloca) {
        if (isNonEscapingAlloca(alloca))
          nonEscapingAllocas.insert(alloca.getOperation());
      });

      // Step 0: Erase zero-length `memset`/`memcpy`/`memmove` and self-no-op
      // `memmove(p, p, n)` / non-volatile `cir.copy(p, p)`.
      SmallVector<Operation *> toErase;
      fn.getBody().walk([&](Operation *op) {
        if (op->getNumResults() != 0)
          return;
        if (auto ms = dyn_cast<cir::MemSetOp>(op)) {
          if (auto len = getConstUInt(ms.getLen()); len && *len == 0) {
            toErase.push_back(ms);
            ++numDeadOverwritesElim;
          }
        } else if (auto mc = dyn_cast<cir::MemCpyOp>(op)) {
          if (auto len = getConstUInt(mc.getLen()); len && *len == 0) {
            toErase.push_back(mc);
            ++numDeadOverwritesElim;
          }
        } else if (auto mm = dyn_cast<cir::MemMoveOp>(op)) {
          auto len = getConstUInt(mm.getLen());
          if ((len && *len == 0) || stripSameAddressCasts(mm.getDst()) ==
                                        stripSameAddressCasts(mm.getSrc())) {
            toErase.push_back(mm);
            ++numDeadOverwritesElim;
          }
        } else if (auto cp = dyn_cast<cir::CopyOp>(op)) {
          if (!cp.getIsVolatile() && stripSameAddressCasts(cp.getDst()) ==
                                         stripSameAddressCasts(cp.getSrc())) {
            toErase.push_back(cp);
            ++numDeadOverwritesElim;
          }
        }
      });
      for (Operation *op : toErase)
        cir::eraseWithDebugUses(op);
      toErase.clear();

      // Step 1: Provably disjoint `cir.libc.memmove` -> `cir.libc.memcpy`.
      fn.getBody().walk([&](cir::MemMoveOp mm) {
        if (areProvablyDisjoint(mm.getDst(), mm.getSrc(), fn, symTable, dl,
                                nonEscapingAllocas,
                                getConstUInt(mm.getLen()))) {
          builder.setInsertionPoint(mm);
          cir::MemCpyOp::create(builder, mm.getLoc(), mm.getDst(), mm.getSrc(),
                                mm.getLen());
          toErase.push_back(mm);
          ++numMemmoveToMemcpy;
        }
      });

      for (Operation *op : toErase)
        cir::eraseWithDebugUses(op);
      toErase.clear();

      // Step 2: Same-block immediately overwritten live-slot `memset`,
      // `memcpy`, non-volatile `cir.copy`, or non-volatile non-atomic
      // `cir.store` (only memory-effect-free ops between).
      auto pointeeSize = [&](Value ptr) -> std::optional<uint64_t> {
        auto pt = dyn_cast<cir::PointerType>(ptr.getType());
        if (!pt)
          return std::nullopt;
        Type elem = pt.getPointee();
        if (isa<cir::VoidType>(elem))
          return std::nullopt;
        if (auto rec = dyn_cast<cir::RecordType>(elem);
            rec && !rec.isComplete())
          return std::nullopt;
        return dl.getTypeSize(elem).getFixedValue();
      };

      fn.getBody().walk([&](Operation *op) {
        if (auto ms = dyn_cast<cir::MemSetOp>(op)) {
          auto len1 = getConstUInt(ms.getLen());
          if (!len1)
            return;
          Operation *next = nextMemoryOpInBlock(ms);
          if (!next)
            return;
          Value dst1 = stripSameAddressCasts(ms.getDst());
          if (auto ms2 = dyn_cast<cir::MemSetOp>(next)) {
            auto len2 = getConstUInt(ms2.getLen());
            if (len2 && *len2 >= *len1 &&
                stripSameAddressCasts(ms2.getDst()) == dst1) {
              toErase.push_back(ms);
              ++numDeadOverwritesElim;
            }
          } else if (auto mc2 = dyn_cast<cir::MemCpyOp>(next)) {
            auto len2 = getConstUInt(mc2.getLen());
            if (len2 && *len2 >= *len1 &&
                stripSameAddressCasts(mc2.getDst()) == dst1 &&
                areProvablyDisjoint(mc2.getDst(), mc2.getSrc(), fn, symTable,
                                    dl, nonEscapingAllocas, len2)) {
              toErase.push_back(ms);
              ++numDeadOverwritesElim;
            }
          } else if (auto cp2 = dyn_cast<cir::CopyOp>(next)) {
            auto cpSz = pointeeSize(cp2.getDst());
            if (!cp2.getIsVolatile() && cpSz && *cpSz >= *len1 &&
                stripSameAddressCasts(cp2.getDst()) == dst1 &&
                areProvablyDisjoint(cp2.getDst(), cp2.getSrc(), fn, symTable,
                                    dl, nonEscapingAllocas, cpSz)) {
              toErase.push_back(ms);
              ++numDeadOverwritesElim;
            }
          }
          return;
        }
        if (auto mc = dyn_cast<cir::MemCpyOp>(op)) {
          auto len1 = getConstUInt(mc.getLen());
          if (!len1)
            return;
          Operation *next = nextMemoryOpInBlock(mc);
          if (!next)
            return;
          Value dst1 = stripSameAddressCasts(mc.getDst());
          if (auto ms2 = dyn_cast<cir::MemSetOp>(next)) {
            auto len2 = getConstUInt(ms2.getLen());
            if (len2 && *len2 >= *len1 &&
                stripSameAddressCasts(ms2.getDst()) == dst1) {
              toErase.push_back(mc);
              ++numDeadOverwritesElim;
            }
          } else if (auto mc2 = dyn_cast<cir::MemCpyOp>(next)) {
            auto len2 = getConstUInt(mc2.getLen());
            if (len2 && *len2 >= *len1 &&
                stripSameAddressCasts(mc2.getDst()) == dst1 &&
                areProvablyDisjoint(mc2.getDst(), mc2.getSrc(), fn, symTable,
                                    dl, nonEscapingAllocas, len2)) {
              toErase.push_back(mc);
              ++numDeadOverwritesElim;
            }
          }
          return;
        }
        if (auto cp = dyn_cast<cir::CopyOp>(op)) {
          if (cp.getIsVolatile())
            return;
          Operation *next = nextMemoryOpInBlock(cp);
          if (!next)
            return;
          Value dst1 = stripSameAddressCasts(cp.getDst());
          auto cpSz1 = pointeeSize(cp.getDst());
          if (auto cp2 = dyn_cast<cir::CopyOp>(next)) {
            if (!cp2.getIsVolatile() &&
                cp.getDst().getType() == cp2.getDst().getType() &&
                stripSameAddressCasts(cp2.getDst()) == dst1 &&
                areProvablyDisjoint(cp2.getDst(), cp2.getSrc(), fn, symTable,
                                    dl, nonEscapingAllocas, cpSz1)) {
              toErase.push_back(cp);
              ++numDeadOverwritesElim;
            }
          } else if (auto ms2 = dyn_cast<cir::MemSetOp>(next)) {
            auto len2 = getConstUInt(ms2.getLen());
            if (cpSz1 && len2 && *len2 >= *cpSz1 &&
                stripSameAddressCasts(ms2.getDst()) == dst1) {
              toErase.push_back(cp);
              ++numDeadOverwritesElim;
            }
          } else if (auto mc2 = dyn_cast<cir::MemCpyOp>(next)) {
            auto len2 = getConstUInt(mc2.getLen());
            if (cpSz1 && len2 && *len2 >= *cpSz1 &&
                stripSameAddressCasts(mc2.getDst()) == dst1 &&
                areProvablyDisjoint(mc2.getDst(), mc2.getSrc(), fn, symTable,
                                    dl, nonEscapingAllocas, len2)) {
              toErase.push_back(cp);
              ++numDeadOverwritesElim;
            }
          }
          return;
        }
        if (auto st = dyn_cast<cir::StoreOp>(op)) {
          if (st.getIsVolatile() || st.getMemOrder())
            return;
          Operation *next = nextMemoryOpInBlock(st);
          if (auto st2 = dyn_cast_or_null<cir::StoreOp>(next)) {
            if (!st2.getIsVolatile() && !st2.getMemOrder() &&
                st.getValue().getType() == st2.getValue().getType() &&
                stripSameAddressCasts(st.getAddr()) ==
                    stripSameAddressCasts(st2.getAddr())) {
              toErase.push_back(st);
              ++numDeadOverwritesElim;
            }
          }
        }
      });

      for (Operation *op : toErase)
        cir::eraseWithDebugUses(op);
      toErase.clear();

      // Step 3: Same-block `cir.libc.memset(dst, constByte, constLen)` ->
      // redundant same-byte `cir.store` elimination and sub-object constant
      // `cir.load` forwarding, tracking dirty ranges from intervening writes.
      fn.getBody().walk([&](cir::MemSetOp ms) {
        auto lenOpt = getConstUInt(ms.getLen());
        auto valOpt = getConstUInt(ms.getVal());
        if (!lenOpt || *lenOpt == 0 || !valOpt)
          return;
        uint64_t len = *lenOpt;
        uint8_t byteVal = static_cast<uint8_t>(*valOpt & 0xFFu);
        Value baseDst = stripSameAddressCasts(ms.getDst());
        SmallVector<std::pair<uint64_t, uint64_t>, 8> dirtyRanges;
        auto overlapsDirty = [&](uint64_t off, uint64_t sz) -> bool {
          uint64_t end = off + sz;
          for (auto [dStart, dEnd] : dirtyRanges)
            if (off < dEnd && dStart < end)
              return true;
          return false;
        };

        for (Operation *cur = cir::nextNonDebugOp(ms); cur;
             cur = cir::nextNonDebugOp(cur)) {
          if (cur->hasTrait<OpTrait::IsTerminator>())
            break;
          if (auto ld = dyn_cast<cir::LoadOp>(cur)) {
            if (ld.getIsVolatile() || ld.getMemOrder())
              break;
            if (auto off = resolveByteOffsetInBase(ld.getAddr(), baseDst, dl)) {
              Type resTy = ld.getType();
              auto rec = dyn_cast<cir::RecordType>(resTy);
              if (!rec || rec.isComplete()) {
                uint64_t sz = dl.getTypeSize(resTy).getFixedValue();
                if (sz > 0 && *off <= len && sz <= len - *off &&
                    !overlapsDirty(*off, sz)) {
                  builder.setInsertionPoint(ld);
                  if (Value c = emitRepeatedByteConst(builder, ld.getLoc(),
                                                      resTy, byteVal, dl)) {
                    ld.getResult().replaceAllUsesWith(c);
                    toErase.push_back(ld);
                    ++numDeadOverwritesElim;
                  }
                }
              }
            }
            continue;
          }
          if (auto st = dyn_cast<cir::StoreOp>(cur)) {
            if (st.getIsVolatile() || st.getMemOrder())
              break;
            auto off = resolveByteOffsetInBase(st.getAddr(), baseDst, dl);
            if (!off) {
              auto stSz = pointeeSize(st.getAddr());
              if (stSz &&
                  areProvablyDisjoint(st.getAddr(), ms.getDst(), fn, symTable,
                                      dl, nonEscapingAllocas, stSz, len))
                continue;
              break;
            }
            Type valTy = st.getValue().getType();
            if (auto rec = dyn_cast<cir::RecordType>(valTy);
                rec && !rec.isComplete())
              break;
            uint64_t sz = dl.getTypeSize(valTy).getFixedValue();
            if (sz > 0 && *off <= len && sz <= len - *off &&
                !overlapsDirty(*off, sz) &&
                isRepeatedByteConst(st.getValue(), byteVal, dl)) {
              toErase.push_back(st);
              ++numDeadOverwritesElim;
              continue;
            }
            if (sz == 0 || *off > std::numeric_limits<uint64_t>::max() - sz ||
                dirtyRanges.size() >= 16)
              break;
            dirtyRanges.emplace_back(*off, *off + sz);
            continue;
          }
          if (cir::isMemoryEffectFreeIgnoringDebug(cur))
            continue;
          break;
        }
      });

      for (Operation *op : toErase)
        cir::eraseWithDebugUses(op);
    });
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createMemOpSimplifyPass() {
  return std::make_unique<MemOpSimplifyPass>();
}
