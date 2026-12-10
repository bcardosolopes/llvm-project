//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/IR/Region.h"
#include "mlir/Support/LogicalResult.h"
#include "mlir/Transforms/GreedyPatternRewriteDriver.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/InstrTypes.h"

#include <optional>

using namespace mlir;
using namespace cir;

namespace mlir {
#define GEN_PASS_DEF_CIRSIMPLIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

//===----------------------------------------------------------------------===//
// Rewrite patterns
//===----------------------------------------------------------------------===//

namespace {

/// Simplify suitable ternary operations into select operations.
///
/// For now we only simplify those ternary operations whose true and false
/// branches directly yield a value or a constant. That is, both of the true and
/// the false branch must either contain a cir.yield operation as the only
/// operation in the branch, or contain a cir.const operation followed by a
/// cir.yield operation that yields the constant value.
///
/// For example, we will simplify the following ternary operation:
///
///   %0 = ...
///   %1 = cir.ternary (%condition, true {
///     %2 = cir.const ...
///     cir.yield %2
///   } false {
///     cir.yield %0
///
/// into the following sequence of operations:
///
///   %1 = cir.const ...
///   %0 = cir.select if %condition then %1 else %2
struct SimplifyTernary final : public OpRewritePattern<TernaryOp> {
  using OpRewritePattern<TernaryOp>::OpRewritePattern;

  LogicalResult matchAndRewrite(TernaryOp op,
                                PatternRewriter &rewriter) const override {
    if (op->getNumResults() != 1)
      return mlir::failure();

    if (!isSimpleTernaryBranch(op.getTrueRegion()) ||
        !isSimpleTernaryBranch(op.getFalseRegion()))
      return mlir::failure();

    cir::YieldOp trueBranchYieldOp =
        mlir::cast<cir::YieldOp>(op.getTrueRegion().front().getTerminator());
    cir::YieldOp falseBranchYieldOp =
        mlir::cast<cir::YieldOp>(op.getFalseRegion().front().getTerminator());
    mlir::Value trueValue = trueBranchYieldOp.getArgs()[0];
    mlir::Value falseValue = falseBranchYieldOp.getArgs()[0];

    // Read the fast-math flags before op is erased by replaceOpWithNewOp.
    cir::FastMathFlags fmf = op.getFastMathFlags();

    rewriter.inlineBlockBefore(&op.getTrueRegion().front(), op);
    rewriter.inlineBlockBefore(&op.getFalseRegion().front(), op);
    rewriter.eraseOp(trueBranchYieldOp);
    rewriter.eraseOp(falseBranchYieldOp);
    auto select = rewriter.replaceOpWithNewOp<cir::SelectOp>(
        op, op.getCond(), trueValue, falseValue);
    // Carry the ternary's fast-math flags onto the folded select so that, e.g.
    // under -ffast-math the lowered fcmp+select can still fold to
    // llvm.maxnum/minnum.
    select.setFastMathFlags(fmf);

    return mlir::success();
  }

private:
  bool isSimpleTernaryBranch(mlir::Region &region) const {
    if (!region.hasOneBlock())
      return false;

    mlir::Block &onlyBlock = region.front();
    mlir::Block::OpListType &ops = onlyBlock.getOperations();

    // The region/block could only contain at most 2 operations.
    if (ops.size() > 2)
      return false;

    if (ops.size() == 1) {
      // The region/block only contain a cir.yield operation.
      return true;
    }

    // Check whether the region/block contains a cir.const followed by a
    // cir.yield that yields the value.
    auto yieldOp = mlir::cast<cir::YieldOp>(onlyBlock.getTerminator());
    auto yieldValueDefOp =
        yieldOp.getArgs()[0].getDefiningOp<cir::ConstantOp>();
    return yieldValueDefOp && yieldValueDefOp->getBlock() == &onlyBlock;
  }
};

/// Simplify select operations with boolean constants into simpler forms.
///
/// This pattern simplifies select operations where both true and false values
/// are boolean constants. Two specific cases are handled:
///
/// 1. When selecting between true and false based on a condition,
///    the operation simplifies to just the condition itself:
///
///    %0 = cir.select if %condition then true else false
///    ->
///    (replaced with %condition directly)
///
/// 2. When selecting between false and true based on a condition,
///    the operation simplifies to the logical negation of the condition:
///
///    %0 = cir.select if %condition then false else true
///    ->
///    %0 = cir.unary not %condition
struct SimplifySelect : public OpRewritePattern<SelectOp> {
  using OpRewritePattern<SelectOp>::OpRewritePattern;

  LogicalResult matchAndRewrite(SelectOp op,
                                PatternRewriter &rewriter) const final {
    auto trueValueOp = op.getTrueValue().getDefiningOp<cir::ConstantOp>();
    auto falseValueOp = op.getFalseValue().getDefiningOp<cir::ConstantOp>();
    if (!trueValueOp || !falseValueOp)
      return mlir::failure();

    auto trueValue = trueValueOp.getValueAttr<cir::BoolAttr>();
    auto falseValue = falseValueOp.getValueAttr<cir::BoolAttr>();
    if (!trueValue || !falseValue)
      return mlir::failure();

    // cir.select if %0 then #true else #false -> %0
    if (trueValue.getValue() && !falseValue.getValue()) {
      rewriter.replaceAllUsesWith(op, op.getCondition());
      rewriter.eraseOp(op);
      return mlir::success();
    }

    // cir.select if %0 then #false else #true -> cir.unary not %0
    if (!trueValue.getValue() && falseValue.getValue()) {
      rewriter.replaceOpWithNewOp<cir::UnaryOp>(op, cir::UnaryOpKind::Not,
                                                op.getCondition());
      return mlir::success();
    }

    return mlir::failure();
  }
};

static std::optional<bool> getConstBoolVal(Value v) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  if (auto ba = dyn_cast<cir::BoolAttr>(cst.getValue()))
    return ba.getValue();
  return std::nullopt;
}

static std::optional<llvm::APInt> getConstIntVal(Value v, unsigned width) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  auto ia = dyn_cast<cir::IntAttr>(cst.getValue());
  if (!ia)
    return std::nullopt;
  auto it = dyn_cast<cir::IntType>(ia.getType());
  if (!it || it.getWidth() != width)
    return std::nullopt;
  return ia.getValue();
}

static Value getNegatedBoolVal(Value cond) {
  if (auto un = cond.getDefiningOp<cir::UnaryOp>();
      un && un.getKind() == cir::UnaryOpKind::Not &&
      isa<cir::BoolType>(un.getInput().getType()))
    return un.getInput();
  return {};
}

struct IntMinMaxInfo {
  bool isMin = false;
  bool isSigned = false;
  cir::IntType intTy;
  Value a;
  Value b;
};

static std::optional<IntMinMaxInfo> matchIntMinMaxSelect(Value v) {
  auto sel = v.getDefiningOp<cir::SelectOp>();
  if (!sel)
    return std::nullopt;
  auto intTy = dyn_cast<cir::IntType>(sel.getType());
  if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64)
    return std::nullopt;
  auto cmp = sel.getCondition().getDefiningOp<cir::CmpOp>();
  if (!cmp || cmp.getLhs().getType() != intTy ||
      cmp.getRhs().getType() != intTy)
    return std::nullopt;
  Value lhs = cmp.getLhs(), rhs = cmp.getRhs();
  Value tv = sel.getTrueValue(), fv = sel.getFalseValue();
  bool direct = (tv == lhs && fv == rhs);
  bool swapped = (tv == rhs && fv == lhs);
  if (!direct && !swapped)
    return std::nullopt;
  bool isMin = false;
  switch (cmp.getKind()) {
  case cir::CmpOpKind::lt:
  case cir::CmpOpKind::le:
    isMin = direct;
    break;
  case cir::CmpOpKind::gt:
  case cir::CmpOpKind::ge:
    isMin = swapped;
    break;
  default:
    return std::nullopt;
  }
  return IntMinMaxInfo{isMin, intTy.isSigned(), intTy, lhs, rhs};
}

/// Opt-in (`--cir-simplify=enable-select-algebra=true`, off by default)
/// `cir.select` algebra beyond `SimplifySelect`: constant condition, identical
/// arms, negated-condition swap, nested same-condition flattening, and exact
/// integer `min`/`max`/`clamp` identities (strictly integer-only so FP
/// `NaN`/`-0.0` semantics stay untouched).
struct SimplifySelectAlgebra : public OpRewritePattern<SelectOp> {
  const llvm::DenseSet<Operation *> *skippedFuncs;
  SimplifySelectAlgebra(MLIRContext *ctx,
                        const llvm::DenseSet<Operation *> *skippedFuncs)
      : OpRewritePattern<SelectOp>(ctx), skippedFuncs(skippedFuncs) {}

  LogicalResult matchAndRewrite(SelectOp sel,
                                PatternRewriter &rewriter) const final {
    if (auto fn = sel->getParentOfType<cir::FuncOp>()) {
      if (skippedFuncs && skippedFuncs->contains(fn.getOperation()))
        return failure();
    }

    Location loc = sel.getLoc();
    Value cond = sel.getCondition();
    Value tv = sel.getTrueValue();
    Value fv = sel.getFalseValue();

    // 1. Constant condition or identical arms.
    if (auto cb = getConstBoolVal(cond)) {
      rewriter.replaceOp(sel, *cb ? tv : fv);
      return success();
    }
    if (tv == fv) {
      rewriter.replaceOp(sel, tv);
      return success();
    }

    // 2. Negated condition swap: `select(!c, t, f) -> select(c, f, t)`.
    if (Value innerC = getNegatedBoolVal(cond)) {
      rewriter.replaceOpWithNewOp<cir::SelectOp>(sel, innerC, fv, tv);
      return success();
    }

    // 3. Nested same-condition or negated-condition select flattening.
    if (auto tSel = tv.getDefiningOp<cir::SelectOp>()) {
      if (tSel.getCondition() == cond) {
        rewriter.replaceOpWithNewOp<cir::SelectOp>(sel, cond,
                                                   tSel.getTrueValue(), fv);
        return success();
      }
      if (Value negC = getNegatedBoolVal(tSel.getCondition());
          negC && negC == cond) {
        rewriter.replaceOpWithNewOp<cir::SelectOp>(sel, cond,
                                                   tSel.getFalseValue(), fv);
        return success();
      }
    }
    if (auto fSel = fv.getDefiningOp<cir::SelectOp>()) {
      if (fSel.getCondition() == cond) {
        rewriter.replaceOpWithNewOp<cir::SelectOp>(sel, cond, tv,
                                                   fSel.getFalseValue());
        return success();
      }
      if (Value negC = getNegatedBoolVal(fSel.getCondition());
          negC && negC == cond) {
        rewriter.replaceOpWithNewOp<cir::SelectOp>(sel, cond, tv,
                                                   fSel.getTrueValue());
        return success();
      }
    }

    // 4. Exact integer `min`/`max`/`clamp` identities (never floating point).
    if (auto mm = matchIntMinMaxSelect(sel.getResult())) {
      unsigned w = mm->intTy.getWidth();
      llvm::APInt lo = mm->isSigned ? llvm::APInt::getSignedMinValue(w)
                                    : llvm::APInt::getZero(w);
      llvm::APInt hi = mm->isSigned ? llvm::APInt::getSignedMaxValue(w)
                                    : llvm::APInt::getAllOnes(w);
      llvm::APInt absorb = mm->isMin ? lo : hi;
      llvm::APInt ident = mm->isMin ? hi : lo;

      auto ca = getConstIntVal(mm->a, w);
      auto cb = getConstIntVal(mm->b, w);
      if (ca && cb) {
        llvm::APInt out = mm->isMin
                              ? (mm->isSigned ? llvm::APIntOps::smin(*ca, *cb)
                                              : llvm::APIntOps::umin(*ca, *cb))
                              : (mm->isSigned ? llvm::APIntOps::smax(*ca, *cb)
                                              : llvm::APIntOps::umax(*ca, *cb));
        auto cst = cir::ConstantOp::create(rewriter, loc,
                                           cir::IntAttr::get(mm->intTy, out));
        rewriter.replaceOp(sel, cst.getResult());
        return success();
      }
      if (ca && *ca == absorb) {
        rewriter.replaceOp(sel, mm->a);
        return success();
      }
      if (cb && *cb == absorb) {
        rewriter.replaceOp(sel, mm->b);
        return success();
      }
      if (ca && *ca == ident) {
        rewriter.replaceOp(sel, mm->b);
        return success();
      }
      if (cb && *cb == ident) {
        rewriter.replaceOp(sel, mm->a);
        return success();
      }

      auto tryNested = [&](Value innerV, Value otherV) -> bool {
        auto inner = matchIntMinMaxSelect(innerV);
        if (!inner || inner->intTy != mm->intTy ||
            inner->isSigned != mm->isSigned)
          return false;
        if (inner->a == otherV || inner->b == otherV) {
          rewriter.replaceOp(sel, inner->isMin == mm->isMin ? innerV : otherV);
          return true;
        }
        if (inner->isMin == mm->isMin) {
          auto cOuter = getConstIntVal(otherV, w);
          auto cA = getConstIntVal(inner->a, w);
          auto cB = getConstIntVal(inner->b, w);
          std::optional<llvm::APInt> cInner = cA ? cA : cB;
          if (cOuter && cInner) {
            bool innerDominates = mm->isMin
                                      ? (mm->isSigned ? cInner->sle(*cOuter)
                                                      : cInner->ule(*cOuter))
                                      : (mm->isSigned ? cInner->sge(*cOuter)
                                                      : cInner->uge(*cOuter));
            if (innerDominates) {
              rewriter.replaceOp(sel, innerV);
              return true;
            }
          }
        }
        return false;
      };
      if (tryNested(mm->a, mm->b) || tryNested(mm->b, mm->a))
        return success();
    }

    return failure();
  }
};

/// Simplify `cir.switch` operations by folding cascading cases
/// into a single `cir.case` with the `anyof` kind.
///
/// This pattern identifies cascading cases within a `cir.switch` operation.
/// Cascading cases are defined as consecutive `cir.case` operations of kind
/// `equal`, each containing a single `cir.yield` operation in their body.
///
/// The pattern merges these cascading cases into a single `cir.case` operation
/// with kind `anyof`, aggregating all the case values.
///
/// The merging process continues until a `cir.case` with a different body
/// (e.g., containing `cir.break` or compound stmt) is encountered, which
/// breaks the chain.
///
/// Example:
///
/// Before:
///   cir.case equal, [#cir.int<0> : !s32i] {
///     cir.yield
///   }
///   cir.case equal, [#cir.int<1> : !s32i] {
///     cir.yield
///   }
///   cir.case equal, [#cir.int<2> : !s32i] {
///     cir.break
///   }
///
/// After applying SimplifySwitch:
///   cir.case anyof, [#cir.int<0> : !s32i, #cir.int<1> : !s32i, #cir.int<2> :
///   !s32i] {
///     cir.break
///   }
struct SimplifySwitch : public OpRewritePattern<SwitchOp> {
  using OpRewritePattern<SwitchOp>::OpRewritePattern;
  LogicalResult matchAndRewrite(SwitchOp op,
                                PatternRewriter &rewriter) const override {

    LogicalResult changed = mlir::failure();
    SmallVector<CaseOp, 8> cases;
    SmallVector<CaseOp, 4> cascadingCases;
    SmallVector<mlir::Attribute, 4> cascadingCaseValues;

    op.collectCases(cases);
    if (cases.empty())
      return mlir::failure();

    auto flushMergedOps = [&]() {
      for (CaseOp &c : cascadingCases)
        rewriter.eraseOp(c);
      cascadingCases.clear();
      cascadingCaseValues.clear();
    };

    auto mergeCascadingInto = [&](CaseOp &target) {
      rewriter.modifyOpInPlace(target, [&]() {
        target.setValueAttr(rewriter.getArrayAttr(cascadingCaseValues));
        target.setKind(CaseOpKind::Anyof);
      });
      changed = mlir::success();
    };

    for (size_t i = 0; i < cases.size(); ++i) {
      CaseOp c = cases[i];
      cir::CaseOpKind kind = c.getKind();
      if (kind == cir::CaseOpKind::Equal &&
          isa<YieldOp>(c.getCaseRegion().front().front())) {
        // A case containing only a YieldOp is a candidate for cascading merge,
        // but only if it is immediately followed by the next case in the IR
        // with no intervening operations. If there are operations between this
        // case and the next case (e.g., fallthrough code placed outside the
        // case region), merging would incorrectly skip that code.
        bool canCascade = false;
        if (i + 1 < cases.size()) {
          mlir::Operation *nextOp = c->getNextNode();
          canCascade = (nextOp == cases[i + 1].getOperation());
        }

        if (canCascade) {
          cascadingCases.push_back(c);
          cascadingCaseValues.push_back(c.getValue()[0]);
        } else {
          // Not directly adjacent to the next case (or is the last case);
          // cannot cascade. But if this is the last yield-only case in a
          // chain, it should still be mergeable with prior cascading cases.
          if (!cascadingCases.empty()) {
            // Add this case as the end of the chain, then merge all.
            cascadingCases.push_back(c);
            cascadingCaseValues.push_back(c.getValue()[0]);
            if (cascadingCases.size() > 1) {
              CaseOp lastCascadingCase = cascadingCases.back();
              mergeCascadingInto(lastCascadingCase);
              cascadingCases.pop_back();
              flushMergedOps();
            } else {
              cascadingCases.clear();
              cascadingCaseValues.clear();
            }
          }
          // else: isolated yield-only case with no prior chain, skip it
        }
      } else if (kind == cir::CaseOpKind::Equal && !cascadingCases.empty()) {
        // merge previously collected cascading cases
        cascadingCaseValues.push_back(c.getValue()[0]);
        mergeCascadingInto(c);
        flushMergedOps();
      } else if (kind != cir::CaseOpKind::Equal && cascadingCases.size() > 1) {
        // If a Default, Anyof or Range case is found and there are previous
        // cascading cases, merge all of them into the last cascading case.
        // We don't currently fold case range statements with other case
        // statements.
        CaseOp lastCascadingCase = cascadingCases.back();
        mergeCascadingInto(lastCascadingCase);
        cascadingCases.pop_back();
        flushMergedOps();
      } else {
        cascadingCases.clear();
        cascadingCaseValues.clear();
      }
    }

    // Edge case: all cases are simple cascading cases
    if (cascadingCases.size() == cases.size()) {
      CaseOp lastCascadingCase = cascadingCases.back();
      mergeCascadingInto(lastCascadingCase);
      cascadingCases.pop_back();
      flushMergedOps();
    }

    return changed;
  }
};

struct SimplifyVecSplat : public OpRewritePattern<VecSplatOp> {
  using OpRewritePattern<VecSplatOp>::OpRewritePattern;
  LogicalResult matchAndRewrite(VecSplatOp op,
                                PatternRewriter &rewriter) const override {
    mlir::Value splatValue = op.getValue();
    auto constant = splatValue.getDefiningOp<cir::ConstantOp>();
    if (!constant)
      return mlir::failure();

    auto value = constant.getValue();
    if (!mlir::isa_and_nonnull<cir::IntAttr>(value) &&
        !mlir::isa_and_nonnull<cir::FPAttr>(value))
      return mlir::failure();

    cir::VectorType resultType = op.getResult().getType();
    SmallVector<mlir::Attribute, 16> elements(resultType.getSize(), value);
    auto constVecAttr = cir::ConstVectorAttr::get(
        resultType, mlir::ArrayAttr::get(getContext(), elements));

    rewriter.replaceOpWithNewOp<cir::ConstantOp>(op, constVecAttr);
    return mlir::success();
  }
};

//===----------------------------------------------------------------------===//
// Opt-in comparison-chain simplification (`enable-cmp-chain-simplify=true`)
//===----------------------------------------------------------------------===//

std::optional<cir::CmpOpKind> invertIntCmpKind(cir::CmpOpKind k) {
  switch (k) {
  case cir::CmpOpKind::eq:
    return cir::CmpOpKind::ne;
  case cir::CmpOpKind::ne:
    return cir::CmpOpKind::eq;
  case cir::CmpOpKind::lt:
    return cir::CmpOpKind::ge;
  case cir::CmpOpKind::le:
    return cir::CmpOpKind::gt;
  case cir::CmpOpKind::gt:
    return cir::CmpOpKind::le;
  case cir::CmpOpKind::ge:
    return cir::CmpOpKind::lt;
  default:
    return std::nullopt;
  }
}

std::optional<cir::CmpOpKind> swapIntCmpKind(cir::CmpOpKind k) {
  switch (k) {
  case cir::CmpOpKind::eq:
    return cir::CmpOpKind::eq;
  case cir::CmpOpKind::ne:
    return cir::CmpOpKind::ne;
  case cir::CmpOpKind::lt:
    return cir::CmpOpKind::gt;
  case cir::CmpOpKind::le:
    return cir::CmpOpKind::ge;
  case cir::CmpOpKind::gt:
    return cir::CmpOpKind::lt;
  case cir::CmpOpKind::ge:
    return cir::CmpOpKind::le;
  default:
    return std::nullopt;
  }
}

std::optional<llvm::CmpInst::Predicate> toLLVMPred(cir::CmpOpKind k,
                                                   bool isSigned) {
  switch (k) {
  case cir::CmpOpKind::eq:
    return llvm::CmpInst::ICMP_EQ;
  case cir::CmpOpKind::ne:
    return llvm::CmpInst::ICMP_NE;
  case cir::CmpOpKind::lt:
    return isSigned ? llvm::CmpInst::ICMP_SLT : llvm::CmpInst::ICMP_ULT;
  case cir::CmpOpKind::le:
    return isSigned ? llvm::CmpInst::ICMP_SLE : llvm::CmpInst::ICMP_ULE;
  case cir::CmpOpKind::gt:
    return isSigned ? llvm::CmpInst::ICMP_SGT : llvm::CmpInst::ICMP_UGT;
  case cir::CmpOpKind::ge:
    return isSigned ? llvm::CmpInst::ICMP_SGE : llvm::CmpInst::ICMP_UGE;
  default:
    return std::nullopt;
  }
}

struct ConstIntCmp {
  cir::CmpOp op;
  Value x;
  cir::IntType intTy;
  llvm::ConstantRange range;
};

std::optional<ConstIntCmp> matchConstIntCmp(Value v) {
  auto cmp = v.getDefiningOp<cir::CmpOp>();
  if (!cmp)
    return std::nullopt;
  auto intTy = dyn_cast<cir::IntType>(cmp.getLhs().getType());
  if (!intTy || intTy.getWidth() < 2 || intTy.getWidth() > 64)
    return std::nullopt;
  if (cmp.getRhs().getType() != intTy)
    return std::nullopt;

  unsigned w = intTy.getWidth();
  Value lhs = cmp.getLhs(), rhs = cmp.getRhs();
  cir::CmpOpKind k = cmp.getKind();
  if (auto cr = getConstIntVal(rhs, w)) {
    if (auto pred = toLLVMPred(k, intTy.isSigned()))
      return ConstIntCmp{cmp, lhs, intTy,
                         llvm::ConstantRange::makeExactICmpRegion(*pred, *cr)};
  } else if (auto cl = getConstIntVal(lhs, w)) {
    if (auto sk = swapIntCmpKind(k))
      if (auto pred = toLLVMPred(*sk, intTy.isSigned()))
        return ConstIntCmp{
            cmp, rhs, intTy,
            llvm::ConstantRange::makeExactICmpRegion(*pred, *cl)};
  }
  return std::nullopt;
}

Value emitCmpRangeTest(OpBuilder &b, Location loc, Value x, cir::IntType intTy,
                       const llvm::ConstantRange &R, bool invertSense) {
  if (R.isEmptySet())
    return cir::ConstantOp::create(
               b, loc, cir::BoolAttr::get(b.getContext(), invertSense))
        .getResult();
  if (R.isFullSet())
    return cir::ConstantOp::create(
               b, loc, cir::BoolAttr::get(b.getContext(), !invertSense))
        .getResult();
  if (const llvm::APInt *single = R.getSingleElement()) {
    auto c = cir::ConstantOp::create(b, loc, cir::IntAttr::get(intTy, *single));
    return cir::CmpOp::create(b, loc, cir::BoolType::get(b.getContext()),
                              invertSense ? cir::CmpOpKind::ne
                                          : cir::CmpOpKind::eq,
                              x, c.getResult())
        .getResult();
  }
  if (const llvm::APInt *invSingle = R.inverse().getSingleElement()) {
    auto c =
        cir::ConstantOp::create(b, loc, cir::IntAttr::get(intTy, *invSingle));
    return cir::CmpOp::create(b, loc, cir::BoolType::get(b.getContext()),
                              invertSense ? cir::CmpOpKind::eq
                                          : cir::CmpOpKind::ne,
                              x, c.getResult())
        .getResult();
  }

  unsigned w = intTy.getWidth();
  llvm::APInt lo = R.getLower();
  llvm::APInt span = R.getUpper() - lo;
  if (span.isZero())
    return {};

  cir::IntType uTy =
      intTy.isUnsigned() ? intTy : cir::IntType::get(b.getContext(), w, false);
  Value ux = x;
  if (intTy.isSigned())
    ux = cir::CastOp::create(b, loc, uTy, cir::CastKind::integral, x)
             .getResult();

  Value shifted = ux;
  if (!lo.isZero()) {
    auto loC = cir::ConstantOp::create(b, loc, cir::IntAttr::get(uTy, lo));
    shifted = cir::BinOp::create(b, loc, uTy, cir::BinOpKind::Sub, ux,
                                 loC.getResult(), {}, {}, {}, {}, {}, {})
                  .getResult();
  }
  auto spanC = cir::ConstantOp::create(b, loc, cir::IntAttr::get(uTy, span));
  return cir::CmpOp::create(b, loc, cir::BoolType::get(b.getContext()),
                            invertSense ? cir::CmpOpKind::ge
                                        : cir::CmpOpKind::lt,
                            shifted, spanC.getResult())
      .getResult();
}

bool cmpChainRegionIsPure(Region &r) {
  for (Block &b : r)
    for (Operation &op : b)
      if (!cir::isDebugOp(&op) && !op.hasTrait<OpTrait::IsTerminator>() &&
          !cir::isMemoryEffectFreeIgnoringDebug(&op))
        return false;
  return true;
}

void runCmpChainSimplify(Operation *rootOp,
                         const llvm::DenseSet<Operation *> &skippedFuncs) {
  OpBuilder builder(rootOp->getContext());
  rootOp->walk([&](cir::FuncOp fn) {
    if (fn.isDeclaration() ||
        fn.getBody().empty() || // debug-ops: empty function body check
        skippedFuncs.contains(fn.getOperation()))
      return;

    constexpr unsigned kMaxRounds = 4;
    for (unsigned round = 0; round < kMaxRounds; ++round) {
      bool changed = false;
      SmallVector<Operation *> toErase;
      llvm::DenseSet<Operation *> toEraseSet;
      SmallVector<Operation *> deadCandidates;
      llvm::DenseSet<Operation *> deadCandSet;

      auto queueErase = [&](Operation *op) {
        if (toEraseSet.insert(op).second)
          toErase.push_back(op);
      };
      auto queueDeadCand = [&](Operation *op) {
        if (op && !toEraseSet.contains(op) && deadCandSet.insert(op).second)
          deadCandidates.push_back(op);
      };
      auto flushErases = [&]() {
        // Erase in forward (post-order, innermost-first) order so nested ops
        // are always removed before any enclosing region op, avoiding UAF.
        llvm::DenseSet<Operation *> erased;
        for (Operation *op : toErase) {
          if (erased.contains(op))
            continue;
          if (cir::hasNoNonDebugUses(op)) {
            op->walk([&](Operation *nested) { erased.insert(nested); });
            cir::eraseWithDebugUses(op);
          }
        }
        // Clean up dead source comparisons and their now-unused constants.
        SmallVector<Operation *> constCands;
        for (Operation *op : deadCandidates) {
          if (erased.contains(op))
            continue;
          if (auto cmp = dyn_cast<cir::CmpOp>(op);
              cmp && cir::hasNoNonDebugUses(cmp.getOperation())) {
            for (Value operand : cmp->getOperands())
              if (auto cst = operand.getDefiningOp<cir::ConstantOp>())
                constCands.push_back(cst);
            erased.insert(op);
            cir::eraseWithDebugUses(cmp);
          }
        }
        for (Operation *op : constCands) {
          if (!erased.contains(op) && cir::hasNoNonDebugUses(op)) {
            erased.insert(op);
            cir::eraseWithDebugUses(op);
          }
        }
        toErase.clear();
        toEraseSet.clear();
        deadCandidates.clear();
        deadCandSet.clear();
      };

      // Pass 1: Single integer comparison simplifications & `!(a op b)`.
      fn.getBody().walk([&](Operation *op) {
        builder.setInsertionPoint(op);

        if (auto un = dyn_cast<cir::UnaryOp>(op);
            un && un.getKind() == cir::UnaryOpKind::Not &&
            isa<cir::BoolType>(un.getType())) {
          if (auto cmp = un.getInput().getDefiningOp<cir::CmpOp>()) {
            if (isa<cir::IntType>(cmp.getLhs().getType()) &&
                cmp.getLhs().getType() == cmp.getRhs().getType()) {
              if (auto invK = invertIntCmpKind(cmp.getKind())) {
                auto invCmp =
                    cir::CmpOp::create(builder, un.getLoc(), un.getType(),
                                       *invK, cmp.getLhs(), cmp.getRhs());
                un.getResult().replaceAllUsesWith(invCmp.getResult());
                queueErase(un);
                queueDeadCand(cmp);
                changed = true;
              }
            }
          }
          return;
        }

        if (auto cmp = dyn_cast<cir::CmpOp>(op)) {
          auto intTy = dyn_cast<cir::IntType>(cmp.getLhs().getType());
          if (!intTy || intTy.getWidth() == 0 || intTy.getWidth() > 64 ||
              cmp.getRhs().getType() != intTy)
            return;
          if (cmp.getLhs() == cmp.getRhs()) {
            bool val = false;
            switch (cmp.getKind()) {
            case cir::CmpOpKind::eq:
            case cir::CmpOpKind::le:
            case cir::CmpOpKind::ge:
              val = true;
              break;
            case cir::CmpOpKind::ne:
            case cir::CmpOpKind::lt:
            case cir::CmpOpKind::gt:
              val = false;
              break;
            default:
              return;
            }
            auto cst = cir::ConstantOp::create(
                builder, cmp.getLoc(),
                cir::BoolAttr::get(cmp.getContext(), val));
            cmp.getResult().replaceAllUsesWith(cst.getResult());
            queueErase(cmp);
            changed = true;
            return;
          }
          if (auto cm = matchConstIntCmp(cmp.getResult())) {
            if (cm->range.isEmptySet() || cm->range.isFullSet()) {
              auto cst = cir::ConstantOp::create(
                  builder, cmp.getLoc(),
                  cir::BoolAttr::get(cmp.getContext(), cm->range.isFullSet()));
              cmp.getResult().replaceAllUsesWith(cst.getResult());
              queueErase(cmp);
              changed = true;
            }
          }
        }
      });

      flushErases();

      // Pass 2: Pairwise `&&`/`||` comparison chain merging (`cir.binop`
      // and/or, `cir.select`, and pure `cir.ternary`).
      auto tryCombine = [&](Operation *root, Value v1, Value v2, bool isAnd,
                            Region *innerReg1, Region *innerReg2) -> bool {
        auto c1 = matchConstIntCmp(v1);
        auto c2 = matchConstIntCmp(v2);
        if (!c1 || !c2 || c1->x != c2->x || c1->intTy != c2->intTy)
          return false;
        if ((innerReg1 && innerReg1->isAncestor(c1->x.getParentRegion())) ||
            (innerReg2 && innerReg2->isAncestor(c1->x.getParentRegion())))
          return false;

        builder.setInsertionPoint(root);
        Location loc = root->getLoc();
        Value repl;
        auto definedInsideTernary = [&](Operation *defOp) -> bool {
          return (innerReg1 &&
                  innerReg1->isAncestor(defOp->getParentRegion())) ||
                 (innerReg2 && innerReg2->isAncestor(defOp->getParentRegion()));
        };
        if (isAnd) {
          std::optional<llvm::ConstantRange> inter =
              c1->range.exactIntersectWith(c2->range);
          if (!inter)
            return false;
          if (*inter == c1->range && !definedInsideTernary(c1->op)) {
            repl = v1;
          } else if (*inter == c2->range && !definedInsideTernary(c2->op)) {
            repl = v2;
          } else {
            repl = emitCmpRangeTest(builder, loc, c1->x, c1->intTy, *inter,
                                    /*invertSense=*/false);
          }
        } else {
          std::optional<llvm::ConstantRange> uni =
              c1->range.exactUnionWith(c2->range);
          if (!uni)
            return false;
          if (*uni == c1->range && !definedInsideTernary(c1->op)) {
            repl = v1;
          } else if (*uni == c2->range && !definedInsideTernary(c2->op)) {
            repl = v2;
          } else {
            repl = emitCmpRangeTest(builder, loc, c1->x, c1->intTy,
                                    uni->inverse(), /*invertSense=*/true);
          }
        }
        if (!repl)
          return false;
        root->getResult(0).replaceAllUsesWith(repl);
        queueErase(root);
        if (!definedInsideTernary(c1->op))
          queueDeadCand(c1->op);
        if (!definedInsideTernary(c2->op))
          queueDeadCand(c2->op);
        changed = true;
        return true;
      };

      auto regionHasQueuedOp = [&](Region &r) -> bool {
        bool found = false;
        r.walk([&](Operation *nested) {
          if (toEraseSet.contains(nested))
            found = true;
        });
        return found;
      };

      fn.getBody().walk([&](Operation *op) {
        if (auto bin = dyn_cast<cir::BinOp>(op);
            bin && isa<cir::BoolType>(bin.getType()) &&
            (bin.getKind() == cir::BinOpKind::And ||
             bin.getKind() == cir::BinOpKind::Or)) {
          tryCombine(bin, bin.getLhs(), bin.getRhs(),
                     bin.getKind() == cir::BinOpKind::And, nullptr, nullptr);
          return;
        }
        if (auto sel = dyn_cast<cir::SelectOp>(op);
            sel && isa<cir::BoolType>(sel.getType())) {
          if (auto fb = getConstBoolVal(sel.getFalseValue()); fb && !*fb)
            tryCombine(sel, sel.getCondition(), sel.getTrueValue(),
                       /*isAnd=*/true, nullptr, nullptr);
          else if (auto tb = getConstBoolVal(sel.getTrueValue()); tb && *tb)
            tryCombine(sel, sel.getCondition(), sel.getFalseValue(),
                       /*isAnd=*/false, nullptr, nullptr);
          return;
        }
        if (auto tern = dyn_cast<cir::TernaryOp>(op);
            tern && tern->getNumResults() == 1 &&
            isa<cir::BoolType>(tern.getType(0))) {
          Region &tr = tern.getTrueRegion(), &fr = tern.getFalseRegion();
          if (!tr.hasOneBlock() || !fr.hasOneBlock() || regionHasQueuedOp(tr) ||
              regionHasQueuedOp(fr) || !cmpChainRegionIsPure(tr) ||
              !cmpChainRegionIsPure(fr))
            return;
          auto ty = dyn_cast<cir::YieldOp>(
              tr.front().getTerminator()); // debug-ops: region terminator only
          auto fy = dyn_cast<cir::YieldOp>(
              fr.front().getTerminator()); // debug-ops: region terminator only
          if (!ty || !fy || ty.getNumOperands() != 1 ||
              fy.getNumOperands() != 1)
            return;
          if (auto fb = getConstBoolVal(fy.getOperand(0)); fb && !*fb)
            tryCombine(tern, tern.getCond(), ty.getOperand(0), /*isAnd=*/true,
                       &tr, &fr);
          else if (auto tb = getConstBoolVal(ty.getOperand(0)); tb && *tb)
            tryCombine(tern, tern.getCond(), fy.getOperand(0),
                       /*isAnd=*/false, &tr, &fr);
        }
      });

      flushErases();

      if (!changed)
        break;
    }
  });
}

//===----------------------------------------------------------------------===//
// CIRSimplifyPass
//===----------------------------------------------------------------------===//

struct CIRSimplifyPass : public impl::CIRSimplifyBase<CIRSimplifyPass> {
  using CIRSimplifyBase::CIRSimplifyBase;

  void runOnOperation() override;
};

void populateMergeCleanupPatterns(
    RewritePatternSet &patterns, bool enableSelectAlgebra,
    const llvm::DenseSet<Operation *> *skippedOptInFuncs) {
  // clang-format off
  patterns.add<
    SimplifyTernary,
    SimplifySelect,
    SimplifySwitch,
    SimplifyVecSplat
  >(patterns.getContext());
  // clang-format on
  if (enableSelectAlgebra)
    patterns.add<SimplifySelectAlgebra>(patterns.getContext(),
                                        skippedOptInFuncs);
}

void CIRSimplifyPass::runOnOperation() {
  // Pre-compute skipped functions once per pass invocation (rather than
  // calling `findUnmodeledControlFlow` per op) when any opt-in simplification
  // option is enabled.
  llvm::DenseSet<Operation *> skippedOptInFuncs;
  if (enableSelectAlgebra || enableCmpChainSimplify) {
    getOperation()->walk([&](cir::FuncOp fn) {
      if (fn.getOptNone() || cir::findUnmodeledControlFlow(fn))
        skippedOptInFuncs.insert(fn.getOperation());
    });
  }

  // Collect rewrite patterns.
  RewritePatternSet patterns(&getContext());
  populateMergeCleanupPatterns(patterns, enableSelectAlgebra,
                               &skippedOptInFuncs);

  // Collect operations to apply patterns.
  llvm::SmallVector<Operation *, 16> ops;
  getOperation()->walk([&](Operation *op) {
    if (isa<TernaryOp, SelectOp, SwitchOp, VecSplatOp>(op))
      ops.push_back(op);
  });

  // Apply patterns.
  if (applyOpPatternsGreedily(ops, std::move(patterns)).failed())
    signalPassFailure();

  if (enableCmpChainSimplify)
    runCmpChainSimplify(getOperation(), skippedOptInFuncs);
}

} // namespace

std::unique_ptr<Pass> mlir::createCIRSimplifyPass() {
  return std::make_unique<CIRSimplifyPass>();
}
