//===- Peephole.cpp - Local simplifications on structured ClangIR ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Local simplifications for the link-time compile, after SCCP and before
// GVN, of the kinds LLVM's InstCombine does after the conversion:
//
//   - an address computation, cast or constant whose operands are defined
//     outside the structured regions around it moves out of them, so that
//     GVN finds the equal one before it: a member of a function argument is
//     computed once instead of once per branch;
//   - casts: one that its operand's dialect folder folds; an integral cast
//     of an integral cast when the two make one cast or none; a bitcast of a
//     bitcast;
//   - a pointer stride by zero;
//   - compares: of a value with itself (integers, booleans and pointers);
//     of bool_to_int(b) with 0 or 1; a constant on the left of a commutative
//     compare or binop moves to the right, so GVN sees one form;
//   - selects that their folder folds, and select(c, true, false);
//   - a result of cir.if, cir.ternary or cir.scope that every yield gives
//     the same value from outside the op;
//   - a cir.ternary of a scalar whose two regions only compute constants,
//     casts, compares and addresses becomes a cir.select;
//   - ops without memory effects that nothing uses go.
//
// Nothing here moves or removes an op with memory effects or one that may
// trap: only constants, casts, member and stride addresses and global
// addresses move, and a ternary's regions are speculated only when they
// hold nothing else. Debug ops count for none of these decisions; a
// speculated region's debug values go. A function with control flow the
// region structure does not describe (goto, labels and the rest, as for
// cir-structured-sccp) is left alone.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/Peephole.h"
#include "PassDetail.h"
#include "mlir/IR/Matchers.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/Interfaces/CallInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/SetVector.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRPEEPHOLE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

struct Counts {
  unsigned hoisted = 0, casts = 0, strides = 0, compares = 0, selects = 0,
           swapped = 0, results = 0, ternaries = 0, nots = 0, narrowed = 0;
};

/// The rewrites that are off by default.
struct Enabled {
  bool foldNots = false;
  bool narrowCompares = false;
};

bool isDebugOp(Operation *op) {
  return isa<cir::DebugValueOp, cir::DebugDeclareOp>(op);
}

bool isFlatSwitch(cir::SwitchOp switchOp) {
  Region &body = switchOp.getBody();
  if (!body.hasOneBlock())
    return false;
  Block &block = body.front();
  for (Operation &op : block.without_terminator())
    if (!isa<cir::CaseOp>(op) && !isDebugOp(&op))
      return false;
  return isa<cir::YieldOp>(block.getTerminator());
}

/// The first op of `func` with control flow that the region structure does
/// not describe; null if there is none.
Operation *findUnmodeledControlFlow(cir::FuncOp func) {
  if (func.getCoroutine())
    return func;
  Operation *found = nullptr;
  func.walk([&](Operation *op) {
    bool unmodeled = false;
    if (isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp, cir::InlineAsmGotoOp,
            cir::BlockAddressOp, cir::AwaitOp, cir::EhSetjmpOp>(op)) {
      unmodeled = true;
    } else if (auto caseOp = dyn_cast<cir::CaseOp>(op)) {
      auto switchOp = dyn_cast_if_present<cir::SwitchOp>(caseOp->getParentOp());
      unmodeled = !switchOp || !isFlatSwitch(switchOp);
    } else if (auto switchOp = dyn_cast<cir::SwitchOp>(op)) {
      unmodeled = !isFlatSwitch(switchOp);
    }
    if (!unmodeled)
      return WalkResult::advance();
    found = op;
    return WalkResult::interrupt();
  });
  return found;
}

/// Whether `op` computes a value from its operands only, cannot trap, and
/// so may run where it did not: constants, casts, member and stride
/// addresses, and the address of a global that is not thread-local.
bool isSpeculatableValue(Operation *op) {
  if (op->getNumRegions() || op->getNumResults() != 1 || !isPure(op))
    return false;
  if (auto global = dyn_cast<cir::GetGlobalOp>(op))
    return !global.getTls();
  return isa<cir::ConstantOp, cir::CastOp, cir::GetMemberOp, cir::PtrStrideOp,
             cir::VTableAddrPointOp>(op);
}

//===----------------------------------------------------------------------===//
// Moving values out of regions
//===----------------------------------------------------------------------===//

/// Whether control enters every region of `op` only from `op` and leaves
/// it only to `op` or past it, so an op inside may move in front of `op`.
/// Handlers and cleanups are not: the flattening copies them, and a value
/// they use from outside must stay where it was.
bool isTransparentRegion(Region *region) {
  Operation *parent = region->getParentOp();
  if (isa<cir::ScopeOp>(parent))
    return region == &cast<cir::ScopeOp>(parent).getScopeRegion();
  if (isa<cir::IfOp, cir::TernaryOp, cir::CaseOp, cir::SwitchOp>(parent))
    return true;
  if (isa<cir::LoopOpInterface>(parent))
    return true;
  if (auto tryOp = dyn_cast<cir::TryOp>(parent))
    return region == &tryOp.getTryRegion();
  if (auto cleanup = dyn_cast<cir::CleanupScopeOp>(parent))
    return region == &cleanup.getBody();
  return false;
}

/// Moves `op` in front of the outermost op around it that it may leave;
/// returns whether it moved.
bool hoist(Operation *op) {
  Operation *target = nullptr;
  for (Operation *parent = op->getParentOp();
       parent && !isa<cir::FuncOp>(parent); parent = parent->getParentOp()) {
    // The region of `parent` that holds `op`'s current position.
    Region *region = nullptr;
    for (Region &r : parent->getRegions())
      if (r.isAncestor(op->getParentRegion()))
        region = &r;
    if (!region || !isTransparentRegion(region))
      break;
    bool outside = llvm::all_of(op->getOperands(), [&](Value operand) {
      return !parent->isAncestor(operand.getParentRegion()->getParentOp());
    });
    if (!outside)
      break;
    target = parent;
  }
  if (!target)
    return false;
  op->moveBefore(target);
  return true;
}

//===----------------------------------------------------------------------===//
// Local rewrites
//===----------------------------------------------------------------------===//

/// The constant boolean `value` holds, if a cir.const defines it.
std::optional<bool> getConstantBool(Value value) {
  auto constant = value.getDefiningOp<cir::ConstantOp>();
  auto attr = constant ? dyn_cast<cir::BoolAttr>(constant.getValue()) : nullptr;
  if (!attr)
    return std::nullopt;
  return attr.getValue();
}

/// The constant integer `value` holds, if a cir.const defines it.
std::optional<llvm::APInt> getConstantInt(Value value) {
  auto constant = value.getDefiningOp<cir::ConstantOp>();
  auto attr = constant ? dyn_cast<cir::IntAttr>(constant.getValue()) : nullptr;
  if (!attr)
    return std::nullopt;
  return attr.getValue();
}

/// Folds `op` with its dialect folder, as canonicalization would; returns
/// whether it did. Constants a folder makes are materialized in place.
bool foldWithFolder(IRRewriter &rewriter, Operation *op) {
  SmallVector<Attribute> constants;
  for (Value operand : op->getOperands()) {
    Attribute attr;
    matchPattern(operand, m_Constant(&attr));
    constants.push_back(attr);
  }
  SmallVector<OpFoldResult> results;
  SmallVector<Value> originalOperands(op->getOperands());
  DictionaryAttr originalAttrs = op->getAttrDictionary();
  if (failed(op->fold(constants, results)))
    return false;
  if (results.empty()) {
    // Folded in place: keep it; the op is still what it means.
    return op->getOperands() != ValueRange(originalOperands) ||
           op->getAttrDictionary() != originalAttrs;
  }
  SmallVector<Value> values;
  rewriter.setInsertionPoint(op);
  for (auto [result, folded] : llvm::zip(op->getResults(), results)) {
    if (auto value = dyn_cast<Value>(folded)) {
      values.push_back(value);
      continue;
    }
    auto attr = dyn_cast<TypedAttr>(cast<Attribute>(folded));
    if (!attr || attr.getType() != result.getType())
      return false;
    values.push_back(
        cir::ConstantOp::create(rewriter, op->getLoc(), attr).getResult());
  }
  rewriter.replaceOp(op, values);
  return true;
}

/// An integral cast of an integral cast that is one cast or none: an
/// extension or same-width change and then back to the first type; an
/// extension or same-width change and then a truncation to the first width
/// or less; two truncations.
bool foldIntegralChain(IRRewriter &rewriter, cir::CastOp outer) {
  if (outer.getKind() != cir::CastKind::integral)
    return false;
  auto inner = outer.getSrc().getDefiningOp<cir::CastOp>();
  if (!inner || inner.getKind() != cir::CastKind::integral)
    return false;
  auto a = dyn_cast<cir::IntType>(inner.getSrc().getType());
  auto b = dyn_cast<cir::IntType>(inner.getType());
  auto c = dyn_cast<cir::IntType>(outer.getType());
  if (!a || !b || !c)
    return false;
  bool keepsAll = b.getWidth() >= a.getWidth();
  if (keepsAll && c == a) {
    rewriter.replaceOp(outer, inner.getSrc());
    return true;
  }
  if ((keepsAll && c.getWidth() <= a.getWidth()) ||
      (!keepsAll && c.getWidth() <= b.getWidth())) {
    rewriter.setInsertionPoint(outer);
    rewriter.replaceOpWithNewOp<cir::CastOp>(outer, c, cir::CastKind::integral,
                                             inner.getSrc());
    return true;
  }
  return false;
}

/// A bitcast of a bitcast: one bitcast, or none when it comes back to the
/// first type.
bool foldBitcastChain(IRRewriter &rewriter, cir::CastOp outer) {
  if (outer.getKind() != cir::CastKind::bitcast)
    return false;
  auto inner = outer.getSrc().getDefiningOp<cir::CastOp>();
  if (!inner || inner.getKind() != cir::CastKind::bitcast)
    return false;
  if (inner.getSrc().getType() == outer.getType()) {
    rewriter.replaceOp(outer, inner.getSrc());
    return true;
  }
  rewriter.setInsertionPoint(outer);
  rewriter.replaceOpWithNewOp<cir::CastOp>(
      outer, outer.getType(), cir::CastKind::bitcast, inner.getSrc());
  return true;
}

bool isCommutative(cir::BinOp op) {
  switch (op.getKind()) {
  case cir::BinOpKind::Add:
  case cir::BinOpKind::Mul:
  case cir::BinOpKind::And:
  case cir::BinOpKind::Or:
  case cir::BinOpKind::Xor:
    return true;
  default:
    return false;
  }
}

/// The compare that gives the same result with its operands swapped.
std::optional<cir::CmpOpKind> swapped(cir::CmpOpKind kind) {
  switch (kind) {
  case cir::CmpOpKind::eq:
  case cir::CmpOpKind::ne:
    return kind;
  case cir::CmpOpKind::lt:
    return cir::CmpOpKind::gt;
  case cir::CmpOpKind::gt:
    return cir::CmpOpKind::lt;
  case cir::CmpOpKind::le:
    return cir::CmpOpKind::ge;
  case cir::CmpOpKind::ge:
    return cir::CmpOpKind::le;
  default:
    return std::nullopt;
  }
}

/// The compare that gives the opposite result. Only for integers, booleans
/// and pointers: a floating-point compare is false for NaN either way.
std::optional<cir::CmpOpKind> inverse(cir::CmpOpKind kind) {
  switch (kind) {
  case cir::CmpOpKind::eq:
    return cir::CmpOpKind::ne;
  case cir::CmpOpKind::ne:
    return cir::CmpOpKind::eq;
  case cir::CmpOpKind::lt:
    return cir::CmpOpKind::ge;
  case cir::CmpOpKind::ge:
    return cir::CmpOpKind::lt;
  case cir::CmpOpKind::gt:
    return cir::CmpOpKind::le;
  case cir::CmpOpKind::le:
    return cir::CmpOpKind::gt;
  default:
    return std::nullopt;
  }
}

/// `b` if `value` is `cir.unary(not, b)` of a boolean.
Value getNotOperand(Value value) {
  auto unary = value.getDefiningOp<cir::UnaryOp>();
  if (!unary || unary.getKind() != cir::UnaryOpKind::Not ||
      !isa<cir::BoolType>(unary.getType()))
    return {};
  return unary.getInput();
}

/// Swaps the regions of a cir.if or cir.ternary. A cir.if without an else
/// gets an empty then.
void swapRegions(IRRewriter &rewriter, Operation *op) {
  Region &first = op->getRegion(0), &second = op->getRegion(1);
  if (second.empty()) {
    second.takeBody(first);
    OpBuilder::InsertionGuard guard(rewriter);
    rewriter.createBlock(&first);
    cir::YieldOp::create(rewriter, op->getLoc());
    return;
  }
  Region temp;
  temp.takeBody(first);
  first.takeBody(second);
  second.takeBody(temp);
}

/// Swaps the two weights of `op`'s `cir.branch_weights`, which belong to
/// its regions in order, when its regions swap. Weights of another shape
/// are dropped, since nothing says which region each one is for.
void swapBranchWeights(Operation *op) {
  Attribute weights = op->getAttr("cir.branch_weights");
  if (!weights)
    return;
  if (auto list = dyn_cast<ArrayAttr>(weights); list && list.size() == 2) {
    op->setAttr("cir.branch_weights",
                ArrayAttr::get(op->getContext(), {list[1], list[0]}));
    return;
  }
  if (auto list = dyn_cast<DenseI32ArrayAttr>(weights);
      list && list.size() == 2) {
    op->setAttr("cir.branch_weights",
                DenseI32ArrayAttr::get(op->getContext(), {list[1], list[0]}));
    return;
  }
  op->removeAttr("cir.branch_weights");
}

/// A boolean not folded into what uses it: a compare it inverts, or a
/// cir.if, cir.ternary or cir.select that branches the other way.
bool foldNot(IRRewriter &rewriter, Operation *op, Counts &counts) {
  if (auto unary = dyn_cast<cir::UnaryOp>(op)) {
    if (!getNotOperand(unary.getResult()))
      return false;
    auto cmp = unary.getInput().getDefiningOp<cir::CmpOp>();
    if (!cmp || !cir::hasOneNonDebugUse(cmp.getOperation()) ||
        !isa<cir::IntType, cir::BoolType, cir::PointerType>(
            cmp.getLhs().getType()))
      return false;
    std::optional<cir::CmpOpKind> kind = inverse(cmp.getKind());
    if (!kind)
      return false;
    rewriter.setInsertionPoint(unary);
    auto inverted = cast<cir::CmpOp>(rewriter.clone(*cmp));
    inverted.setKind(*kind);
    rewriter.replaceOp(unary, inverted.getResult());
    cir::releaseDebugUses(cmp);
    rewriter.eraseOp(cmp);
    ++counts.nots;
    return true;
  }
  if (isa<cir::IfOp, cir::TernaryOp>(op)) {
    Value b = getNotOperand(op->getOperand(0));
    if (!b)
      return false;
    rewriter.modifyOpInPlace(op, [&] {
      op->setOperand(0, b);
      swapRegions(rewriter, op);
      swapBranchWeights(op);
    });
    ++counts.nots;
    return true;
  }
  if (auto select = dyn_cast<cir::SelectOp>(op)) {
    Value b = getNotOperand(select.getCondition());
    if (!b)
      return false;
    Value t = select.getTrueValue(), f = select.getFalseValue();
    rewriter.modifyOpInPlace(select, [&] { select->setOperands({b, f, t}); });
    ++counts.nots;
    return true;
  }
  return false;
}

/// `x` and its type if `value` is an integral cast of `x` to a wider type.
std::optional<std::pair<Value, cir::IntType>> getExtension(Value value) {
  auto cast = value.getDefiningOp<cir::CastOp>();
  if (!cast || cast.getKind() != cir::CastKind::integral)
    return std::nullopt;
  auto from = dyn_cast<cir::IntType>(cast.getSrc().getType());
  auto to = dyn_cast<cir::IntType>(cast.getType());
  if (!from || !to || to.getWidth() <= from.getWidth())
    return std::nullopt;
  return std::make_pair(cast.getSrc(), from);
}

/// Whether a compare of two values extended from `from` to `to` gives the
/// same result on the narrow values. A zero extension keeps both orders; a
/// sign extension keeps the signed order only.
bool keepsOrder(cir::CmpOpKind kind, cir::IntType from, cir::IntType to) {
  return from.isUnsigned() || to.isSigned() || kind == cir::CmpOpKind::eq ||
         kind == cir::CmpOpKind::ne;
}

/// A compare of values widened from one type, or of a widened value with a
/// constant the narrow type holds, made on the narrow type; a compare for
/// equality of two `bool_to_int` casts made on the booleans.
bool narrowCmp(IRRewriter &rewriter, cir::CmpOp cmp, Counts &counts) {
  Value lhs = cmp.getLhs(), rhs = cmp.getRhs();
  cir::CmpOpKind kind = cmp.getKind();
  auto replaceOperands = [&](Value a, Value b) {
    rewriter.setInsertionPoint(cmp);
    auto narrow = cast<cir::CmpOp>(rewriter.clone(*cmp));
    narrow->setOperands({a, b});
    rewriter.replaceOp(cmp, narrow.getResult());
    ++counts.narrowed;
    return true;
  };
  auto lhsCast = lhs.getDefiningOp<cir::CastOp>();
  auto rhsCast = rhs.getDefiningOp<cir::CastOp>();
  if (lhsCast && rhsCast && lhsCast.getKind() == cir::CastKind::bool_to_int &&
      rhsCast.getKind() == cir::CastKind::bool_to_int &&
      (kind == cir::CmpOpKind::eq || kind == cir::CmpOpKind::ne))
    return replaceOperands(lhsCast.getSrc(), rhsCast.getSrc());
  auto to = dyn_cast<cir::IntType>(lhs.getType());
  std::optional<std::pair<Value, cir::IntType>> a = getExtension(lhs);
  if (!to || !a || !keepsOrder(kind, a->second, to))
    return false;
  if (std::optional<std::pair<Value, cir::IntType>> b = getExtension(rhs)) {
    if (b->second != a->second)
      return false;
    return replaceOperands(a->first, b->first);
  }
  std::optional<llvm::APInt> k = getConstantInt(rhs);
  if (!k)
    return false;
  cir::IntType from = a->second;
  llvm::APInt narrow = k->trunc(from.getWidth());
  llvm::APInt back = from.isSigned() ? narrow.sext(k->getBitWidth())
                                     : narrow.zext(k->getBitWidth());
  if (back != *k)
    return false;
  rewriter.setInsertionPoint(cmp);
  Value constant = cir::ConstantOp::create(rewriter, cmp.getLoc(),
                                           cir::IntAttr::get(from, narrow));
  return replaceOperands(a->first, constant);
}

bool simplifyCmp(IRRewriter &rewriter, cir::CmpOp cmp, Counts &counts) {
  Value lhs = cmp.getLhs(), rhs = cmp.getRhs();
  Type type = lhs.getType();
  bool exact = isa<cir::IntType, cir::BoolType, cir::PointerType>(type);
  // x cmp x.
  if (exact && lhs == rhs) {
    std::optional<bool> value;
    switch (cmp.getKind()) {
    case cir::CmpOpKind::eq:
    case cir::CmpOpKind::le:
    case cir::CmpOpKind::ge:
      value = true;
      break;
    case cir::CmpOpKind::ne:
    case cir::CmpOpKind::lt:
    case cir::CmpOpKind::gt:
      value = false;
      break;
    default:
      break;
    }
    if (value) {
      rewriter.setInsertionPoint(cmp);
      rewriter.replaceOpWithNewOp<cir::ConstantOp>(
          cmp, cir::BoolAttr::get(cmp.getContext(), *value));
      ++counts.compares;
      return true;
    }
  }
  // bool_to_int(b) == / != 0 or 1.
  auto toInt = lhs.getDefiningOp<cir::CastOp>();
  std::optional<llvm::APInt> k = getConstantInt(rhs);
  if (toInt && toInt.getKind() == cir::CastKind::bool_to_int && k &&
      (k->isZero() || k->isOne()) &&
      (cmp.getKind() == cir::CmpOpKind::eq ||
       cmp.getKind() == cir::CmpOpKind::ne)) {
    bool same = (cmp.getKind() == cir::CmpOpKind::ne) == k->isZero();
    Value b = toInt.getSrc();
    rewriter.setInsertionPoint(cmp);
    if (same)
      rewriter.replaceOp(cmp, b);
    else
      rewriter.replaceOpWithNewOp<cir::UnaryOp>(cmp, b.getType(),
                                                cir::UnaryOpKind::Not, b);
    ++counts.compares;
    return true;
  }
  // A constant on the left moves to the right.
  if (exact && matchPattern(lhs, m_Constant()) &&
      !matchPattern(rhs, m_Constant())) {
    if (std::optional<cir::CmpOpKind> kind = swapped(cmp.getKind())) {
      rewriter.modifyOpInPlace(cmp, [&] {
        cmp.setKind(*kind);
        cmp->setOperands({rhs, lhs});
      });
      ++counts.swapped;
      return true;
    }
  }
  return false;
}

/// The value every cir.yield that leaves `op` gives for result `index`, if
/// they all give the same value from outside `op`.
Value getCommonYield(Operation *op, unsigned index) {
  Value common;
  for (Region &region : op->getRegions()) {
    if (auto scope = dyn_cast<cir::ScopeOp>(op))
      if (&region != &scope.getScopeRegion())
        continue;
    for (Block &block : region) {
      auto yield = dyn_cast<cir::YieldOp>(block.getTerminator());
      if (!yield)
        continue;
      if (yield.getNumOperands() <= index)
        return {};
      Value value = yield.getOperand(index);
      if (op->isAncestor(value.getParentRegion()->getParentOp()) ||
          (common && value != common))
        return {};
      common = value;
    }
  }
  return common;
}

/// Whether `region` is one block of speculatable values (and compares,
/// selects and boolean nots of them) ending in a cir.yield of one value.
/// Debug ops in it do not count.
bool isSpeculatableRegion(Region &region) {
  if (!region.hasOneBlock())
    return false;
  Block &block = region.front();
  auto yield = dyn_cast<cir::YieldOp>(block.getTerminator());
  if (!yield || yield.getNumOperands() != 1)
    return false;
  for (Operation &op : block.without_terminator()) {
    if (isDebugOp(&op) || isSpeculatableValue(&op) ||
        isa<cir::CmpOp, cir::SelectOp>(op))
      continue;
    if (auto unary = dyn_cast<cir::UnaryOp>(op))
      if (unary.getKind() == cir::UnaryOpKind::Not &&
          isa<cir::BoolType>(unary.getType()))
        continue;
    return false;
  }
  return true;
}

/// Erases the debug ops of a region that becomes part of a select, as
/// LLVM's SimplifyCFG does when it speculates a block: the value one path
/// gives a variable is not its value on the other path. A declaration of a
/// slot stays: it holds wherever it is, and the slot stays without it.
void eraseSpeculatedDebugOps(IRRewriter &rewriter, Block &block) {
  for (Operation &op : llvm::make_early_inc_range(block)) {
    auto declare = dyn_cast<cir::DebugDeclareOp>(op);
    if (declare && declare.getAddr().getDefiningOp<cir::AllocaOp>())
      continue;
    if (isDebugOp(&op))
      rewriter.eraseOp(&op);
  }
}

bool simplifyOp(IRRewriter &rewriter, Operation *op, Counts &counts,
                const Enabled &enabled) {
  if (enabled.foldNots &&
      isa<cir::UnaryOp, cir::IfOp, cir::TernaryOp, cir::SelectOp>(op) &&
      foldNot(rewriter, op, counts))
    return true;
  if (isa<cir::UnaryOp>(op))
    return false;
  if (auto cast = dyn_cast<cir::CastOp>(op)) {
    if (foldWithFolder(rewriter, op) || foldIntegralChain(rewriter, cast) ||
        foldBitcastChain(rewriter, cast)) {
      ++counts.casts;
      return true;
    }
    return false;
  }
  if (auto stride = dyn_cast<cir::PtrStrideOp>(op)) {
    std::optional<llvm::APInt> k = getConstantInt(stride.getStride());
    if (k && k->isZero()) {
      rewriter.replaceOp(stride, stride.getBase());
      ++counts.strides;
      return true;
    }
    return false;
  }
  if (auto cmp = dyn_cast<cir::CmpOp>(op))
    return simplifyCmp(rewriter, cmp, counts) ||
           (enabled.narrowCompares && narrowCmp(rewriter, cmp, counts));
  if (auto binop = dyn_cast<cir::BinOp>(op)) {
    if (isCommutative(binop) && matchPattern(binop.getLhs(), m_Constant()) &&
        !matchPattern(binop.getRhs(), m_Constant())) {
      Value lhs = binop.getLhs(), rhs = binop.getRhs();
      rewriter.modifyOpInPlace(binop, [&] { binop->setOperands({rhs, lhs}); });
      ++counts.swapped;
      return true;
    }
    return false;
  }
  if (auto select = dyn_cast<cir::SelectOp>(op)) {
    // The folder misses equal arms that are not constants: it compares
    // their constant attributes first, and two missing ones are equal.
    if (select.getTrueValue() == select.getFalseValue()) {
      rewriter.replaceOp(select, select.getTrueValue());
      ++counts.selects;
      return true;
    }
    if (foldWithFolder(rewriter, op)) {
      ++counts.selects;
      return true;
    }
    std::optional<bool> t = getConstantBool(select.getTrueValue());
    std::optional<bool> f = getConstantBool(select.getFalseValue());
    if (t && f && *t != *f && isa<cir::BoolType>(select.getType()) &&
        isa<cir::BoolType>(select.getCondition().getType())) {
      Value c = select.getCondition();
      rewriter.setInsertionPoint(select);
      if (*t)
        rewriter.replaceOp(select, c);
      else
        rewriter.replaceOpWithNewOp<cir::UnaryOp>(select, c.getType(),
                                                  cir::UnaryOpKind::Not, c);
      ++counts.selects;
      return true;
    }
    return false;
  }
  if (isa<cir::IfOp, cir::TernaryOp, cir::ScopeOp>(op)) {
    bool changed = false;
    for (OpResult result : op->getResults()) {
      // Debug uses take the common value too: the same code, and an exact
      // debug value.
      if (result.use_empty()) // debug-uses: replaced like other uses
        continue;
      if (Value common = getCommonYield(op, result.getResultNumber())) {
        rewriter.replaceAllUsesWith(result, common);
        ++counts.results;
        changed = true;
      }
    }
    auto ternary = dyn_cast<cir::TernaryOp>(op);
    if (ternary && ternary->getNumResults() == 1 &&
        isa<cir::IntType, cir::BoolType, cir::PointerType,
            cir::FPTypeInterface>(ternary->getResult(0).getType()) &&
        isSpeculatableRegion(ternary.getTrueRegion()) &&
        isSpeculatableRegion(ternary.getFalseRegion())) {
      Value values[2];
      Region *regions[2] = {&ternary.getTrueRegion(),
                            &ternary.getFalseRegion()};
      for (unsigned i = 0; i < 2; ++i) {
        Block &block = regions[i]->front();
        auto yield = cast<cir::YieldOp>(block.getTerminator());
        values[i] = yield.getOperand(0);
        rewriter.eraseOp(yield);
        eraseSpeculatedDebugOps(rewriter, block);
        rewriter.inlineBlockBefore(&block, ternary);
      }
      rewriter.setInsertionPoint(ternary);
      rewriter.replaceOpWithNewOp<cir::SelectOp>(ternary, ternary.getCond(),
                                                 values[0], values[1]);
      ++counts.ternaries;
      return true;
    }
    return changed;
  }
  return false;
}

/// Whether `op` may go once nothing uses it: no regions, no memory
/// effects, not a terminator or a call.
bool isErasable(Operation *op) {
  return op->getNumRegions() == 0 && !op->hasTrait<OpTrait::IsTerminator>() &&
         !isa<CallOpInterface>(op) && isMemoryEffectFree(op);
}

/// Erases the ops nothing but debug ops uses, and then the ones only they
/// used; returns how many went. Debug uses are released first (-g).
unsigned eraseDeadOps(IRRewriter &rewriter, cir::FuncOp func) {
  // A constant that only debug values use and that is among the constants at
  // the start of the function stays: releasing it would make it there again.
  Block *entry = &func.getBody().front();
  auto isDead = [entry](Operation *op) {
    if (cir::isDebugOp(op) || !cir::hasNoNonDebugUses(op) || !isErasable(op))
      return false;
    if (!isa<cir::ConstantOp>(op) || op->getBlock() != entry ||
        op->use_empty()) // debug-uses: has uses, and all are debug ops
      return true;
    for (Operation *prev = op->getPrevNode(); // debug-ops: constants only
         prev; prev = prev->getPrevNode())    // debug-ops: constants only
      if (!isa<cir::ConstantOp>(prev))
        return true;
    return false;
  };
  llvm::SetVector<Operation *> worklist;
  func.getBody().walk([&](Operation *op) {
    if (isDead(op))
      worklist.insert(op);
  });
  unsigned erased = 0;
  while (!worklist.empty()) {
    Operation *op = worklist.pop_back_val();
    if (cir::hasNonDebugUses(op))
      continue;
    SmallVector<Operation *> operands;
    for (Value operand : op->getOperands())
      if (Operation *def = operand.getDefiningOp())
        operands.push_back(def);
    cir::releaseDebugUses(op);
    rewriter.eraseOp(op);
    ++erased;
    for (Operation *def : operands)
      if (isDead(def))
        worklist.insert(def);
  }
  return erased;
}

struct CIRPeepholePass : public impl::CIRPeepholeBase<CIRPeepholePass> {
  using CIRPeepholeBase::CIRPeepholeBase;

  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    if (func.getBody().empty())
      return;
    if (Operation *unmodeled = findUnmodeledControlFlow(func)) {
      ++numSkippedFunctions;
      if (remarks)
        func.emitRemark("not simplified: control flow at ")
            << unmodeled->getName();
      markAllAnalysesPreserved();
      return;
    }
    Counts counts;
    Enabled enabled;
    enabled.foldNots = foldNots;
    enabled.narrowCompares = narrowCompares;
    IRRewriter rewriter(func.getContext());
    bool everChanged = false;
    for (unsigned i = 0; i < maxIterations; ++i) {
      bool changed = false;
      // Outer ops first, so an op moves in front of an op that moved out.
      SmallVector<Operation *> values;
      func.getBody().walk<WalkOrder::PreOrder>([&](Operation *op) {
        if (isSpeculatableValue(op))
          values.push_back(op);
      });
      for (Operation *op : values)
        if (hoist(op)) {
          ++counts.hoisted;
          changed = true;
        }
      // Inner ops first for the rewrites; collect first, since a rewrite
      // replaces ops.
      SmallVector<Operation *> ops;
      func.getBody().walk([&](Operation *op) {
        if (isa<cir::CastOp, cir::PtrStrideOp, cir::CmpOp, cir::BinOp,
                cir::SelectOp, cir::IfOp, cir::TernaryOp, cir::ScopeOp>(op) ||
            (foldNots && isa<cir::UnaryOp>(op)))
          ops.push_back(op);
      });
      llvm::DenseSet<Operation *> erased;
      for (Operation *op : ops) {
        if (erased.contains(op))
          continue;
        // A rewrite erases only the op itself, a ternary's yields and debug
        // ops, and nothing a later entry names, except a ternary that
        // becomes a select: its regions' ops move out first, so they stay
        // valid.
        bool isTernary = isa<cir::TernaryOp>(op);
        // An inverted compare replaces the not and erases the compare.
        Operation *cmp = nullptr;
        if (auto unary = dyn_cast<cir::UnaryOp>(op))
          cmp = unary.getInput().getDefiningOp();
        if (simplifyOp(rewriter, op, counts, enabled)) {
          changed = true;
          if (isTernary)
            erased.insert(op);
          if (cmp)
            erased.insert(cmp);
        }
      }
      unsigned dead = eraseDeadOps(rewriter, func);
      numDeadOps += dead;
      everChanged |= changed || dead;
      if (!changed)
        break;
    }
    numHoisted += counts.hoisted;
    numCasts += counts.casts;
    numStrides += counts.strides;
    numCompares += counts.compares;
    numSelects += counts.selects;
    numSwapped += counts.swapped;
    numResults += counts.results;
    numTernaries += counts.ternaries;
    numNots += counts.nots;
    numNarrowed += counts.narrowed;
    if (!everChanged)
      markAllAnalysesPreserved();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRPeepholePass() {
  return std::make_unique<CIRPeepholePass>();
}
