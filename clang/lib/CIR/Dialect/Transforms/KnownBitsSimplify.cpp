//===- KnownBitsSimplify.cpp - KnownBits integer simplification in CIR ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Uses `llvm::KnownBits` to track known-zero and known-one bits across integer
// operations in CIR (`cir.const`, integral `cir.cast`, `cir.binop`,
// `cir.shift`, `cir.unary`, `cir.select`, `cir.ternary`), then simplifies
// redundant bitmasks (`and`/`or`/`xor`), collapses fully known results, and
// folds proven `cir.cmp` and `int_to_bool` casts.
//
//===----------------------------------------------------------------------===//

#include "NvptxSregBounds.h"
#include "mlir/IR/Builders.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/TargetParser/Triple.h"

#include <optional>

using namespace mlir;
using llvm::APInt;
using llvm::KnownBits;

namespace mlir {
#define GEN_PASS_DEF_KNOWNBITSSIMPLIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

constexpr unsigned kMaxIntWidth = 64;

std::optional<unsigned> getSupportedIntWidth(Type t) {
  if (auto it = dyn_cast<cir::IntType>(t)) {
    unsigned w = it.getWidth();
    if (w >= 1 && w <= kMaxIntWidth)
      return w;
  }
  return std::nullopt;
}

bool isValidKnownBits(const KnownBits &kb) {
  return kb.getBitWidth() > 0 && !kb.hasConflict();
}

KnownBits lookupKnownBits(Value v, const DenseMap<Value, KnownBits> &known) {
  auto it = known.find(v);
  if (it != known.end())
    return it->second;
  if (auto w = getSupportedIntWidth(v.getType()))
    return KnownBits(*w);
  return KnownBits(1);
}

std::optional<KnownBits>
computeKnownBitsForOp(Operation *op, const DenseMap<Value, KnownBits> &known,
                      bool isNVPTX, const cir::MaxNTIDBounds &nvptxBounds) {
  if (op->getNumResults() != 1)
    return std::nullopt;
  auto wOpt = getSupportedIntWidth(op->getResult(0).getType());
  if (!wOpt)
    return std::nullopt;
  unsigned w = *wOpt;

  if (auto cst = dyn_cast<cir::ConstantOp>(op)) {
    if (auto ia = dyn_cast<cir::IntAttr>(cst.getValue()))
      return KnownBits::makeConstant(ia.getValue().zextOrTrunc(w));
    return std::nullopt;
  }

  if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
    StringRef name = intr.getIntrinsicName();
    if (isNVPTX && intr.getNumOperands() == 0) {
      if (auto cr = cir::nvptxSregRange(name, w, nvptxBounds))
        return cr->toKnownBits();
    }
    if (intr.getNumOperands() == 2 &&
        (name == "smin" || name == "smax" || name == "umin" ||
         name == "umax") &&
        intr.getOperand(0).getType() == op->getResult(0).getType() &&
        intr.getOperand(1).getType() == op->getResult(0).getType()) {
      KnownBits lk = lookupKnownBits(intr.getOperand(0), known);
      KnownBits rk = lookupKnownBits(intr.getOperand(1), known);
      if (lk.getBitWidth() == w && rk.getBitWidth() == w) {
        if (name == "smin")
          return KnownBits::smin(lk, rk);
        if (name == "smax")
          return KnownBits::smax(lk, rk);
        if (name == "umin")
          return KnownBits::umin(lk, rk);
        return KnownBits::umax(lk, rk);
      }
    }
    if (intr.getNumOperands() == 2 && name == "abs" &&
        intr.getOperand(0).getType() == op->getResult(0).getType()) {
      KnownBits lk = lookupKnownBits(intr.getOperand(0), known);
      if (lk.getBitWidth() == w) {
        bool intMinPoison = false;
        if (auto c = intr.getOperand(1).getDefiningOp<cir::ConstantOp>())
          if (auto ba = dyn_cast<cir::BoolAttr>(c.getValue()))
            intMinPoison = ba.getValue();
        return lk.abs(intMinPoison);
      }
    }
    if (intr.getNumOperands() == 1 && name == "bswap" && w >= 16 &&
        w % 16 == 0 &&
        intr.getOperand(0).getType() == op->getResult(0).getType()) {
      KnownBits lk = lookupKnownBits(intr.getOperand(0), known);
      if (lk.getBitWidth() == w) {
        KnownBits swapped(w);
        swapped.Zero = lk.Zero.byteSwap();
        swapped.One = lk.One.byteSwap();
        return swapped;
      }
    }
    if (intr.getNumOperands() == 1 && name == "bitreverse" &&
        intr.getOperand(0).getType() == op->getResult(0).getType()) {
      KnownBits lk = lookupKnownBits(intr.getOperand(0), known);
      if (lk.getBitWidth() == w)
        return lk.reverseBits();
    }
    if ((name == "fshl" || name == "fshr") && intr.getNumOperands() == 3 &&
        intr.getOperand(0).getType() == op->getResult(0).getType() &&
        intr.getOperand(1).getType() == op->getResult(0).getType() &&
        intr.getOperand(2).getType() == op->getResult(0).getType()) {
      KnownBits ak = lookupKnownBits(intr.getOperand(0), known);
      KnownBits bk = lookupKnownBits(intr.getOperand(1), known);
      KnownBits sk = lookupKnownBits(intr.getOperand(2), known);
      if (ak.getBitWidth() == w && bk.getBitWidth() == w &&
          sk.getBitWidth() == w && sk.isConstant()) {
        unsigned sh = static_cast<unsigned>(sk.getConstant().urem(w));
        if (sh == 0)
          return name == "fshl" ? ak : bk;
        unsigned lsh = name == "fshl" ? sh : (w - sh);
        unsigned rsh = w - lsh;
        KnownBits out(w);
        out.Zero = ak.Zero.shl(lsh) | bk.Zero.lshr(rsh);
        out.One = ak.One.shl(lsh) | bk.One.lshr(rsh);
        return out;
      }
    }
    if (((name == "ctpop" && intr.getNumOperands() == 1) ||
         ((name == "ctlz" || name == "cttz") && intr.getNumOperands() == 2)) &&
        intr.getOperand(0).getType() == op->getResult(0).getType()) {
      KnownBits lk = lookupKnownBits(intr.getOperand(0), known);
      if (lk.getBitWidth() == w) {
        unsigned lo = 0, hi = w;
        if (name == "ctpop") {
          lo = lk.countMinPopulation();
          hi = lk.countMaxPopulation();
        } else {
          bool isZeroPoison = false;
          if (auto c = intr.getOperand(1).getDefiningOp<cir::ConstantOp>())
            if (auto ba = dyn_cast<cir::BoolAttr>(c.getValue()))
              isZeroPoison = ba.getValue();
          if (name == "ctlz") {
            lo = lk.countMinLeadingZeros();
            hi = lk.countMaxLeadingZeros();
          } else {
            lo = lk.Zero.countr_one();
            hi = lk.countMaxTrailingZeros();
          }
          if (isZeroPoison) {
            // If input is provably zero under `is_zero_poison = true`, the
            // result is poison — leave unknown rather than folding.
            if (lo == w)
              return std::nullopt;
            if (hi == w)
              hi = w - 1;
          }
        }
        if (lo == hi)
          return KnownBits::makeConstant(APInt(w, lo));
        if (w == 1)
          return KnownBits(1);
        return llvm::ConstantRange(APInt(w, lo), APInt(w, hi) + 1)
            .toKnownBits();
      }
    }
    if (name == "abs" && intr.getNumOperands() == 2 &&
        intr.getOperand(0).getType() == intr.getResult().getType()) {
      bool intMinPoison = false;
      if (auto c = intr.getOperand(1).getDefiningOp<cir::ConstantOp>())
        if (auto ba = dyn_cast<cir::BoolAttr>(c.getValue()))
          intMinPoison = ba.getValue();
      KnownBits ak = lookupKnownBits(intr.getOperand(0), known);
      if (ak.getBitWidth() == w) {
        if (intMinPoison && ak.isConstant() &&
            ak.getConstant().isMinSignedValue())
          return std::nullopt;
        return ak.abs(intMinPoison);
      }
    }
  }

  if (auto cast = dyn_cast<cir::CastOp>(op)) {
    auto k = cast.getKind();
    if (k == cir::CastKind::integral) {
      Value src = cast.getSrc();
      auto srcIntTy = dyn_cast<cir::IntType>(src.getType());
      if (!srcIntTy || srcIntTy.getWidth() == 0 ||
          srcIntTy.getWidth() > kMaxIntWidth)
        return std::nullopt;
      KnownBits sk = lookupKnownBits(src, known);
      if (w == srcIntTy.getWidth())
        return sk;
      if (w < srcIntTy.getWidth())
        return sk.trunc(w);
      return srcIntTy.isSigned() ? sk.sext(w) : sk.zext(w);
    }
    if (k == cir::CastKind::bool_to_int) {
      Value src = cast.getSrc();
      if (auto cst = src.getDefiningOp<cir::ConstantOp>()) {
        if (auto ba = dyn_cast<cir::BoolAttr>(cst.getValue()))
          return KnownBits::makeConstant(APInt(w, ba.getValue() ? 1 : 0));
      }
      // `bool_to_int` yields 0 or 1: all bits above bit 0 are known zero!
      KnownBits res(w);
      if (w > 1)
        res.Zero.setBitsFrom(1);
      return res;
    }
    return std::nullopt;
  }

  if (auto un = dyn_cast<cir::UnaryOp>(op)) {
    KnownBits sk = lookupKnownBits(un.getInput(), known);
    if (sk.getBitWidth() == w) {
      switch (un.getKind()) {
      case cir::UnaryOpKind::Not: {
        KnownBits flipped(w);
        flipped.Zero = sk.One;
        flipped.One = sk.Zero;
        return flipped;
      }
      case cir::UnaryOpKind::Plus:
        return sk;
      case cir::UnaryOpKind::Minus:
        return KnownBits::computeForAddSub(
            /*Add=*/false, /*NSW=*/false, /*NUW=*/false,
            KnownBits::makeConstant(APInt::getZero(w)), sk);
      case cir::UnaryOpKind::Inc:
        return KnownBits::computeForAddSub(
            /*Add=*/true, /*NSW=*/false, /*NUW=*/false, sk,
            KnownBits::makeConstant(APInt(w, 1)));
      case cir::UnaryOpKind::Dec:
        return KnownBits::computeForAddSub(
            /*Add=*/false, /*NSW=*/false, /*NUW=*/false, sk,
            KnownBits::makeConstant(APInt(w, 1)));
      }
    }
    return std::nullopt;
  }

  if (auto bin = dyn_cast<cir::BinOp>(op)) {
    auto intTy = dyn_cast<cir::IntType>(bin.getType());
    if (!intTy)
      return std::nullopt;
    KnownBits lk = lookupKnownBits(bin.getLhs(), known);
    KnownBits rk = lookupKnownBits(bin.getRhs(), known);
    if (lk.getBitWidth() != w || rk.getBitWidth() != w)
      return std::nullopt;
    switch (bin.getKind()) {
    case cir::BinOpKind::And:
      return lk & rk;
    case cir::BinOpKind::Or:
      return lk | rk;
    case cir::BinOpKind::Xor:
      return lk ^ rk;
    case cir::BinOpKind::Add:
      return KnownBits::computeForAddSub(/*Add=*/true, /*NSW=*/false,
                                         /*NUW=*/false, lk, rk);
    case cir::BinOpKind::Sub:
      return KnownBits::computeForAddSub(/*Add=*/false, /*NSW=*/false,
                                         /*NUW=*/false, lk, rk);
    case cir::BinOpKind::Mul:
      return KnownBits::mul(lk, rk);
    case cir::BinOpKind::Div:
      if (!rk.One.isZero()) {
        if (!intTy.isSigned())
          return KnownBits::udiv(lk, rk);
        if (rk.isNonNegative() || lk.isNonNegative())
          return KnownBits::sdiv(lk, rk);
      }
      return std::nullopt;
    case cir::BinOpKind::Rem:
      if (!rk.One.isZero()) {
        if (!intTy.isSigned())
          return KnownBits::urem(lk, rk);
        if (rk.isNonNegative() || lk.isNonNegative())
          return KnownBits::srem(lk, rk);
      }
      return std::nullopt;
    default:
      return std::nullopt;
    }
  }

  if (auto sh = dyn_cast<cir::ShiftOp>(op)) {
    auto intTy = dyn_cast<cir::IntType>(sh.getType());
    auto amtTy = dyn_cast<cir::IntType>(sh.getAmount().getType());
    if (!intTy || !amtTy || amtTy.getWidth() == 0 ||
        amtTy.getWidth() > kMaxIntWidth)
      return std::nullopt;
    KnownBits lk = lookupKnownBits(sh.getValue(), known);
    KnownBits ak = lookupKnownBits(sh.getAmount(), known);
    if (lk.getBitWidth() != w)
      return std::nullopt;
    // Require shift amount strictly < w (unsigned) to avoid UB shifts.
    APInt maxAmt = ak.getMaxValue();
    if (maxAmt.uge(w))
      return std::nullopt;
    KnownBits akW = ak.getBitWidth() == w
                        ? ak
                        : (ak.getBitWidth() < w ? ak.zext(w) : ak.trunc(w));
    if (sh.getIsShiftleft())
      return KnownBits::shl(lk, akW);
    return intTy.isSigned() ? KnownBits::ashr(lk, akW)
                            : KnownBits::lshr(lk, akW);
  }

  if (auto sel = dyn_cast<cir::SelectOp>(op)) {
    KnownBits tk = lookupKnownBits(sel.getTrueValue(), known);
    KnownBits fk = lookupKnownBits(sel.getFalseValue(), known);
    if (tk.getBitWidth() == w && fk.getBitWidth() == w)
      return tk.intersectWith(fk);
    return std::nullopt;
  }

  if (auto tern = dyn_cast<cir::TernaryOp>(op)) {
    Region &tr = tern.getTrueRegion(), &fr = tern.getFalseRegion();
    if (!tr.hasOneBlock() || !fr.hasOneBlock())
      return std::nullopt;
    auto ty = dyn_cast<cir::YieldOp>(
        tr.front().getTerminator()); // debug-ops: block terminator only
    auto fy = dyn_cast<cir::YieldOp>(
        fr.front().getTerminator()); // debug-ops: block terminator only
    if (!ty || !fy || ty.getNumOperands() != 1 || fy.getNumOperands() != 1)
      return std::nullopt;
    KnownBits tk = lookupKnownBits(ty.getOperand(0), known);
    KnownBits fk = lookupKnownBits(fy.getOperand(0), known);
    if (tk.getBitWidth() == w && fk.getBitWidth() == w)
      return tk.intersectWith(fk);
    return std::nullopt;
  }

  return std::nullopt;
}

/// True when `op` is pure and cannot produce UB/poison for any value consistent
/// with its operands' KnownBits, so replacing it with its exact constant or an
/// existing SSA operand is always sound.
bool isSafeToFoldOp(Operation *op, const DenseMap<Value, KnownBits> &known) {
  if (auto bin = dyn_cast<cir::BinOp>(op)) {
    auto k = bin.getKind();
    if (k == cir::BinOpKind::And || k == cir::BinOpKind::Or ||
        k == cir::BinOpKind::Xor)
      return true;
    if (k == cir::BinOpKind::Add || k == cir::BinOpKind::Sub ||
        k == cir::BinOpKind::Mul)
      return !bin.getNoSignedWrap() && !bin.getNoUnsignedWrap();
    if (k == cir::BinOpKind::Div || k == cir::BinOpKind::Rem) {
      auto intTy = dyn_cast<cir::IntType>(bin.getType());
      if (!intTy || intTy.isSigned())
        return false;
      KnownBits rk = lookupKnownBits(bin.getRhs(), known);
      return !rk.One.isZero();
    }
    return false;
  }
  if (auto sh = dyn_cast<cir::ShiftOp>(op)) {
    auto intTy = dyn_cast<cir::IntType>(sh.getType());
    if (!intTy)
      return false;
    KnownBits ak = lookupKnownBits(sh.getAmount(), known);
    return ak.getMaxValue().ult(intTy.getWidth());
  }
  if (auto un = dyn_cast<cir::UnaryOp>(op))
    return un.getKind() == cir::UnaryOpKind::Not;
  if (auto cast = dyn_cast<cir::CastOp>(op))
    return cast.getKind() == cir::CastKind::integral ||
           cast.getKind() == cir::CastKind::bool_to_int;
  if (isa<cir::SelectOp>(op))
    return true;
  if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op);
      intr && intr.getNumResults() == 1) {
    StringRef name = intr.getIntrinsicName();
    Type rty = intr.getResult().getType();
    auto w = getSupportedIntWidth(rty);
    if (!w)
      return false;
    if (name == "bswap" && intr.getNumOperands() == 1 &&
        intr.getOperand(0).getType() == rty &&
        (*w == 16 || *w == 32 || *w == 64))
      return true;
    if (name == "bitreverse" && intr.getNumOperands() == 1 &&
        intr.getOperand(0).getType() == rty)
      return true;
    if ((name == "fshl" || name == "fshr") && intr.getNumOperands() == 3 &&
        intr.getOperand(0).getType() == rty &&
        intr.getOperand(1).getType() == rty &&
        intr.getOperand(2).getType() == rty)
      return true;
  }
  return false;
}

std::optional<bool>
evalCmpFromKnownBits(cir::CmpOp cmp, const DenseMap<Value, KnownBits> &known) {
  auto intTy = dyn_cast<cir::IntType>(cmp.getLhs().getType());
  if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > kMaxIntWidth)
    return std::nullopt;
  if (cmp.getRhs().getType() != intTy)
    return std::nullopt;
  KnownBits lk = lookupKnownBits(cmp.getLhs(), known);
  KnownBits rk = lookupKnownBits(cmp.getRhs(), known);
  if (lk.getBitWidth() != intTy.getWidth() ||
      rk.getBitWidth() != intTy.getWidth())
    return std::nullopt;

  bool isSigned = intTy.isSigned();
  switch (cmp.getKind()) {
  case cir::CmpOpKind::eq:
    return KnownBits::eq(lk, rk);
  case cir::CmpOpKind::ne:
    return KnownBits::ne(lk, rk);
  case cir::CmpOpKind::lt:
    return isSigned ? KnownBits::slt(lk, rk) : KnownBits::ult(lk, rk);
  case cir::CmpOpKind::le:
    return isSigned ? KnownBits::sle(lk, rk) : KnownBits::ule(lk, rk);
  case cir::CmpOpKind::gt:
    return isSigned ? KnownBits::sgt(lk, rk) : KnownBits::ugt(lk, rk);
  case cir::CmpOpKind::ge:
    return isSigned ? KnownBits::sge(lk, rk) : KnownBits::uge(lk, rk);
  default:
    return std::nullopt;
  }
  return std::nullopt;
}

struct KnownBitsSimplifyPass
    : public impl::KnownBitsSimplifyBase<KnownBitsSimplifyPass> {
  void runOnOperation() override {
    ModuleOp mod = getOperation();
    OpBuilder builder(mod.getContext());
    bool isNVPTX = false;
    if (auto tripleAttr = mod->getAttrOfType<StringAttr>(
            cir::CIRDialect::getTripleAttrName()))
      isNVPTX = llvm::Triple(tripleAttr.getValue()).isNVPTX();

    mod.walk([&](cir::FuncOp fn) {
      if (fn.isDeclaration() || fn.getBody().empty() ||
          fn.getOptNone() || // debug-ops: empty function body check
          cir::findUnmodeledControlFlow(fn))
        return;

      cir::MaxNTIDBounds nvptxBounds =
          isNVPTX ? cir::parseNVPTXMaxNTID(fn) : cir::MaxNTIDBounds{};

      // Single-pass forward KnownBits propagation over structured CIR in block
      // order (converges in 1-2 rounds on structured regions; block arguments
      // stay conservative unknown so loops never over-narrow).
      DenseMap<Value, KnownBits> known;
      auto updateKnown = [&](Value v, const KnownBits &kb) -> bool {
        if (!isValidKnownBits(kb))
          return false;
        auto it = known.find(v);
        if (it != known.end() && it->second == kb)
          return false;
        known.erase(v);
        known.try_emplace(v, kb);
        return true;
      };

      constexpr unsigned kMaxPropRounds = 4;
      for (unsigned round = 0; round < kMaxPropRounds; ++round) {
        bool changed = false;
        fn.getBody().walk([&](Operation *op) {
          if (auto kb = computeKnownBitsForOp(op, known, isNVPTX, nvptxBounds))
            changed |= updateKnown(op->getResult(0), *kb);
        });
        if (!changed)
          break;
      }

      // Apply exact simplifications and collect dead ops.
      SmallVector<Operation *> toErase;
      SmallVector<Operation *> createdOrs;
      SmallVector<Operation *> deadCandidates;
      fn.getBody().walk([&](Operation *op) {
        builder.setInsertionPoint(op);

        // 1. Fold `cir.cmp` when KnownBits prove the predicate.
        if (auto cmp = dyn_cast<cir::CmpOp>(op)) {
          if (auto res = evalCmpFromKnownBits(cmp, known)) {
            auto cst = cir::ConstantOp::create(
                builder, cmp.getLoc(),
                cir::BoolAttr::get(cmp.getContext(), *res));
            cmp.getResult().replaceAllUsesWith(cst.getResult());
            toErase.push_back(cmp);
            ++numCmpsFolded;
          }
          return;
        }

        // 2. Fold `cir.cast int_to_bool` when any bit is known 1 or all 0.
        if (auto cast = dyn_cast<cir::CastOp>(op);
            cast && cast.getKind() == cir::CastKind::int_to_bool) {
          if (auto w = getSupportedIntWidth(cast.getSrc().getType())) {
            KnownBits sk = lookupKnownBits(cast.getSrc(), known);
            if (sk.getBitWidth() == *w) {
              if (!sk.One.isZero() || sk.isZero()) {
                auto cst = cir::ConstantOp::create(
                    builder, cast.getLoc(),
                    cir::BoolAttr::get(cast.getContext(), !sk.One.isZero()));
                cast.getResult().replaceAllUsesWith(cst.getResult());
                toErase.push_back(cast);
                ++numCmpsFolded;
              }
            }
          }
          return;
        }

        if (op->getNumResults() != 1)
          return;
        Value res = op->getResult(0);
        auto intTy = dyn_cast<cir::IntType>(res.getType());
        if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > kMaxIntWidth)
          return;
        if (isa<cir::ConstantOp>(op))
          return;

        // 3. Collapse fully known constant ops (only UB-free ops).
        if (isSafeToFoldOp(op, known)) {
          auto it = known.find(res);
          if (it != known.end() && it->second.isConstant()) {
            KnownBits kb = it->second;
            auto cst = cir::ConstantOp::create(
                builder, op->getLoc(),
                cir::IntAttr::get(intTy, kb.getConstant()));
            known.try_emplace(cst.getResult(), kb);
            res.replaceAllUsesWith(cst.getResult());
            toErase.push_back(op);
            ++numConstsFolded;
            return;
          }
        }

        // 3b. Involution and zero-shift elimination on `bswap`, `bitreverse`,
        //     `fshl`, and `fshr`.
        if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
          StringRef name = intr.getIntrinsicName();
          unsigned w = intTy.getWidth();
          if (((name == "bswap" && (w == 16 || w == 32 || w == 64)) ||
               name == "bitreverse") &&
              intr.getNumOperands() == 1 &&
              intr.getOperand(0).getType() == intTy) {
            if (auto inner = intr.getOperand(0)
                                 .getDefiningOp<cir::LLVMIntrinsicCallOp>();
                inner && inner.getIntrinsicName() == name &&
                inner.getNumOperands() == 1 &&
                inner.getOperand(0).getType() == intTy) {
              res.replaceAllUsesWith(inner.getOperand(0));
              toErase.push_back(intr);
              deadCandidates.push_back(inner);
              ++numBitOpsSimplified;
              return;
            }
          }
          if ((name == "fshl" || name == "fshr") &&
              intr.getNumOperands() == 3 &&
              intr.getOperand(0).getType() == intTy &&
              intr.getOperand(1).getType() == intTy &&
              intr.getOperand(2).getType() == intTy) {
            KnownBits sk = lookupKnownBits(intr.getOperand(2), known);
            if (sk.getBitWidth() == w && sk.isConstant() &&
                sk.getConstant().urem(w) == 0) {
              Value repl =
                  name == "fshl" ? intr.getOperand(0) : intr.getOperand(1);
              res.replaceAllUsesWith(repl);
              toErase.push_back(intr);
              ++numBitOpsSimplified;
              return;
            }
          }
          if (name == "abs" && intr.getNumOperands() == 2 &&
              intr.getOperand(0).getType() == intTy) {
            KnownBits ak = lookupKnownBits(intr.getOperand(0), known);
            if (ak.getBitWidth() == w && ak.isNonNegative()) {
              res.replaceAllUsesWith(intr.getOperand(0));
              toErase.push_back(intr);
              ++numBitOpsSimplified;
              return;
            }
          }
        }

        // 4. Disjoint-bit `add -> or`, borrow-free `sub -> xor`, redundant
        //    bitwise masks, and demanded-bits `(a | b) & m` / `(a ^ b) & m`.
        if (auto bin = dyn_cast<cir::BinOp>(op)) {
          Value lhs = bin.getLhs(), rhs = bin.getRhs();
          if (lhs.getType() != intTy || rhs.getType() != intTy)
            return;
          KnownBits lk = lookupKnownBits(lhs, known);
          KnownBits rk = lookupKnownBits(rhs, known);
          if (lk.getBitWidth() != intTy.getWidth() ||
              rk.getBitWidth() != intTy.getWidth())
            return;

          // 4a. Disjoint-bit `add` (`(lk.Zero | rk.Zero).isAllOnes()`) has zero
          // carry at every bit position (so overflow is impossible even under
          // `nsw`/`nuw`): fold `x + 0 -> x`, else rewrite to `cir.binop(or)` so
          // downstream bitfield extractions fire in the same pass!
          // 4a-divrem. Power-of-2 `div`/`rem` when unsigned, or signed with
          // known-non-negative dividend (`lk.isNonNegative()`) and strictly
          // positive power-of-2 divisor (`c > 0`, `c.isPowerOf2()`):
          // `c == 1` -> `lhs`/`0`; `c == 2^k` -> `shift(right, lhs, k)` /
          // `and(lhs, c - 1)`.
          if ((bin.getKind() == cir::BinOpKind::Div ||
               bin.getKind() == cir::BinOpKind::Rem) &&
              !bin.getSaturated() && rk.isConstant()) {
            APInt c = rk.getConstant();
            bool okPow2 = intTy.isSigned()
                              ? (lk.isNonNegative() && c.isStrictlyPositive() &&
                                 c.isPowerOf2())
                              : c.isPowerOf2();
            if (okPow2) {
              unsigned k = c.logBase2();
              if (k == 0) {
                Value repl =
                    (bin.getKind() == cir::BinOpKind::Div)
                        ? lhs
                        : cir::ConstantOp::create(builder, bin.getLoc(),
                                                  cir::IntAttr::get(intTy, 0))
                              .getResult();
                res.replaceAllUsesWith(repl);
                toErase.push_back(bin);
                ++numBitOpsSimplified;
                return;
              }
              Value repl;
              if (bin.getKind() == cir::BinOpKind::Div) {
                auto amt = cir::ConstantOp::create(builder, bin.getLoc(),
                                                   cir::IntAttr::get(intTy, k));
                repl = cir::ShiftOp::create(builder, bin.getLoc(), intTy, lhs,
                                            amt.getResult(),
                                            /*isShiftleft=*/false)
                           .getResult();
              } else {
                auto mask = cir::ConstantOp::create(
                    builder, bin.getLoc(), cir::IntAttr::get(intTy, c - 1));
                repl = cir::BinOp::create(
                           builder, bin.getLoc(), intTy, cir::BinOpKind::And,
                           lhs, mask.getResult(), {}, {}, {}, {}, {}, {})
                           .getResult();
              }
              if (auto it = known.find(res); it != known.end()) {
                KnownBits saved = it->second;
                known.try_emplace(repl, std::move(saved));
              }
              res.replaceAllUsesWith(repl);
              toErase.push_back(bin);
              ++numBitOpsSimplified;
              return;
            }
          }

          // 4a-sub. Borrow-free `sub` (`(lk.One | rk.Zero).isAllOnes()`) has
          // zero borrow at every bit position (so neither unsigned nor signed
          // overflow can occur): fold `x - 0 -> x`, else rewrite to `xor`.
          if (bin.getKind() == cir::BinOpKind::Sub && !bin.getSaturated() &&
              (lk.One | rk.Zero).isAllOnes()) {
            if (rk.isZero()) {
              res.replaceAllUsesWith(lhs);
              toErase.push_back(bin);
              ++numBitOpsSimplified;
              return;
            }
            auto xorOp = cir::BinOp::create(builder, bin.getLoc(), intTy,
                                            cir::BinOpKind::Xor, lhs, rhs, {},
                                            {}, {}, {}, {}, {});
            KnownBits xorKB = lk ^ rk;
            if (auto it = known.find(res); it != known.end())
              xorKB = it->second;
            known.try_emplace(xorOp.getResult(), std::move(xorKB));
            res.replaceAllUsesWith(xorOp.getResult());
            toErase.push_back(bin);
            ++numBitOpsSimplified;
            return;
          }

          if (bin.getKind() == cir::BinOpKind::Add && !bin.getSaturated() &&
              (lk.Zero | rk.Zero).isAllOnes()) {
            if (rk.isZero()) {
              res.replaceAllUsesWith(lhs);
              toErase.push_back(bin);
              ++numBitOpsSimplified;
              return;
            }
            if (lk.isZero()) {
              res.replaceAllUsesWith(rhs);
              toErase.push_back(bin);
              ++numBitOpsSimplified;
              return;
            }
            auto orOp = cir::BinOp::create(builder, bin.getLoc(), intTy,
                                           cir::BinOpKind::Or, lhs, rhs, {}, {},
                                           {}, {}, {}, {});
            KnownBits orKB = lk | rk;
            if (auto it = known.find(res); it != known.end())
              orKB = it->second;
            known.try_emplace(orOp.getResult(), std::move(orKB));
            res.replaceAllUsesWith(orOp.getResult());
            toErase.push_back(bin);
            createdOrs.push_back(orOp);
            ++numBitOpsSimplified;
            return;
          }

          Value repl;
          switch (bin.getKind()) {
          case cir::BinOpKind::And:
            if ((lk.Zero | rk.One).isAllOnes())
              repl = lhs;
            else if ((rk.Zero | lk.One).isAllOnes())
              repl = rhs;
            break;
          case cir::BinOpKind::Or:
            if ((rk.Zero | lk.One).isAllOnes())
              repl = lhs;
            else if ((lk.Zero | rk.One).isAllOnes())
              repl = rhs;
            break;
          case cir::BinOpKind::Xor:
            if (rk.isZero())
              repl = lhs;
            else if (lk.isZero())
              repl = rhs;
            break;
          default:
            break;
          }
          if (repl) {
            res.replaceAllUsesWith(repl);
            toErase.push_back(bin);
            ++numBitOpsSimplified;
            return;
          }

          // 4b. Demanded-bits on `(a | b) & m` or `(a ^ b) & m`: if one side of
          // `or`/`xor` has zero bits under `m` (`(ak.Zero |
          // mk.Zero).isAllOnes()`), drop it -> `b & m` (or directly `b` when
          // `(bk.Zero | mk.One).isAllOnes()`).
          if (bin.getKind() == cir::BinOpKind::And) {
            auto tryPeelBitCombine = [&](Value combVal, const KnownBits &maskK,
                                         bool isLhs) -> bool {
              auto comb = combVal.getDefiningOp<cir::BinOp>();
              if (!comb || (comb.getKind() != cir::BinOpKind::Or &&
                            comb.getKind() != cir::BinOpKind::Xor))
                return false;
              Value a = comb.getLhs(), b = comb.getRhs();
              if (a.getType() != intTy || b.getType() != intTy)
                return false;
              KnownBits ak = lookupKnownBits(a, known);
              KnownBits bk = lookupKnownBits(b, known);
              if (ak.getBitWidth() != intTy.getWidth() ||
                  bk.getBitWidth() != intTy.getWidth())
                return false;
              Value keep;
              KnownBits keepK(intTy.getWidth());
              if ((ak.Zero | maskK.Zero).isAllOnes()) {
                keep = b;
                keepK = bk;
              } else if ((bk.Zero | maskK.Zero).isAllOnes()) {
                keep = a;
                keepK = ak;
              } else {
                return false;
              }
              if ((keepK.Zero | maskK.One).isAllOnes()) {
                res.replaceAllUsesWith(keep);
                toErase.push_back(bin);
              } else {
                if (isLhs)
                  bin.getLhsMutable().set(keep);
                else
                  bin.getRhsMutable().set(keep);
              }
              deadCandidates.push_back(comb);
              ++numBitOpsSimplified;
              return true;
            };
            if (tryPeelBitCombine(lhs, rk, /*isLhs=*/true) ||
                tryPeelBitCombine(rhs, lk, /*isLhs=*/false))
              return;
          }
        }

        // 5. Demanded-bits simplification on `cir.shift` with constant amount
        //    `k < width`: fold `k == 0`, peel dead bits from `(a | b) >> k` /
        //    `(a | b) << k`, and cancel exact `(x << k) >> k -> x`.
        if (auto sh = dyn_cast<cir::ShiftOp>(op)) {
          auto amtTy = dyn_cast<cir::IntType>(sh.getAmount().getType());
          if (!amtTy || amtTy.getWidth() == 0 ||
              amtTy.getWidth() > kMaxIntWidth)
            return;
          KnownBits ak = lookupKnownBits(sh.getAmount(), known);
          if (!ak.isConstant())
            return;
          APInt kVal = ak.getConstant();
          unsigned w = intTy.getWidth();
          if (kVal.uge(w))
            return;
          unsigned k = static_cast<unsigned>(kVal.getZExtValue());
          if (k == 0) {
            res.replaceAllUsesWith(sh.getValue());
            toErase.push_back(sh);
            ++numBitOpsSimplified;
            return;
          }

          Value val = sh.getValue();
          if (val.getType() != intTy)
            return;
          if (!sh.getIsShiftleft()) {
            // Right shift demands bits `[k .. w-1]` (including sign bit `w-1`).
            APInt keepMask = APInt::getHighBitsSet(w, w - k);
            if (auto comb = val.getDefiningOp<cir::BinOp>();
                comb && (comb.getKind() == cir::BinOpKind::Or ||
                         comb.getKind() == cir::BinOpKind::Xor)) {
              Value a = comb.getLhs(), b = comb.getRhs();
              if (a.getType() == intTy && b.getType() == intTy) {
                KnownBits ak2 = lookupKnownBits(a, known);
                KnownBits bk2 = lookupKnownBits(b, known);
                if (ak2.getBitWidth() == w && bk2.getBitWidth() == w) {
                  if ((bk2.Zero & keepMask) == keepMask) {
                    sh.getValueMutable().set(a);
                    val = a;
                    deadCandidates.push_back(comb);
                    ++numBitOpsSimplified;
                  } else if ((ak2.Zero & keepMask) == keepMask) {
                    sh.getValueMutable().set(b);
                    val = b;
                    deadCandidates.push_back(comb);
                    ++numBitOpsSimplified;
                  }
                }
              }
            }
            // Cancel exact round-trip `(x << k) >> k -> x`.
            if (auto inner = val.getDefiningOp<cir::ShiftOp>();
                inner && inner.getIsShiftleft() &&
                inner.getValue().getType() == intTy) {
              auto innerAmtTy =
                  dyn_cast<cir::IntType>(inner.getAmount().getType());
              if (innerAmtTy && innerAmtTy.getWidth() > 0 &&
                  innerAmtTy.getWidth() <= kMaxIntWidth) {
                KnownBits ik = lookupKnownBits(inner.getAmount(), known);
                if (ik.isConstant() && ik.getConstant().ult(w) &&
                    ik.getConstant().getZExtValue() == k) {
                  KnownBits xk = lookupKnownBits(inner.getValue(), known);
                  if (xk.getBitWidth() == w) {
                    bool exact = intTy.isSigned()
                                     ? (xk.countMinSignBits() >= k + 1)
                                     : (xk.Zero.countLeadingOnes() >= k);
                    if (exact) {
                      res.replaceAllUsesWith(inner.getValue());
                      toErase.push_back(sh);
                      deadCandidates.push_back(inner);
                      ++numBitOpsSimplified;
                      return;
                    }
                  }
                }
              }
            }
          } else {
            // Left shift demands bits `[0 .. w-k-1]`.
            APInt keepMask = APInt::getLowBitsSet(w, w - k);
            if (auto comb = val.getDefiningOp<cir::BinOp>();
                comb && (comb.getKind() == cir::BinOpKind::Or ||
                         comb.getKind() == cir::BinOpKind::Xor)) {
              Value a = comb.getLhs(), b = comb.getRhs();
              if (a.getType() == intTy && b.getType() == intTy) {
                KnownBits ak2 = lookupKnownBits(a, known);
                KnownBits bk2 = lookupKnownBits(b, known);
                if (ak2.getBitWidth() == w && bk2.getBitWidth() == w) {
                  if ((bk2.Zero & keepMask) == keepMask) {
                    sh.getValueMutable().set(a);
                    deadCandidates.push_back(comb);
                    ++numBitOpsSimplified;
                  } else if ((ak2.Zero & keepMask) == keepMask) {
                    sh.getValueMutable().set(b);
                    deadCandidates.push_back(comb);
                    ++numBitOpsSimplified;
                  }
                }
              }
            }
            // Cancel or simplify `(x >> k) << k` (exact for BOTH logical and
            // arithmetic right shifts: `>> k` moves `[k .. w-1]` to
            // `[0 .. w-1-k]`, and `<< k` restores `[k .. w-1]` and zeroes
            // `[0 .. k-1]`). When `x` already has `>= k` trailing zeros, fold
            // directly to `x`; otherwise rewrite to `x & (~0 << k)`.
            if (auto inner = sh.getValue().getDefiningOp<cir::ShiftOp>();
                inner && !inner.getIsShiftleft() &&
                inner.getValue().getType() == intTy) {
              auto innerAmtTy =
                  dyn_cast<cir::IntType>(inner.getAmount().getType());
              if (innerAmtTy && innerAmtTy.getWidth() > 0 &&
                  innerAmtTy.getWidth() <= kMaxIntWidth) {
                KnownBits ik = lookupKnownBits(inner.getAmount(), known);
                if (ik.isConstant() && ik.getConstant().ult(w) &&
                    ik.getConstant().getZExtValue() == k) {
                  Value x = inner.getValue();
                  KnownBits xk = lookupKnownBits(x, known);
                  if (xk.getBitWidth() == w &&
                      xk.countMinTrailingZeros() >= k) {
                    res.replaceAllUsesWith(x);
                    toErase.push_back(sh);
                    deadCandidates.push_back(inner);
                    ++numBitOpsSimplified;
                    return;
                  }
                  APInt hiMask = APInt::getHighBitsSet(w, w - k);
                  auto maskCst = cir::ConstantOp::create(
                      builder, sh.getLoc(), cir::IntAttr::get(intTy, hiMask));
                  auto andOp = cir::BinOp::create(
                      builder, sh.getLoc(), intTy, cir::BinOpKind::And, x,
                      maskCst.getResult(), {}, {}, {}, {}, {}, {});
                  if (auto it = known.find(res); it != known.end()) {
                    KnownBits saved = it->second;
                    known.try_emplace(andOp.getResult(), std::move(saved));
                  }
                  res.replaceAllUsesWith(andOp.getResult());
                  toErase.push_back(sh);
                  deadCandidates.push_back(inner);
                  ++numBitOpsSimplified;
                  return;
                }
              }
            }
          }
        }
      });

      DenseSet<Operation *> erased;
      auto eraseIfDead = [&](Operation *op) {
        if (!erased.contains(op) && cir::hasNoNonDebugUses(op)) {
          erased.insert(op);
          cir::eraseWithDebugUses(op);
        }
      };
      for (Operation *op : llvm::reverse(toErase))
        eraseIfDead(op);
      for (Operation *op : llvm::reverse(createdOrs))
        eraseIfDead(op);
      for (Operation *op : llvm::reverse(deadCandidates))
        if (!erased.contains(op) && isSafeToFoldOp(op, known))
          eraseIfDead(op);
    });
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createKnownBitsSimplifyPass() {
  return std::make_unique<KnownBitsSimplifyPass>();
}
