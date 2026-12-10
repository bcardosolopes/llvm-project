//===- SregRangeSimplify.cpp - Simplify integer ops from NVPTX sreg ranges
//-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Opt-in module pass (`--cir-sreg-range-simplify`) that tracks sound
// `llvm::ConstantRange` bounds seeded by NVPTX special-register intrinsics
// (`nvvm.read.ptx.sreg.{tid,ntid,ctaid,nctaid,laneid,warpsize,lanemask.lt}`),
// optional `nvvm.maxntid` launch-bound attributes on `ptx_kernel` definitions,
// and dominating `cir.if` integer comparisons.
//
// Uses proven ranges to:
//   1. Fold `nvvm.read.ptx.sreg.warpsize` to constant 32 on NVPTX targets.
//   2. Strength-reduce non-negative signed (and unsigned) `cir.binop(div/rem)`
//      by positive powers of two into `cir.shift(right)` / `cir.binop(and)`,
//      and fold `div` -> 0 / `rem` -> lhs when `0 <= lhs < C`.
//   3. Constant-fold integer `cir.cmp` operations whose outcome is proven
//      invariant across all values in the operand ranges.
//
//===----------------------------------------------------------------------===//

#include "NvptxSregBounds.h"
#include "PassDetail.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_SREGRANGESIMPLIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

using cir::MaxNTIDBounds;
using cir::nvptxSregRange;
using llvm::APInt;
using llvm::CmpInst;
using llvm::ConstantRange;

MaxNTIDBounds parseMaxNTID(cir::FuncOp fn) {
  return cir::parseNVPTXMaxNTID(fn);
}

enum class SregRelKind : uint8_t {
  None,
  TidX,
  TidY,
  TidZ,
  NtidX,
  NtidY,
  NtidZ,
  CtaidX,
  CtaidY,
  CtaidZ,
  NctaidX,
  NctaidY,
  NctaidZ,
  LaneId,
  WarpSize,
};

SregRelKind classifySregRel(StringRef name) {
  if (name == "nvvm.read.ptx.sreg.tid.x")
    return SregRelKind::TidX;
  if (name == "nvvm.read.ptx.sreg.tid.y")
    return SregRelKind::TidY;
  if (name == "nvvm.read.ptx.sreg.tid.z")
    return SregRelKind::TidZ;
  if (name == "nvvm.read.ptx.sreg.ntid.x")
    return SregRelKind::NtidX;
  if (name == "nvvm.read.ptx.sreg.ntid.y")
    return SregRelKind::NtidY;
  if (name == "nvvm.read.ptx.sreg.ntid.z")
    return SregRelKind::NtidZ;
  if (name == "nvvm.read.ptx.sreg.ctaid.x")
    return SregRelKind::CtaidX;
  if (name == "nvvm.read.ptx.sreg.ctaid.y")
    return SregRelKind::CtaidY;
  if (name == "nvvm.read.ptx.sreg.ctaid.z")
    return SregRelKind::CtaidZ;
  if (name == "nvvm.read.ptx.sreg.nctaid.x")
    return SregRelKind::NctaidX;
  if (name == "nvvm.read.ptx.sreg.nctaid.y")
    return SregRelKind::NctaidY;
  if (name == "nvvm.read.ptx.sreg.nctaid.z")
    return SregRelKind::NctaidZ;
  if (name == "nvvm.read.ptx.sreg.laneid")
    return SregRelKind::LaneId;
  if (name == "nvvm.read.ptx.sreg.warpsize")
    return SregRelKind::WarpSize;
  return SregRelKind::None;
}

/// True when PTX ISA guarantees `0 <= lhs < rhs` (and `rhs <= INT32_MAX`, so
/// both signed and unsigned `>= 32`-bit comparisons and `div`/`rem` agree).
bool isStrictSregBoundPair(SregRelKind lhs, SregRelKind rhs) {
  return (lhs == SregRelKind::TidX && rhs == SregRelKind::NtidX) ||
         (lhs == SregRelKind::TidY && rhs == SregRelKind::NtidY) ||
         (lhs == SregRelKind::TidZ && rhs == SregRelKind::NtidZ) ||
         (lhs == SregRelKind::CtaidX && rhs == SregRelKind::NctaidX) ||
         (lhs == SregRelKind::CtaidY && rhs == SregRelKind::NctaidY) ||
         (lhs == SregRelKind::CtaidZ && rhs == SregRelKind::NctaidZ);
}

std::optional<CmpInst::Predicate> toLLVMICmpPred(cir::CmpOpKind kind,
                                                 bool isSigned) {
  switch (kind) {
  case cir::CmpOpKind::eq:
    return CmpInst::ICMP_EQ;
  case cir::CmpOpKind::ne:
    return CmpInst::ICMP_NE;
  case cir::CmpOpKind::lt:
    return isSigned ? CmpInst::ICMP_SLT : CmpInst::ICMP_ULT;
  case cir::CmpOpKind::le:
    return isSigned ? CmpInst::ICMP_SLE : CmpInst::ICMP_ULE;
  case cir::CmpOpKind::gt:
    return isSigned ? CmpInst::ICMP_SGT : CmpInst::ICMP_UGT;
  case cir::CmpOpKind::ge:
    return isSigned ? CmpInst::ICMP_SGE : CmpInst::ICMP_UGE;
  default:
    return std::nullopt;
  }
}

/// True when `slot` is a local non-escaping integer alloca whose only uses are
/// non-volatile, non-atomic loads/stores and lifetime ops, and has a single
/// store in the entry block (or dominates every load without cyclic mutation).
bool isTrackableIntSlot(cir::AllocaOp slot,
                        SmallVectorImpl<cir::StoreOp> &storesOut) {
  auto intTy = dyn_cast<cir::IntType>(slot.getAllocaType());
  if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
    return false;
  Block *slotBlock = slot->getBlock();
  bool hasEntryStore = false;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto ld = dyn_cast<cir::LoadOp>(u)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return false;
      continue;
    }
    if (auto st = dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder())
        return false;
      storesOut.push_back(st);
      if (st->getBlock() == slotBlock)
        hasEntryStore = true;
      continue;
    }
    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    return false;
  }
  // Require at least one store in the alloca's own block before any load in
  // that block (avoiding reading uninitialized poison on paths without a
  // store).
  if (!hasEntryStore || storesOut.empty())
    return false;
  Operation *firstEntryStore = nullptr;
  for (cir::StoreOp st : storesOut) {
    if (st->getBlock() == slotBlock &&
        (!firstEntryStore || st->isBeforeInBlock(firstEntryStore)))
      firstEntryStore = st;
  }
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto ld = dyn_cast<cir::LoadOp>(u)) {
      Operation *anc = ld;
      while (anc && anc->getBlock() != slotBlock)
        anc = anc->getParentOp();
      if (!anc || anc->isBeforeInBlock(firstEntryStore))
        return false;
    }
  }
  return true;
}

class SregRangeSimplifyPass
    : public impl::SregRangeSimplifyBase<SregRangeSimplifyPass> {
public:
  using impl::SregRangeSimplifyBase<
      SregRangeSimplifyPass>::SregRangeSimplifyBase;

  void runOnOperation() override {
    ModuleOp module = getOperation();
    bool isNVPTX = false;
    if (auto tripleAttr = module->getAttrOfType<StringAttr>(
            cir::CIRDialect::getTripleAttrName()))
      isNVPTX = llvm::Triple(tripleAttr.getValue()).isNVPTX();
    if (!isNVPTX)
      return;

    for (cir::FuncOp fn : module.getOps<cir::FuncOp>()) {
      if (fn.isDeclaration() || fn.getOptNone() ||
          cir::findUnmodeledControlFlow(fn))
        continue;
      simplifyFunction(fn);
    }
  }

private:
  void simplifyFunction(cir::FuncOp fn);
};

void SregRangeSimplifyPass::simplifyFunction(cir::FuncOp fn) {
  MaxNTIDBounds maxntid = parseMaxNTID(fn);
  OpBuilder builder(fn.getContext());

  // Step 1: Fold `nvvm.read.ptx.sreg.warpsize` directly to constant 32.
  SmallVector<cir::LLVMIntrinsicCallOp> warpsizeOps;
  fn.getBody().walk([&](cir::LLVMIntrinsicCallOp intr) {
    if (intr.getIntrinsicName() == "nvvm.read.ptx.sreg.warpsize" &&
        intr.getNumOperands() == 0 && intr.getNumResults() == 1)
      if (auto intTy = dyn_cast<cir::IntType>(intr.getResult().getType());
          intTy && intTy.getWidth() == 32)
        warpsizeOps.push_back(intr);
  });
  for (cir::LLVMIntrinsicCallOp intr : warpsizeOps) {
    auto intTy = cast<cir::IntType>(intr.getResult().getType());
    builder.setInsertionPoint(intr);
    auto c32 = cir::ConstantOp::create(builder, intr.getLoc(),
                                       cir::IntAttr::get(intTy, 32));
    intr.getResult().replaceAllUsesWith(c32.getResult());
    cir::eraseWithDebugUses(intr);
    ++numWarpsizeFolded;
  }

  // Step 2: Discover trackable private local integer allocas.
  DenseMap<Operation *, SmallVector<cir::StoreOp, 4>> trackableSlots;
  fn.getBody().walk([&](cir::AllocaOp alloca) {
    SmallVector<cir::StoreOp, 4> stores;
    if (isTrackableIntSlot(alloca, stores))
      trackableSlots[alloca] = std::move(stores);
  });

  // Algebraic CTA coordinate tracking (bitmask over axes {x=1, y=2, z=4}) for
  // >= 32-bit integers:
  //   - `NtidProd(S)`: exact product `prod_{i in S} ntid_i`, in `[1, total]`
  //     (exact singleton `reqTotal` when `S == 0b111` and `reqTotal` is known).
  //   - `LinTid(S)`: linearized thread id in `[0, prod_{i in S} ntid_i - 1]`.
  //   - `ScaledTid(S1, S2)` (`S1 & S2 == 0`): `LinTid(S1) * NtidProd(S2)`, in
  //     `[0, prod_{i in S1|S2} ntid_i - prod_{j in S2} ntid_j] <= [0,
  //     total-1]`.
  // Combined via `ScaledTid(S1, S2) + LinTid(S2) -> LinTid(S1 | S2)` so 2D/3D
  // linear CTA thread indices (`tid.y * ntid.x + tid.x`, Horner and expanded
  // 3D forms) stay bounded by `[0, maxntid.total)` instead of `[0, 1024^3)`.
  struct CtaCoord {
    enum Kind : uint8_t { NtidProd, LinTid, ScaledTid } kind = NtidProd;
    uint8_t axes = 0;
    uint8_t scaleAxes = 0;
    bool operator==(const CtaCoord &o) const {
      return kind == o.kind && axes == o.axes && scaleAxes == o.scaleAxes;
    }
    bool operator!=(const CtaCoord &o) const { return !(*this == o); }
  };
  DenseMap<Value, CtaCoord> valCoords;
  DenseMap<Operation *, std::optional<CtaCoord>> slotCoords;

  auto lookupCoord = [&](Value v) -> std::optional<CtaCoord> {
    if (auto it = valCoords.find(v); it != valCoords.end())
      return it->second;
    return std::nullopt;
  };

  auto coordBoundRange = [&](const CtaCoord &cc, unsigned w) -> ConstantRange {
    if (cc.kind == CtaCoord::NtidProd) {
      if (cc.axes == 0x7 && maxntid.reqTotal)
        return ConstantRange(APInt(w, *maxntid.reqTotal));
      return ConstantRange(APInt(w, 1), APInt(w, maxntid.total + 1));
    }
    return ConstantRange(APInt::getZero(w), APInt(w, maxntid.total));
  };

  auto evalCtaCoord = [&](Operation *op) -> std::optional<CtaCoord> {
    if (op->getNumResults() != 1)
      return std::nullopt;
    auto resTy = dyn_cast<cir::IntType>(op->getResult(0).getType());
    if (!resTy || resTy.getWidth() < 32 || resTy.getWidth() > 64)
      return std::nullopt;
    if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op);
        intr && intr.getNumOperands() == 0 && resTy.getWidth() == 32) {
      switch (classifySregRel(intr.getIntrinsicName())) {
      case SregRelKind::TidX:
        return CtaCoord{CtaCoord::LinTid, 1, 0};
      case SregRelKind::TidY:
        return CtaCoord{CtaCoord::LinTid, 2, 0};
      case SregRelKind::TidZ:
        return CtaCoord{CtaCoord::LinTid, 4, 0};
      case SregRelKind::NtidX:
        return CtaCoord{CtaCoord::NtidProd, 1, 0};
      case SregRelKind::NtidY:
        return CtaCoord{CtaCoord::NtidProd, 2, 0};
      case SregRelKind::NtidZ:
        return CtaCoord{CtaCoord::NtidProd, 4, 0};
      default:
        return std::nullopt;
      }
    }
    if (auto castOp = dyn_cast<cir::CastOp>(op);
        castOp && castOp.getKind() == cir::CastKind::integral) {
      auto srcTy = dyn_cast<cir::IntType>(castOp.getSrc().getType());
      if (srcTy && srcTy.getWidth() >= 32 && srcTy.getWidth() <= 64)
        return lookupCoord(castOp.getSrc());
      return std::nullopt;
    }
    if (auto ld = dyn_cast<cir::LoadOp>(op);
        ld && !ld.getIsVolatile() && !ld.getMemOrder()) {
      if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
          slot && trackableSlots.contains(slot.getOperation())) {
        if (auto it = slotCoords.find(slot.getOperation());
            it != slotCoords.end())
          return it->second;
      }
      return std::nullopt;
    }
    if (auto bin = dyn_cast<cir::BinOp>(op)) {
      auto lc = lookupCoord(bin.getLhs());
      auto rc = lookupCoord(bin.getRhs());
      if (!lc || !rc)
        return std::nullopt;
      if (bin.getKind() == cir::BinOpKind::Mul) {
        if (lc->kind == CtaCoord::NtidProd && rc->kind == CtaCoord::NtidProd &&
            (lc->axes & rc->axes) == 0)
          return CtaCoord{CtaCoord::NtidProd,
                          static_cast<uint8_t>(lc->axes | rc->axes), 0};
        if (lc->kind == CtaCoord::LinTid && rc->kind == CtaCoord::NtidProd &&
            (lc->axes & rc->axes) == 0)
          return CtaCoord{CtaCoord::ScaledTid, lc->axes, rc->axes};
        if (rc->kind == CtaCoord::LinTid && lc->kind == CtaCoord::NtidProd &&
            (rc->axes & lc->axes) == 0)
          return CtaCoord{CtaCoord::ScaledTid, rc->axes, lc->axes};
      } else if (bin.getKind() == cir::BinOpKind::Add) {
        if (lc->kind == CtaCoord::ScaledTid && rc->kind == CtaCoord::LinTid &&
            lc->scaleAxes == rc->axes && (lc->axes & rc->axes) == 0)
          return CtaCoord{CtaCoord::LinTid,
                          static_cast<uint8_t>(lc->axes | rc->axes), 0};
        if (rc->kind == CtaCoord::ScaledTid && lc->kind == CtaCoord::LinTid &&
            rc->scaleAxes == lc->axes && (rc->axes & lc->axes) == 0)
          return CtaCoord{CtaCoord::LinTid,
                          static_cast<uint8_t>(rc->axes | lc->axes), 0};
      }
    }
    return std::nullopt;
  };

  // Fixed-point ConstantRange computation (widening any slot updated > 2 times
  // to fullSet so convergence is O(1) iterations even for loop counters).
  DenseMap<Value, ConstantRange> valRanges;
  DenseMap<Operation *, ConstantRange> slotRanges;
  DenseMap<Operation *, unsigned> slotUpdates;

  auto fullRangeFor = [](Type t) -> std::optional<ConstantRange> {
    auto intTy = dyn_cast<cir::IntType>(t);
    if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
      return std::nullopt;
    return ConstantRange::getFull(intTy.getWidth());
  };

  auto rangeOf = [&](Value v) -> std::optional<ConstantRange> {
    auto intTy = dyn_cast<cir::IntType>(v.getType());
    if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
      return std::nullopt;
    auto it = valRanges.find(v);
    if (it != valRanges.end())
      return it->second;
    if (auto c = v.getDefiningOp<cir::ConstantOp>())
      if (auto ia = dyn_cast<cir::IntAttr>(c.getValue()))
        return ConstantRange(ia.getValue());
    return ConstantRange::getFull(intTy.getWidth());
  };

  auto setValRange = [&](Value v, const ConstantRange &r) -> bool {
    if (r.isEmptySet())
      return false;
    auto it = valRanges.find(v);
    if (it != valRanges.end() && it->second == r)
      return false;
    valRanges.erase(v);
    valRanges.try_emplace(v, r);
    return true;
  };

  auto evalOp = [&](Operation *op,
                    const DenseMap<Value, ConstantRange> *overrides)
      -> std::optional<ConstantRange> {
    auto lookup = [&](Value v) -> std::optional<ConstantRange> {
      if (overrides) {
        auto oit = overrides->find(v);
        if (oit != overrides->end())
          return oit->second;
      }
      return rangeOf(v);
    };

    if (op->getNumResults() != 1)
      return std::nullopt;
    auto resTy = dyn_cast<cir::IntType>(op->getResult(0).getType());
    if (!resTy || resTy.getWidth() == 0 || resTy.getWidth() > 64)
      return std::nullopt;
    unsigned w = resTy.getWidth();

    if (auto c = dyn_cast<cir::ConstantOp>(op)) {
      if (auto ia = dyn_cast<cir::IntAttr>(c.getValue()))
        return ConstantRange(ia.getValue());
      return ConstantRange::getFull(w);
    }
    if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
      StringRef name = intr.getIntrinsicName();
      if (intr.getNumOperands() == 0)
        if (auto r = nvptxSregRange(name, w, maxntid))
          return r;
      if (intr.getNumOperands() == 2 &&
          (name == "smin" || name == "smax" || name == "umin" ||
           name == "umax") &&
          intr.getOperand(0).getType() == resTy &&
          intr.getOperand(1).getType() == resTy) {
        auto lr = lookup(intr.getOperand(0));
        auto rr = lookup(intr.getOperand(1));
        if (lr && rr && !lr->isEmptySet() && !rr->isEmptySet()) {
          if (name == "smin")
            return lr->smin(*rr);
          if (name == "smax")
            return lr->smax(*rr);
          if (name == "umin")
            return lr->umin(*rr);
          return lr->umax(*rr);
        }
      }
      if (intr.getNumOperands() == 2 && name == "abs" &&
          intr.getOperand(0).getType() == resTy) {
        if (auto lr = lookup(intr.getOperand(0)); lr && !lr->isEmptySet()) {
          bool intMinPoison = false;
          if (auto c = intr.getOperand(1).getDefiningOp<cir::ConstantOp>())
            if (auto ba = dyn_cast<cir::BoolAttr>(c.getValue()))
              intMinPoison = ba.getValue();
          return lr->abs(intMinPoison);
        }
      }
      return ConstantRange::getFull(w);
    }
    if (auto ld = dyn_cast<cir::LoadOp>(op)) {
      Operation *slot = ld.getAddr().getDefiningOp();
      if (slot && trackableSlots.contains(slot)) {
        auto it = slotRanges.find(slot);
        if (it != slotRanges.end())
          return it->second;
      }
      return ConstantRange::getFull(w);
    }
    if (auto castOp = dyn_cast<cir::CastOp>(op)) {
      if (castOp.getKind() == cir::CastKind::bool_to_int)
        return w == 1 ? ConstantRange::getFull(1)
                      : ConstantRange(APInt::getZero(w), APInt(w, 2));
      if (castOp.getKind() == cir::CastKind::integral) {
        auto srcTy = dyn_cast<cir::IntType>(castOp.getSrc().getType());
        if (srcTy) {
          if (auto sr = lookup(castOp.getSrc())) {
            unsigned sw = srcTy.getWidth();
            if (sw == w)
              return *sr;
            if (sw < w)
              return srcTy.isSigned() ? sr->signExtend(w) : sr->zeroExtend(w);
            return sr->truncate(w);
          }
        }
      }
      return ConstantRange::getFull(w);
    }
    if (auto un = dyn_cast<cir::UnaryOp>(op)) {
      if (auto sr = lookup(un.getInput()); sr && !sr->isEmptySet()) {
        switch (un.getKind()) {
        case cir::UnaryOpKind::Inc:
          return sr->add(ConstantRange(APInt(w, 1)));
        case cir::UnaryOpKind::Dec:
          return sr->sub(ConstantRange(APInt(w, 1)));
        case cir::UnaryOpKind::Minus:
          return ConstantRange(APInt::getZero(w)).sub(*sr);
        case cir::UnaryOpKind::Not:
          return sr->binaryXor(ConstantRange(APInt::getAllOnes(w)));
        case cir::UnaryOpKind::Plus:
          return *sr;
        }
      }
      return ConstantRange::getFull(w);
    }
    if (auto bin = dyn_cast<cir::BinOp>(op)) {
      auto lr = lookup(bin.getLhs());
      auto rr = lookup(bin.getRhs());
      if (!lr || !rr)
        return ConstantRange::getFull(w);
      switch (bin.getKind()) {
      case cir::BinOpKind::Add: {
        ConstantRange res = lr->add(*rr);
        if (auto cc = evalCtaCoord(op)) {
          ConstantRange tightened = res.intersectWith(coordBoundRange(*cc, w));
          if (!tightened.isEmptySet())
            res = tightened;
        }
        return res;
      }
      case cir::BinOpKind::Sub:
        return lr->sub(*rr);
      case cir::BinOpKind::Mul: {
        ConstantRange res = lr->multiply(*rr);
        if (auto cc = evalCtaCoord(op)) {
          ConstantRange tightened = res.intersectWith(coordBoundRange(*cc, w));
          if (!tightened.isEmptySet())
            res = tightened;
        }
        return res;
      }
      case cir::BinOpKind::And:
        return lr->binaryAnd(*rr);
      case cir::BinOpKind::Or:
        return lr->binaryOr(*rr);
      case cir::BinOpKind::Xor:
        return lr->binaryXor(*rr);
      case cir::BinOpKind::Div:
        if (rr->contains(APInt::getZero(w)))
          return ConstantRange::getFull(w);
        return resTy.isSigned() ? lr->sdiv(*rr) : lr->udiv(*rr);
      case cir::BinOpKind::Rem:
        if (rr->contains(APInt::getZero(w)))
          return ConstantRange::getFull(w);
        return resTy.isSigned() ? lr->srem(*rr) : lr->urem(*rr);
      default:
        return ConstantRange::getFull(w);
      }
    }
    if (auto sh = dyn_cast<cir::ShiftOp>(op)) {
      auto lr = lookup(sh.getValue());
      auto ar = lookup(sh.getAmount());
      if (!lr || !ar)
        return ConstantRange::getFull(w);
      // Shift amount >= width is UB/poison; conservatively return fullSet.
      if (ar->getUnsignedMax().uge(w))
        return ConstantRange::getFull(w);
      ConstantRange amtW =
          ar->getBitWidth() == w
              ? *ar
              : (ar->getBitWidth() < w ? ar->zeroExtend(w) : ar->truncate(w));
      if (sh.getIsShiftleft())
        return lr->shl(amtW);
      return resTy.isSigned() ? lr->ashr(amtW) : lr->lshr(amtW);
    }
    if (auto sel = dyn_cast<cir::SelectOp>(op)) {
      auto tr = lookup(sel.getTrueValue());
      auto fr = lookup(sel.getFalseValue());
      if (tr && fr)
        return tr->unionWith(*fr);
      return ConstantRange::getFull(w);
    }
    if (auto tern = dyn_cast<cir::TernaryOp>(op)) {
      if (tern.getTrueRegion().hasOneBlock() &&
          tern.getFalseRegion().hasOneBlock()) {
        auto ty = dyn_cast<cir::YieldOp>(
            tern.getTrueRegion()
                .front()
                .getTerminator()); // debug-ops: terminator
        auto fy = dyn_cast<cir::YieldOp>(
            tern.getFalseRegion()
                .front()
                .getTerminator()); // debug-ops: terminator
        if (ty && fy && ty.getNumOperands() == 1 && fy.getNumOperands() == 1) {
          auto tr = lookup(ty.getOperand(0));
          auto fr = lookup(fy.getOperand(0));
          if (tr && fr)
            return tr->unionWith(*fr);
        }
      }
      return ConstantRange::getFull(w);
    }
    return ConstantRange::getFull(w);
  };

  // Pre-pass: collect single-store local `CtaCoord` slots and SSA `CtaCoord`
  // tags (acyclic forward fixed-point, bounded to 8 passes).
  {
    DenseMap<Operation *, unsigned> slotStoreCount;
    fn.getBody().walk([&](cir::StoreOp st) {
      if (auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
          slot && trackableSlots.contains(slot.getOperation()))
        ++slotStoreCount[slot.getOperation()];
    });
    bool ccChanged = true;
    for (unsigned pass = 0; ccChanged && pass < 8; ++pass) {
      ccChanged = false;
      fn.getBody().walk([&](Operation *op) {
        if (auto cc = evalCtaCoord(op)) {
          Value res = op->getResult(0);
          auto it = valCoords.find(res);
          if (it == valCoords.end() || !(it->second == *cc)) {
            CtaCoord copy = *cc;
            valCoords.erase(res);
            valCoords.try_emplace(res, copy);
            ccChanged = true;
          }
        }
        if (auto st = dyn_cast<cir::StoreOp>(op);
            st && !st.getIsVolatile() && !st.getMemOrder()) {
          if (auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
              slot && trackableSlots.contains(slot.getOperation()) &&
              slotStoreCount.lookup(slot.getOperation()) == 1) {
            if (auto cc = lookupCoord(st.getValue())) {
              auto it = slotCoords.find(slot.getOperation());
              if (it == slotCoords.end() || it->second != cc) {
                std::optional<CtaCoord> copy = cc;
                slotCoords.erase(slot.getOperation());
                slotCoords.try_emplace(slot.getOperation(), copy);
                ccChanged = true;
              }
            }
          }
        }
      });
    }
  }

  // Fixed-point propagation over SSA values and trackable local slots.
  bool changed = true;
  unsigned iter = 0;
  while (changed && iter++ < 16) {
    changed = false;
    fn.getBody().walk([&](Operation *op) {
      if (auto r = evalOp(op, /*overrides=*/nullptr))
        changed |= setValRange(op->getResult(0), *r);
    });
    for (auto &[slotOp, stores] : trackableSlots) {
      auto slot = cast<cir::AllocaOp>(slotOp);
      unsigned w = cast<cir::IntType>(slot.getAllocaType()).getWidth();
      ConstantRange joined = ConstantRange::getEmpty(w);
      for (cir::StoreOp st : stores) {
        auto vr = rangeOf(st.getValue());
        if (!vr) {
          joined = ConstantRange::getFull(w);
          break;
        }
        joined = joined.unionWith(*vr);
      }
      if (joined.isEmptySet())
        joined = ConstantRange::getFull(w);
      auto it = slotRanges.find(slotOp);
      if (it == slotRanges.end()) {
        slotRanges.try_emplace(slotOp, joined);
        changed = true;
      } else if (it->second != joined) {
        unsigned &cnt = slotUpdates[slotOp];
        if (++cnt > 2)
          joined = ConstantRange::getFull(w);
        if (it->second != joined) {
          slotRanges.erase(slotOp);
          slotRanges.try_emplace(slotOp, joined);
          changed = true;
        }
      }
    }
  }

  // Step 3: Lexical top-down rewrite walk with path-sensitive `cir.if`
  // comparison narrowing.
  SmallVector<Operation *> toErase;
  DenseMap<Value, ConstantRange> scopedOverrides;

  auto getEffectiveRange = [&](Value v) -> std::optional<ConstantRange> {
    auto oit = scopedOverrides.find(v);
    if (oit != scopedOverrides.end())
      return oit->second;
    return rangeOf(v);
  };

  // Trace a `>= 32`-bit integer value back to an exact NVPTX special register
  // through non-truncating integral casts and single-store trackable slots.
  auto traceSregRel = [&](Value v) -> SregRelKind {
    for (unsigned hop = 0; hop < 8 && v; ++hop) {
      auto it = dyn_cast<cir::IntType>(v.getType());
      if (!it || it.getWidth() < 32 || it.getWidth() > 64)
        return SregRelKind::None;
      if (auto intr = v.getDefiningOp<cir::LLVMIntrinsicCallOp>()) {
        if (intr.getNumOperands() == 0 && it.getWidth() == 32)
          return classifySregRel(intr.getIntrinsicName());
        return SregRelKind::None;
      }
      if (auto castOp = v.getDefiningOp<cir::CastOp>();
          castOp && castOp.getKind() == cir::CastKind::integral) {
        auto srcTy = dyn_cast<cir::IntType>(castOp.getSrc().getType());
        if (!srcTy || srcTy.getWidth() < 32 || srcTy.getWidth() > it.getWidth())
          return SregRelKind::None;
        v = castOp.getSrc();
        continue;
      }
      if (auto ld = v.getDefiningOp<cir::LoadOp>()) {
        Operation *slot = ld.getAddr().getDefiningOp();
        auto sit = slot ? trackableSlots.find(slot) : trackableSlots.end();
        if (sit != trackableSlots.end() && sit->second.size() == 1) {
          v = sit->second[0].getValue();
          continue;
        }
      }
      return SregRelKind::None;
    }
    return SregRelKind::None;
  };

  auto extractCmpRefinement =
      [&](Value cond,
          bool truth) -> std::optional<std::pair<Value, ConstantRange>> {
    // Unwrap unary `not` by flipping `truth`.
    while (auto un = cond.getDefiningOp<cir::UnaryOp>()) {
      if (un.getKind() != cir::UnaryOpKind::Not)
        break;
      cond = un.getInput();
      truth = !truth;
    }
    auto cmp = cond.getDefiningOp<cir::CmpOp>();
    if (!cmp)
      return std::nullopt;
    auto intTy = dyn_cast<cir::IntType>(cmp.getLhs().getType());
    if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
      return std::nullopt;
    auto predOpt = toLLVMICmpPred(cmp.getKind(), intTy.isSigned());
    if (!predOpt)
      return std::nullopt;
    CmpInst::Predicate pred =
        truth ? *predOpt : CmpInst::getInversePredicate(*predOpt);
    auto lr = getEffectiveRange(cmp.getLhs());
    auto rr = getEffectiveRange(cmp.getRhs());
    if (!lr || !rr || lr->isEmptySet() || rr->isEmptySet())
      return std::nullopt;
    // Refine non-constant operand against a constant (or tighter) operand.
    if (rr->isSingleElement() && !lr->isSingleElement()) {
      ConstantRange allowed = ConstantRange::makeAllowedICmpRegion(pred, *rr);
      ConstantRange narrowed = lr->intersectWith(allowed);
      if (!narrowed.isEmptySet() && narrowed != *lr)
        return std::make_pair(cmp.getLhs(), narrowed);
    } else if (lr->isSingleElement() && !rr->isSingleElement()) {
      CmpInst::Predicate swapped = CmpInst::getSwappedPredicate(pred);
      ConstantRange allowed =
          ConstantRange::makeAllowedICmpRegion(swapped, *lr);
      ConstantRange narrowed = rr->intersectWith(allowed);
      if (!narrowed.isEmptySet() && narrowed != *rr)
        return std::make_pair(cmp.getRhs(), narrowed);
    }
    return std::nullopt;
  };

  auto rewriteBlock = [&](auto &&self, Block &block) -> void {
    SmallVector<Operation *, 32> ops;
    for (Operation &op : block)
      ops.push_back(&op);

    for (Operation *op : ops) {
      // Update effective range for ops inside narrowed `cir.if` regions.
      if (!scopedOverrides.empty()) {
        if (auto r = evalOp(op, &scopedOverrides); r && !r->isEmptySet()) {
          scopedOverrides.erase(op->getResult(0));
          scopedOverrides.try_emplace(op->getResult(0), *r);
        }
      }

      if (auto ifOp = dyn_cast<cir::IfOp>(op)) {
        auto runBranch = [&](Region &region, bool truth) {
          if (region.empty()) // debug-ops: checking region presence only
            return;
          auto saved = scopedOverrides;
          if (auto ref = extractCmpRefinement(ifOp.getCondition(), truth)) {
            scopedOverrides.erase(ref->first);
            scopedOverrides.try_emplace(ref->first, ref->second);
          }
          for (Block &b : region)
            self(self, b);
          scopedOverrides = std::move(saved);
        };
        runBranch(ifOp.getThenRegion(), true);
        runBranch(ifOp.getElseRegion(), false);
        continue;
      }

      // Recurse into any other nested regions (`cir.scope`, `cir.for`, etc.).
      for (Region &r : op->getRegions())
        for (Block &b : r)
          self(self, b);

      // Rewrite 1: Integer `cir.cmp` folding (interval ranges + PTX hardware
      // relational invariants `tid.d < ntid.d` and `ctaid.d < nctaid.d`).
      if (auto cmp = dyn_cast<cir::CmpOp>(op)) {
        auto intTy = dyn_cast<cir::IntType>(cmp.getLhs().getType());
        if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
          continue;
        auto predOpt = toLLVMICmpPred(cmp.getKind(), intTy.isSigned());
        if (!predOpt)
          continue;
        std::optional<bool> folded;
        if (auto lr = getEffectiveRange(cmp.getLhs()),
            rr = getEffectiveRange(cmp.getRhs());
            lr && rr && !lr->isEmptySet() && !rr->isEmptySet()) {
          if (lr->icmp(*predOpt, *rr))
            folded = true;
          else if (lr->icmp(CmpInst::getInversePredicate(*predOpt), *rr))
            folded = false;
        }
        if (!folded && intTy.getWidth() >= 32) {
          SregRelKind lk = traceSregRel(cmp.getLhs());
          SregRelKind rk = traceSregRel(cmp.getRhs());
          if (isStrictSregBoundPair(lk, rk)) {
            switch (cmp.getKind()) {
            case cir::CmpOpKind::lt:
            case cir::CmpOpKind::le:
            case cir::CmpOpKind::ne:
              folded = true;
              break;
            case cir::CmpOpKind::gt:
            case cir::CmpOpKind::ge:
            case cir::CmpOpKind::eq:
              folded = false;
              break;
            default:
              break;
            }
          } else if (isStrictSregBoundPair(rk, lk)) {
            switch (cmp.getKind()) {
            case cir::CmpOpKind::gt:
            case cir::CmpOpKind::ge:
            case cir::CmpOpKind::ne:
              folded = true;
              break;
            case cir::CmpOpKind::lt:
            case cir::CmpOpKind::le:
            case cir::CmpOpKind::eq:
              folded = false;
              break;
            default:
              break;
            }
          }
        }
        if (!folded)
          continue;
        builder.setInsertionPoint(cmp);
        auto cst = cir::ConstantOp::create(
            builder, cmp.getLoc(),
            cir::BoolAttr::get(fn.getContext(), *folded));
        cmp.getResult().replaceAllUsesWith(cst.getResult());
        toErase.push_back(cmp);
        ++numCmpsFolded;
        continue;
      }

      // Rewrite 1b: Fold `cir.cast int_to_bool` when range is proven always
      // zero or never zero (e.g. `bool(blockDim.x)` -> `true`).
      if (auto castOp = dyn_cast<cir::CastOp>(op);
          castOp && castOp.getKind() == cir::CastKind::int_to_bool &&
          isa<cir::BoolType>(castOp.getType())) {
        if (auto sr = getEffectiveRange(castOp.getSrc());
            sr && !sr->isEmptySet()) {
          APInt zero = APInt::getZero(sr->getBitWidth());
          std::optional<bool> folded;
          if (!sr->contains(zero))
            folded = true;
          else if (sr->isSingleElement() && sr->getSingleElement()->isZero())
            folded = false;
          if (folded) {
            builder.setInsertionPoint(castOp);
            auto cst = cir::ConstantOp::create(
                builder, castOp.getLoc(),
                cir::BoolAttr::get(fn.getContext(), *folded));
            castOp.getResult().replaceAllUsesWith(cst.getResult());
            toErase.push_back(castOp);
            ++numCmpsFolded;
            continue;
          }
        }
      }

      // Rewrite 2: Non-negative signed (or unsigned) `div`/`rem` by positive
      // constant C (or PTX hardware bound `tid.d < ntid.d` / `ctaid.d <
      // nctaid.d`).
      if (auto bin = dyn_cast<cir::BinOp>(op);
          bin && (bin.getKind() == cir::BinOpKind::Div ||
                  bin.getKind() == cir::BinOpKind::Rem)) {
        auto kind = bin.getKind();
        auto intTy = dyn_cast<cir::IntType>(bin.getType());
        if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
          continue;
        if (intTy.getWidth() >= 32 &&
            isStrictSregBoundPair(traceSregRel(bin.getLhs()),
                                  traceSregRel(bin.getRhs()))) {
          builder.setInsertionPoint(bin);
          Value repl =
              (kind == cir::BinOpKind::Div)
                  ? cir::ConstantOp::create(builder, bin.getLoc(),
                                            cir::IntAttr::get(intTy, 0))
                        .getResult()
                  : bin.getLhs();
          if (repl != bin.getLhs()) {
            if (auto r = getEffectiveRange(bin.getResult());
                r && !r->isEmptySet()) {
              if (!scopedOverrides.empty()) {
                scopedOverrides.erase(repl);
                scopedOverrides.try_emplace(repl, *r);
              } else {
                valRanges.erase(repl);
                valRanges.try_emplace(repl, *r);
              }
            }
          }
          bin.getResult().replaceAllUsesWith(repl);
          toErase.push_back(bin);
          ++numDivRemSimplified;
          continue;
        }
        auto lr = getEffectiveRange(bin.getLhs());
        auto rr = getEffectiveRange(bin.getRhs());
        if (!lr || !rr || lr->isEmptySet() || rr->isEmptySet())
          continue;

        auto propagateRange = [&](Value oldVal, Value newVal) {
          // Never overwrite an existing value's range (e.g. Case A `rem ->
          // lhs`), and inside a narrowed branch never leak path-refined facts
          // into function-global `valRanges`.
          if (newVal == bin.getLhs())
            return;
          if (auto r = getEffectiveRange(oldVal); r && !r->isEmptySet()) {
            if (!scopedOverrides.empty()) {
              scopedOverrides.erase(newVal);
              scopedOverrides.try_emplace(newVal, *r);
            } else {
              valRanges.erase(newVal);
              valRanges.try_emplace(newVal, *r);
            }
          }
        };

        // Case 0: Dynamic range dominance (`0 <= lhs < rhs`, rhs > 0) or
        // strict PTX hardware relational bound (`tid.{x,y,z} < ntid.{x,y,z}`,
        // `ctaid.{x,y,z} < nctaid.{x,y,z}`) -> `div` = 0, `rem` = `lhs`;
        // also provably non-zero self `x / x -> 1`, `x % x -> 0`.
        bool rhsNonZero = !rr->contains(APInt::getZero(intTy.getWidth()));
        bool bothNonNeg = !intTy.isSigned() ||
                          (lr->isAllNonNegative() && rr->isAllNonNegative());
        bool strictlyLessNonNeg =
            (bothNonNeg && rhsNonZero &&
             lr->getUnsignedMax().ult(rr->getUnsignedMin())) ||
            (intTy.getWidth() >= 32 &&
             isStrictSregBoundPair(traceSregRel(bin.getLhs()),
                                   traceSregRel(bin.getRhs())));
        if (strictlyLessNonNeg) {
          builder.setInsertionPoint(bin);
          Value repl =
              (kind == cir::BinOpKind::Div)
                  ? cir::ConstantOp::create(builder, bin.getLoc(),
                                            cir::IntAttr::get(intTy, 0))
                        .getResult()
                  : bin.getLhs();
          propagateRange(bin.getResult(), repl);
          bin.getResult().replaceAllUsesWith(repl);
          toErase.push_back(bin);
          ++numDivRemSimplified;
          continue;
        }
        if (rhsNonZero && bin.getLhs() == bin.getRhs()) {
          builder.setInsertionPoint(bin);
          Value repl =
              cir::ConstantOp::create(
                  builder, bin.getLoc(),
                  cir::IntAttr::get(intTy, kind == cir::BinOpKind::Div ? 1 : 0))
                  .getResult();
          propagateRange(bin.getResult(), repl);
          bin.getResult().replaceAllUsesWith(repl);
          toErase.push_back(bin);
          ++numDivRemSimplified;
          continue;
        }

        if (rr->isSingleElement()) {
          APInt c = *rr->getSingleElement();
          bool divisorOk = intTy.isSigned() ? (c.isStrictlyPositive() &&
                                               lr->isAllNonNegative())
                                            : !c.isZero();
          if (!divisorOk)
            continue;

          builder.setInsertionPoint(bin);
          // Case A0: `c == 1` -> `div` = `lhs`, `rem` = 0.
          if (c.isOne()) {
            Value repl =
                (kind == cir::BinOpKind::Div)
                    ? bin.getLhs()
                    : cir::ConstantOp::create(builder, bin.getLoc(),
                                              cir::IntAttr::get(intTy, 0))
                          .getResult();
            propagateRange(bin.getResult(), repl);
            bin.getResult().replaceAllUsesWith(repl);
            toErase.push_back(bin);
            ++numDivRemSimplified;
            continue;
          }

          // Case A: `0 <= lhs < c` -> `div` = 0, `rem` = `lhs`.
          if (lr->getUnsignedMax().ult(c)) {
            Value repl =
                (kind == cir::BinOpKind::Div)
                    ? cir::ConstantOp::create(builder, bin.getLoc(),
                                              cir::IntAttr::get(intTy, 0))
                          .getResult()
                    : bin.getLhs();
            propagateRange(bin.getResult(), repl);
            bin.getResult().replaceAllUsesWith(repl);
            toErase.push_back(bin);
            ++numDivRemSimplified;
            continue;
          }

          // Case B: `c == 2^k` (k >= 1) -> `div` = `shift right k`, `rem` =
          // `and (c - 1)`.
          if (c.isPowerOf2()) {
            unsigned k = c.logBase2();
            Value repl;
            if (kind == cir::BinOpKind::Div) {
              auto shiftAmt = cir::ConstantOp::create(
                  builder, bin.getLoc(), cir::IntAttr::get(intTy, k));
              repl = cir::ShiftOp::create(builder, bin.getLoc(), intTy,
                                          bin.getLhs(), shiftAmt.getResult(),
                                          /*isShiftleft=*/false)
                         .getResult();
            } else {
              APInt maskVal = c - 1;
              auto mask = cir::ConstantOp::create(
                  builder, bin.getLoc(), cir::IntAttr::get(intTy, maskVal));
              repl = cir::BinOp::create(
                         builder, bin.getLoc(), intTy, cir::BinOpKind::And,
                         bin.getLhs(), mask.getResult(), {}, {}, {}, {}, {}, {})
                         .getResult();
            }
            propagateRange(bin.getResult(), repl);
            bin.getResult().replaceAllUsesWith(repl);
            toErase.push_back(bin);
            ++numDivRemSimplified;
            continue;
          }
        }

        // Case C: Non-negative signed `div`/`rem` by strictly positive
        // (non-power-of-2 constant or dynamic) divisor -> unsigned
        // `udiv`/`urem`, eliminating NVPTX signed-division sign-bit fixup
        // instructions.
        if (intTy.isSigned() && lr->isAllNonNegative() &&
            rr->isAllNonNegative() &&
            !rr->contains(APInt::getZero(intTy.getWidth()))) {
          builder.setInsertionPoint(bin);
          auto uTy = cir::IntType::get(fn.getContext(), intTy.getWidth(),
                                       /*isSigned=*/false);
          Value uLhs =
              cir::CastOp::create(builder, bin.getLoc(), uTy,
                                  cir::CastKind::integral, bin.getLhs())
                  .getResult();
          Value uRhs =
              cir::CastOp::create(builder, bin.getLoc(), uTy,
                                  cir::CastKind::integral, bin.getRhs())
                  .getResult();
          Value uRes = cir::BinOp::create(builder, bin.getLoc(), uTy, kind,
                                          uLhs, uRhs, {}, {}, {}, {}, {}, {})
                           .getResult();
          Value sRes = cir::CastOp::create(builder, bin.getLoc(), intTy,
                                           cir::CastKind::integral, uRes)
                           .getResult();
          propagateRange(bin.getResult(), uRes);
          propagateRange(bin.getResult(), sRes);
          bin.getResult().replaceAllUsesWith(sRes);
          toErase.push_back(bin);
          ++numDivRemSimplified;
          continue;
        }
      }

      // Rewrite 3: Dominated `smin`/`smax`/`umin`/`umax` and non-negative `abs`
      // folding.
      if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op);
          intr && intr.getNumResults() == 1) {
        StringRef name = intr.getIntrinsicName();
        auto resTy = dyn_cast<cir::IntType>(intr.getResult().getType());
        if (resTy && resTy.getWidth() > 0 && resTy.getWidth() <= 64) {
          Value repl;
          if (intr.getNumOperands() == 2 &&
              (name == "smin" || name == "smax" || name == "umin" ||
               name == "umax") &&
              intr.getOperand(0).getType() == resTy &&
              intr.getOperand(1).getType() == resTy) {
            auto lr = getEffectiveRange(intr.getOperand(0));
            auto rr = getEffectiveRange(intr.getOperand(1));
            if (lr && rr && !lr->isEmptySet() && !rr->isEmptySet()) {
              if (name == "smin") {
                if (lr->icmp(CmpInst::ICMP_SLE, *rr))
                  repl = intr.getOperand(0);
                else if (rr->icmp(CmpInst::ICMP_SLE, *lr))
                  repl = intr.getOperand(1);
              } else if (name == "smax") {
                if (lr->icmp(CmpInst::ICMP_SGE, *rr))
                  repl = intr.getOperand(0);
                else if (rr->icmp(CmpInst::ICMP_SGE, *lr))
                  repl = intr.getOperand(1);
              } else if (name == "umin") {
                if (lr->icmp(CmpInst::ICMP_ULE, *rr))
                  repl = intr.getOperand(0);
                else if (rr->icmp(CmpInst::ICMP_ULE, *lr))
                  repl = intr.getOperand(1);
              } else {
                if (lr->icmp(CmpInst::ICMP_UGE, *rr))
                  repl = intr.getOperand(0);
                else if (rr->icmp(CmpInst::ICMP_UGE, *lr))
                  repl = intr.getOperand(1);
              }
            }
            if (!repl && resTy.getWidth() >= 32) {
              SregRelKind rk0 = traceSregRel(intr.getOperand(0));
              SregRelKind rk1 = traceSregRel(intr.getOperand(1));
              bool isMin = (name == "smin" || name == "umin");
              if (isStrictSregBoundPair(rk0, rk1))
                repl = isMin ? intr.getOperand(0) : intr.getOperand(1);
              else if (isStrictSregBoundPair(rk1, rk0))
                repl = isMin ? intr.getOperand(1) : intr.getOperand(0);
            }
          } else if (intr.getNumOperands() == 2 && name == "abs" &&
                     intr.getOperand(0).getType() == resTy) {
            if (auto lr = getEffectiveRange(intr.getOperand(0));
                lr && !lr->isEmptySet() && lr->isAllNonNegative())
              repl = intr.getOperand(0);
          }
          if (repl) {
            intr.getResult().replaceAllUsesWith(repl);
            toErase.push_back(intr);
            ++numCmpsFolded;
            continue;
          }
        }
      }

      // Rewrite 4a: Redundant low-bit mask `x & (2^k - 1) -> x` when
      // `0 <= x <= mask` (unsigned).
      if (auto bin = dyn_cast<cir::BinOp>(op);
          bin && bin.getKind() == cir::BinOpKind::And) {
        auto intTy = dyn_cast<cir::IntType>(bin.getType());
        if (intTy && intTy.getWidth() > 0 && intTy.getWidth() <= 64) {
          auto lr = getEffectiveRange(bin.getLhs());
          auto rr = getEffectiveRange(bin.getRhs());
          if (lr && rr && !lr->isEmptySet() && !rr->isEmptySet()) {
            auto tryMask = [&](const ConstantRange &valR,
                               const ConstantRange &maskR, Value val) -> Value {
              if (!maskR.isSingleElement())
                return Value();
              APInt m = *maskR.getSingleElement();
              if (!((m + 1) & m).isZero())
                return Value();
              if (valR.getUnsignedMax().ule(m))
                return val;
              return Value();
            };
            Value repl = tryMask(*lr, *rr, bin.getLhs());
            if (!repl)
              repl = tryMask(*rr, *lr, bin.getRhs());
            if (repl) {
              bin.getResult().replaceAllUsesWith(repl);
              toErase.push_back(bin);
              ++numDivRemSimplified;
              continue;
            }
          }
        }
      }

      // Rewrite 4c: Stamp exact `nuw`/`nsw` on proven non-overflowing integer
      // `add`/`sub`/`mul` (and `nsw` on `inc`/`dec`/`minus`) so downstream
      // lowering emits `add/sub/mul nuw nsw` for LLVM SCEV/InstCombine/NVPTX
      // addressing-mode folding.
      if (auto bin = dyn_cast<cir::BinOp>(op); bin && !bin.getSaturated()) {
        auto k = bin.getKind();
        if (k == cir::BinOpKind::Add || k == cir::BinOpKind::Sub ||
            k == cir::BinOpKind::Mul) {
          auto intTy = dyn_cast<cir::IntType>(bin.getType());
          if (intTy && intTy.getWidth() >= 2 && intTy.getWidth() <= 64) {
            auto lr = getEffectiveRange(bin.getLhs());
            auto rr = getEffectiveRange(bin.getRhs());
            if (lr && rr && !lr->isEmptySet() && !rr->isEmptySet() &&
                !(lr->isFullSet() && rr->isFullSet())) {
              using OR = ConstantRange::OverflowResult;
              if (!bin.getNoUnsignedWrap()) {
                OR uov = k == cir::BinOpKind::Add
                             ? lr->unsignedAddMayOverflow(*rr)
                             : (k == cir::BinOpKind::Sub
                                    ? lr->unsignedSubMayOverflow(*rr)
                                    : lr->unsignedMulMayOverflow(*rr));
                if (uov == OR::NeverOverflows)
                  bin.setNoUnsignedWrap(true);
              }
              auto signedMulNeverOverflows =
                  [](const ConstantRange &a, const ConstantRange &b) -> bool {
                if (a.isSignWrappedSet() || b.isSignWrappedSet())
                  return false;
                APInt as[2] = {a.getSignedMin(), a.getSignedMax()};
                APInt bs[2] = {b.getSignedMin(), b.getSignedMax()};
                for (const APInt &x : as)
                  for (const APInt &y : bs) {
                    bool ov = false;
                    (void)x.smul_ov(y, ov);
                    if (ov)
                      return false;
                  }
                return true;
              };
              if (!bin.getNoSignedWrap()) {
                bool neverOv =
                    k == cir::BinOpKind::Add
                        ? (lr->signedAddMayOverflow(*rr) == OR::NeverOverflows)
                        : (k == cir::BinOpKind::Sub
                               ? (lr->signedSubMayOverflow(*rr) ==
                                  OR::NeverOverflows)
                               : signedMulNeverOverflows(*lr, *rr));
                if (neverOv)
                  bin.setNoSignedWrap(true);
              }
            }
          }
        }
      } else if (auto un = dyn_cast<cir::UnaryOp>(op);
                 un && !un.getNoSignedWrap()) {
        auto k = un.getKind();
        if (k == cir::UnaryOpKind::Inc || k == cir::UnaryOpKind::Dec ||
            k == cir::UnaryOpKind::Minus) {
          auto intTy = dyn_cast<cir::IntType>(un.getType());
          if (intTy && intTy.getWidth() >= 2 && intTy.getWidth() <= 64) {
            if (auto sr = getEffectiveRange(un.getInput());
                sr && !sr->isEmptySet() && !sr->isFullSet()) {
              unsigned w = intTy.getWidth();
              using OR = ConstantRange::OverflowResult;
              OR sov =
                  k == cir::UnaryOpKind::Inc
                      ? sr->signedAddMayOverflow(ConstantRange(APInt(w, 1)))
                      : (k == cir::UnaryOpKind::Dec
                             ? sr->signedSubMayOverflow(
                                   ConstantRange(APInt(w, 1)))
                             : ConstantRange(APInt::getZero(w))
                                   .signedSubMayOverflow(*sr));
              if (sov == OR::NeverOverflows)
                un.setNoSignedWrap(true);
            }
          }
        }
      }

      // Rewrite 4b: Fold pure integer ops whose proven `ConstantRange` is a
      // single constant (e.g. `(tid.x & 31) >> 5 -> 0`, `tid.x` under
      // `maxntid=1 -> 0`). Never folds side-effecting ops or trapping div/rem
      // or UB shifts (`amt >= width`).
      if (op->getNumResults() == 1 && !isa<cir::ConstantOp>(op)) {
        auto resTy = dyn_cast<cir::IntType>(op->getResult(0).getType());
        if (resTy && resTy.getWidth() > 0 && resTy.getWidth() <= 64) {
          bool pureFoldable = false;
          if (auto bin = dyn_cast<cir::BinOp>(op)) {
            auto k = bin.getKind();
            pureFoldable =
                k == cir::BinOpKind::Add || k == cir::BinOpKind::Sub ||
                k == cir::BinOpKind::Mul || k == cir::BinOpKind::And ||
                k == cir::BinOpKind::Or || k == cir::BinOpKind::Xor;
          } else if (auto sh = dyn_cast<cir::ShiftOp>(op)) {
            if (auto ar = getEffectiveRange(sh.getAmount());
                ar && !ar->isEmptySet() &&
                ar->getUnsignedMax().ult(resTy.getWidth()))
              pureFoldable = true;
          } else if (auto castOp = dyn_cast<cir::CastOp>(op)) {
            pureFoldable = castOp.getKind() == cir::CastKind::integral ||
                           castOp.getKind() == cir::CastKind::bool_to_int;
          } else if (isa<cir::UnaryOp, cir::SelectOp>(op)) {
            pureFoldable = true;
          } else if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
            StringRef name = intr.getIntrinsicName();
            if (intr.getNumOperands() == 0 &&
                nvptxSregRange(name, resTy.getWidth(), maxntid).has_value())
              pureFoldable = true;
            else if (intr.getNumOperands() == 2 &&
                     (name == "smin" || name == "smax" || name == "umin" ||
                      name == "umax" || name == "abs"))
              pureFoldable = true;
          }
          if (pureFoldable) {
            if (auto r = getEffectiveRange(op->getResult(0));
                r && r->isSingleElement()) {
              builder.setInsertionPoint(op);
              auto cst = cir::ConstantOp::create(
                  builder, op->getLoc(),
                  cir::IntAttr::get(resTy, *r->getSingleElement()));
              op->getResult(0).replaceAllUsesWith(cst.getResult());
              toErase.push_back(op);
              ++numCmpsFolded;
              continue;
            }
          }
        }
      }
    }
  };

  for (Block &b : fn.getBody())
    rewriteBlock(rewriteBlock, b);

  for (Operation *op : toErase)
    if (cir::hasNoNonDebugUses(op))
      cir::eraseWithDebugUses(op);
}

} // namespace

std::unique_ptr<Pass> mlir::createSregRangeSimplifyPass() {
  return std::make_unique<SregRangeSimplifyPass>();
}
