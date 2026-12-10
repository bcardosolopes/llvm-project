//===- StructuredSCCP.cpp - Constant propagation through regions ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Sparse conditional constant propagation on structured ClangIR, for the
// link-time compile after the inliner. MLIR's dataflow solver finds the
// values that are constant through the region successors of cir.if,
// cir.scope, cir.ternary, the loops, cir.switch and cir.try; the integer
// arithmetic, shifts and comparisons, which have no folders in the dialect,
// are evaluated here. The pass then
//
//   - replaces each value proven constant, region results included, with a
//     cir.const;
//   - replaces a cir.if or cir.ternary whose condition is constant with the
//     region it takes: inlined when that region is one block that ends in
//     cir.yield and holds no stack slot, else in a cir.scope;
//   - erases a cir.while or cir.for whose condition is constant false, and
//     replaces a cir.do whose condition is constant false with its body when
//     no break or continue leaves that body;
//   - makes a cir.brcond or cir.switch.flat with a constant condition a
//     cir.br, and erases the blocks that nothing then reaches;
//   - with erase-dead-tails, erases the ops after an op that cannot complete
//     (a cir.scope, cir.if, cir.ternary or cir.do none of whose regions
//     reaches its end, because each path ends in cir.unreachable or
//     cir.trap, as after a noreturn call or a throw, or leaves by return,
//     break or continue) and ends that block with cir.unreachable.
//
// A fold removes the values of a dead region from the results it joined, so
// the pass runs the analysis again until nothing changes or it reaches its
// iteration limit.
//
// Blocks that only a goto reaches are not reachable for the region
// successors, so a function with gotos or labels is left alone, as is one
// with other control flow they do not describe: indirect branches, asm goto,
// block addresses, setjmp, a case label nested in a statement, a coroutine,
// or an op that names a region without blocks as a successor.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/StructuredSCCP.h"
#include "PassDetail.h"
#include "mlir/Analysis/DataFlow/ConstantPropagationAnalysis.h"
#include "mlir/Analysis/DataFlow/DeadCodeAnalysis.h"
#include "mlir/Analysis/DataFlowFramework.h"
#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/Interfaces/CallInterfaces.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Transforms/FoldUtils.h"
#include "mlir/Transforms/RegionUtils.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/StructuredIPSCCP.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"

using namespace mlir;
using namespace mlir::dataflow;

namespace mlir {
#define GEN_PASS_DEF_STRUCTUREDIPSCCP
#define GEN_PASS_DEF_STRUCTUREDSCCP
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

//===----------------------------------------------------------------------===//
// Evaluating the integer ops
//===----------------------------------------------------------------------===//

/// The value of `op` when its operands are `lhs` and `rhs`; null when it is
/// not a constant or would be undefined.
Attribute evaluate(cir::BinOp op, Attribute lhs, Attribute rhs) {
  if (op.getSaturated())
    return {};
  if (auto lb = dyn_cast_if_present<cir::BoolAttr>(lhs)) {
    auto rb = dyn_cast_if_present<cir::BoolAttr>(rhs);
    if (!rb || !isa<cir::BoolType>(op.getResult().getType()))
      return {};
    bool l = lb.getValue(), r = rb.getValue();
    switch (op.getKind()) {
    case cir::BinOpKind::And:
      return cir::BoolAttr::get(op.getContext(), l && r);
    case cir::BinOpKind::Or:
      return cir::BoolAttr::get(op.getContext(), l || r);
    case cir::BinOpKind::Xor:
      return cir::BoolAttr::get(op.getContext(), l != r);
    default:
      return {};
    }
  }
  auto li = dyn_cast_if_present<cir::IntAttr>(lhs);
  auto ri = dyn_cast_if_present<cir::IntAttr>(rhs);
  auto type = dyn_cast<cir::IntType>(op.getResult().getType());
  if (!li || !ri || !type || li.getType() != type || ri.getType() != type)
    return {};
  const llvm::APInt &a = li.getValue();
  const llvm::APInt &b = ri.getValue();
  if (a.getBitWidth() != type.getWidth() || b.getBitWidth() != type.getWidth())
    return {};
  bool isSigned = type.isSigned();
  llvm::APInt result;
  switch (op.getKind()) {
  // With nsw or nuw an overflow gives poison, which the wrapped value
  // refines.
  case cir::BinOpKind::Add:
    result = a + b;
    break;
  case cir::BinOpKind::Sub:
    result = a - b;
    break;
  case cir::BinOpKind::Mul:
    result = a * b;
    break;
  case cir::BinOpKind::Div:
  case cir::BinOpKind::Rem:
    if (b.isZero() || (isSigned && a.isMinSignedValue() && b.isAllOnes()))
      return {};
    if (op.getKind() == cir::BinOpKind::Div)
      result = isSigned ? a.sdiv(b) : a.udiv(b);
    else
      result = isSigned ? a.srem(b) : a.urem(b);
    break;
  case cir::BinOpKind::And:
    result = a & b;
    break;
  case cir::BinOpKind::Or:
    result = a | b;
    break;
  case cir::BinOpKind::Xor:
    result = a ^ b;
    break;
  default:
    return {};
  }
  return cir::IntAttr::get(type, result);
}

Attribute evaluate(cir::ShiftOp op, Attribute value, Attribute amount) {
  auto vi = dyn_cast_if_present<cir::IntAttr>(value);
  auto ai = dyn_cast_if_present<cir::IntAttr>(amount);
  auto type = dyn_cast<cir::IntType>(op.getResult().getType());
  if (!vi || !ai || !type || vi.getType() != type)
    return {};
  auto amountType = dyn_cast<cir::IntType>(ai.getType());
  const llvm::APInt &x = vi.getValue();
  const llvm::APInt &n = ai.getValue();
  if (!amountType || x.getBitWidth() != type.getWidth() ||
      (amountType.isSigned() && n.isNegative()) || n.uge(type.getWidth()))
    return {};
  unsigned k = n.getZExtValue();
  llvm::APInt result = op.getIsShiftleft()
                           ? x.shl(k)
                           : (type.isSigned() ? x.ashr(k) : x.lshr(k));
  return cir::IntAttr::get(type, result);
}

Attribute evaluate(cir::CmpOp op, Attribute lhs, Attribute rhs) {
  std::optional<bool> result;
  cir::CmpOpKind kind = op.getKind();
  bool isEquality = kind == cir::CmpOpKind::eq || kind == cir::CmpOpKind::ne;
  if (auto li = dyn_cast_if_present<cir::IntAttr>(lhs)) {
    auto ri = dyn_cast_if_present<cir::IntAttr>(rhs);
    auto type = dyn_cast<cir::IntType>(op.getLhs().getType());
    if (!ri || !type || li.getType() != type || ri.getType() != type)
      return {};
    const llvm::APInt &a = li.getValue();
    const llvm::APInt &b = ri.getValue();
    if (a.getBitWidth() != b.getBitWidth())
      return {};
    bool s = type.isSigned();
    switch (kind) {
    case cir::CmpOpKind::lt:
      result = s ? a.slt(b) : a.ult(b);
      break;
    case cir::CmpOpKind::le:
      result = s ? a.sle(b) : a.ule(b);
      break;
    case cir::CmpOpKind::gt:
      result = s ? a.sgt(b) : a.ugt(b);
      break;
    case cir::CmpOpKind::ge:
      result = s ? a.sge(b) : a.uge(b);
      break;
    case cir::CmpOpKind::eq:
      result = a == b;
      break;
    case cir::CmpOpKind::ne:
      result = a != b;
      break;
    default:
      return {};
    }
  } else if (auto lb = dyn_cast_if_present<cir::BoolAttr>(lhs)) {
    auto rb = dyn_cast_if_present<cir::BoolAttr>(rhs);
    if (!rb || !isEquality)
      return {};
    result = (lb.getValue() == rb.getValue()) == (kind == cir::CmpOpKind::eq);
  } else if (auto lp = dyn_cast_if_present<cir::ConstPtrAttr>(lhs)) {
    // Two constant addresses, null or an integer cast to a pointer.
    auto rp = dyn_cast_if_present<cir::ConstPtrAttr>(rhs);
    if (!rp || !isEquality || lp.getType() != rp.getType())
      return {};
    result = (lp.getValue().getInt() == rp.getValue().getInt()) ==
             (kind == cir::CmpOpKind::eq);
  }
  if (!result)
    return {};
  return cir::BoolAttr::get(op.getContext(), *result);
}

/// The constant an integer, bool or pointer-to-bool cast of a constant
/// gives. The folder of `cir.cast` folds a constant only when it is the
/// result of a `cir.const`, and only for `integral`; the analysis has
/// constants that are not.
Attribute evaluate(cir::CastOp op, Attribute src) {
  switch (op.getKind()) {
  case cir::CastKind::integral: {
    auto value = dyn_cast_if_present<cir::IntAttr>(src);
    auto srcType = dyn_cast<cir::IntType>(op.getSrc().getType());
    auto dstType = dyn_cast<cir::IntType>(op.getType());
    if (!value || !srcType || !dstType || value.getType() != srcType)
      return {};
    llvm::APInt result = srcType.isSigned()
                             ? value.getValue().sextOrTrunc(dstType.getWidth())
                             : value.getValue().zextOrTrunc(dstType.getWidth());
    return cir::IntAttr::get(dstType, result);
  }
  case cir::CastKind::int_to_bool: {
    auto value = dyn_cast_if_present<cir::IntAttr>(src);
    if (!value || !isa<cir::IntType>(op.getSrc().getType()) ||
        !isa<cir::BoolType>(op.getType()))
      return {};
    return cir::BoolAttr::get(op.getContext(), !value.getValue().isZero());
  }
  case cir::CastKind::bool_to_int: {
    auto value = dyn_cast_if_present<cir::BoolAttr>(src);
    auto dstType = dyn_cast<cir::IntType>(op.getType());
    if (!value || !dstType || !isa<cir::BoolType>(op.getSrc().getType()))
      return {};
    return cir::IntAttr::get(
        dstType, llvm::APInt(dstType.getWidth(), value.getValue() ? 1 : 0));
  }
  case cir::CastKind::ptr_to_bool: {
    auto value = dyn_cast_if_present<cir::ConstPtrAttr>(src);
    if (!value || !isa<cir::PointerType>(op.getSrc().getType()) ||
        !isa<cir::BoolType>(op.getType()))
      return {};
    return cir::BoolAttr::get(op.getContext(), !value.isNullValue());
  }
  default:
    return {};
  }
}

/// MLIR's constant propagation, with the CIR integer ops evaluated.
///
/// A folder may fold an op to a value instead of a constant: CIR folds
/// `int_to_bool(bool_to_int(x))`, `not(not(x))` and
/// `complex.real(complex.create(a, b))` to a value that is not an operand.
/// MLIR's propagation would join that value's state once, without visiting
/// the op again when the state changes, so a value constant only for a while
/// (a region result before its second region is visited) would stay
/// constant. Here a fold to an operand takes the operand's state, to which
/// the op is subscribed, and a fold to any other value gives an unknown.
class CIRConstantPropagation : public SparseConstantPropagation {
public:
  CIRConstantPropagation(DataFlowSolver &solver, bool evaluateCasts)
      : SparseConstantPropagation(solver), evaluateCasts(evaluateCasts) {}

  LogicalResult
  visitOperation(Operation *op,
                 ArrayRef<const Lattice<ConstantValue> *> operands,
                 ArrayRef<Lattice<ConstantValue> *> results) override {
    if (op->getNumRegions()) {
      setAllToEntryStates(results);
      return success();
    }
    SmallVector<Attribute, 8> constants;
    for (const Lattice<ConstantValue> *operand : operands) {
      if (operand->getValue().isUninitialized())
        return success();
      constants.push_back(operand->getValue().getConstantValue());
    }

    if (isa<cir::BinOp, cir::ShiftOp, cir::CmpOp>(op) &&
        constants.size() == 2 && results.size() == 1) {
      Attribute folded;
      if (constants[0] && constants[1]) {
        if (auto binOp = dyn_cast<cir::BinOp>(op))
          folded = evaluate(binOp, constants[0], constants[1]);
        else if (auto shiftOp = dyn_cast<cir::ShiftOp>(op))
          folded = evaluate(shiftOp, constants[0], constants[1]);
        else
          folded = evaluate(cast<cir::CmpOp>(op), constants[0], constants[1]);
      }
      if (!folded) {
        setAllToEntryStates(results);
        return success();
      }
      propagateIfChanged(results[0], results[0]->join(ConstantValue(
                                         folded, op->getDialect())));
      return success();
    }

    if (evaluateCasts && isa<cir::CastOp>(op) && constants.size() == 1 &&
        constants[0] && results.size() == 1) {
      if (Attribute folded = evaluate(cast<cir::CastOp>(op), constants[0])) {
        propagateIfChanged(results[0], results[0]->join(ConstantValue(
                                           folded, op->getDialect())));
        return success();
      }
    }

    // A fold must not change the op: the constants it sees are the states
    // of its operands, not necessarily their values at run time.
    SmallVector<Value, 8> originalOperands(op->getOperands());
    DictionaryAttr originalAttrs = op->getAttrDictionary();
    SmallVector<OpFoldResult, 8> foldResults;
    if (failed(op->fold(constants, foldResults))) {
      setAllToEntryStates(results);
      return success();
    }
    if (foldResults.empty()) {
      op->setOperands(originalOperands);
      op->setAttrs(originalAttrs);
      setAllToEntryStates(results);
      return success();
    }
    for (auto [lattice, foldResult] : llvm::zip(results, foldResults)) {
      if (auto attr = dyn_cast_if_present<Attribute>(foldResult)) {
        propagateIfChanged(
            lattice, lattice->join(ConstantValue(attr, op->getDialect())));
        continue;
      }
      auto *it = llvm::find(originalOperands, cast<Value>(foldResult));
      if (it == originalOperands.end()) {
        setToEntryState(lattice);
        continue;
      }
      const Lattice<ConstantValue> *operand =
          operands[it - originalOperands.begin()];
      propagateIfChanged(lattice, lattice->join(operand->getValue()));
    }
    return success();
  }

private:
  bool evaluateCasts;
};

//===----------------------------------------------------------------------===//
// The rewrite
//===----------------------------------------------------------------------===//

struct Counts {
  unsigned values = 0, ifs = 0, ternaries = 0, loopsErased = 0,
           loopsUnwrapped = 0, branches = 0, blocks = 0, deadOps = 0,
           deadTails = 0, deadTailOps = 0, solverFree = 0;
};

/// Whether the switch's region holds only cases, debug ops and its yield.
bool isFlatSwitch(cir::SwitchOp switchOp) {
  Region &body = switchOp.getBody();
  if (!body.hasOneBlock())
    return false;
  Block &block = body.front();
  for (Operation &op : block.without_terminator())
    if (!isa<cir::CaseOp>(op) && !cir::isDebugOp(&op))
      return false;
  return isa<cir::YieldOp>(block.getTerminator());
}

/// Whether `branch` names a region without blocks as a successor, from its
/// entry or from one of its terminators. MLIR's dead-code analysis enters
/// the first block of every successor region.
bool hasEmptySuccessorRegion(RegionBranchOpInterface branch) {
  SmallVector<RegionSuccessor> successors;
  auto anyEmpty = [&] {
    return llvm::any_of(successors, [](RegionSuccessor &successor) {
      return !successor.isParent() && successor.getSuccessor()->empty();
    });
  };
  branch.getSuccessorRegions(RegionBranchPoint::parent(), successors);
  if (anyEmpty())
    return true;
  for (Region &region : branch->getRegions()) {
    for (Block &block : region) {
      if (block.empty())
        continue;
      auto term = dyn_cast<RegionBranchTerminatorOpInterface>(block.back());
      if (!term)
        continue;
      successors.clear();
      branch.getSuccessorRegions(RegionBranchPoint(term), successors);
      if (anyEmpty())
        return true;
    }
  }
  return false;
}

/// The first op of `func` with control flow that the region successors do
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
    if (auto branch = dyn_cast<RegionBranchOpInterface>(op))
      unmodeled |= hasEmptySuccessorRegion(branch);
    if (!unmodeled)
      return WalkResult::advance();
    found = op;
    return WalkResult::interrupt();
  });
  return found;
}

/// The constant boolean `value` holds, if it is a cir.const.
std::optional<bool> getConstantBool(Value value) {
  auto constant = value.getDefiningOp<cir::ConstantOp>();
  auto attr = constant ? dyn_cast<cir::BoolAttr>(constant.getValue()) : nullptr;
  if (!attr)
    return std::nullopt;
  return attr.getValue();
}

/// Whether erasing `op`, whose results nothing uses, keeps what the program
/// does. Having no memory effects is not enough: a call without memory
/// effects may still not return, and a region may hold a loop that never
/// ends or a terminator that leaves more than the op, such as `cir.return`
/// in a statement expression. So `op` is not a call, and its regions, if
/// any, hold no loop or call and leave only through `cir.yield`.
bool isErasable(Operation *op) {
  // Debug ops nested in `op` go with it (-g).
  if (op->hasTrait<OpTrait::IsTerminator>() || isa<CallOpInterface>(op) ||
      !cir::isMemoryEffectFreeIgnoringDebug(op))
    return false;
  if (op->getNumRegions() == 0)
    return true;
  WalkResult result = op->walk([&](Operation *inner) {
    if (inner == op)
      return WalkResult::advance();
    if (isa<cir::LoopOpInterface, CallOpInterface>(inner) ||
        (inner->hasTrait<OpTrait::IsTerminator>() && !isa<cir::YieldOp>(inner)))
      return WalkResult::interrupt();
    return WalkResult::advance();
  });
  return !result.wasInterrupted();
}

/// The constant value of a loop's condition region, if the region only
/// computes that constant.
std::optional<bool> getConstantCondition(Region &cond) {
  if (!cond.hasOneBlock())
    return std::nullopt;
  Block &block = cond.front();
  auto condition = dyn_cast<cir::ConditionOp>(block.getTerminator());
  if (!condition)
    return std::nullopt;
  // Erasing the loop drops this region, which runs once: everything in it
  // must be erasable.
  for (Operation &op : block.without_terminator())
    if (!cir::isDebugOp(&op) && !isErasable(&op))
      return std::nullopt;
  return getConstantBool(condition.getCondition());
}

/// Whether a break or continue in `loop`'s body leaves or continues `loop`.
bool hasOwnBreakOrContinue(Operation *loop, Region &body) {
  WalkResult result = body.walk([&](Operation *op) {
    if (!isa<cir::BreakOp, cir::ContinueOp>(op))
      return WalkResult::advance();
    bool isBreak = isa<cir::BreakOp>(op);
    for (Operation *parent = op->getParentOp(); parent;
         parent = parent->getParentOp()) {
      if (isa<cir::LoopOpInterface>(parent) ||
          (isBreak && isa<cir::SwitchOp>(parent)))
        return parent == loop ? WalkResult::interrupt() : WalkResult::advance();
    }
    return WalkResult::advance();
  });
  return result.wasInterrupted();
}

/// Replace `op` with the ops of `region`, which it runs exactly once and
/// whose cir.yield gives `op`'s results.
void replaceWithRegion(IRRewriter &rewriter, Operation *op, Region &region) {
  if (region.hasOneBlock()) {
    Block &block = region.front();
    auto yield = dyn_cast<cir::YieldOp>(block.getTerminator());
    // A stack slot belongs to the allocation scope `op` is; it moves to the
    // enclosing one only inside a cir.scope.
    bool holdsSlot = llvm::any_of(block.without_terminator(), [](Operation &o) {
      return isa<cir::AllocaOp, cir::StackSaveOp, cir::StackRestoreOp>(o);
    });
    if (yield && !holdsSlot && block.getNumArguments() == 0) {
      SmallVector<Value> values(yield.getArgs());
      rewriter.eraseOp(yield);
      rewriter.inlineBlockBefore(&block, op);
      rewriter.replaceOp(op, values);
      return;
    }
  }
  rewriter.setInsertionPoint(op);
  OperationState state(op->getLoc(), cir::ScopeOp::getOperationName());
  state.addTypes(op->getResultTypes());
  state.addRegion();
  state.addRegion();
  Operation *scope = rewriter.create(state);
  scope->getRegion(0).takeBody(region);
  rewriter.replaceOp(op, scope->getResults());
}

/// Fold `op` if its condition decides it; returns whether it did.
bool foldDecidedOp(IRRewriter &rewriter, Operation *op, Counts &counts) {
  if (auto ifOp = dyn_cast<cir::IfOp>(op)) {
    std::optional<bool> cond = getConstantBool(ifOp.getCondition());
    if (!cond)
      return false;
    Region &taken = *cond ? ifOp.getThenRegion() : ifOp.getElseRegion();
    if (taken.empty())
      rewriter.eraseOp(ifOp);
    else
      replaceWithRegion(rewriter, ifOp, taken);
    ++counts.ifs;
    return true;
  }
  if (auto ternary = dyn_cast<cir::TernaryOp>(op)) {
    std::optional<bool> cond = getConstantBool(ternary.getCond());
    if (!cond)
      return false;
    replaceWithRegion(rewriter, ternary,
                      *cond ? ternary.getTrueRegion()
                            : ternary.getFalseRegion());
    ++counts.ternaries;
    return true;
  }
  if (isa<cir::WhileOp, cir::ForOp>(op)) {
    auto loop = cast<cir::LoopOpInterface>(op);
    std::optional<bool> cond = getConstantCondition(loop.getCond());
    if (!cond || *cond || op->getNumResults())
      return false;
    rewriter.eraseOp(op);
    ++counts.loopsErased;
    return true;
  }
  if (auto doWhile = dyn_cast<cir::DoWhileOp>(op)) {
    std::optional<bool> cond = getConstantCondition(doWhile.getCond());
    if (!cond || *cond || op->getNumResults() ||
        hasOwnBreakOrContinue(op, doWhile.getBody()))
      return false;
    replaceWithRegion(rewriter, op, doWhile.getBody());
    ++counts.loopsUnwrapped;
    return true;
  }
  if (auto brCond = dyn_cast<cir::BrCondOp>(op)) {
    std::optional<bool> cond = getConstantBool(brCond.getCond());
    if (!cond)
      return false;
    rewriter.setInsertionPoint(brCond);
    if (*cond)
      rewriter.replaceOpWithNewOp<cir::BrOp>(brCond, brCond.getDestTrue(),
                                             brCond.getDestOperandsTrue());
    else
      rewriter.replaceOpWithNewOp<cir::BrOp>(brCond, brCond.getDestFalse(),
                                             brCond.getDestOperandsFalse());
    ++counts.branches;
    return true;
  }
  if (auto switchOp = dyn_cast<cir::SwitchFlatOp>(op)) {
    auto constant = switchOp.getCondition().getDefiningOp<cir::ConstantOp>();
    auto value =
        constant ? dyn_cast<cir::IntAttr>(constant.getValue()) : nullptr;
    if (!value)
      return false;
    Block *dest = switchOp.getDefaultDestination();
    ValueRange operands = switchOp.getDefaultOperands();
    for (auto [i, caseValue] : llvm::enumerate(switchOp.getCaseValues())) {
      auto caseInt = dyn_cast<cir::IntAttr>(caseValue);
      if (!caseInt ||
          caseInt.getValue().getBitWidth() != value.getValue().getBitWidth())
        return false;
      if (caseInt.getValue() == value.getValue()) {
        dest = switchOp.getCaseDestinations()[i];
        operands = switchOp.getCaseOperands()[i];
        break;
      }
    }
    rewriter.setInsertionPoint(switchOp);
    rewriter.replaceOpWithNewOp<cir::BrOp>(switchOp, dest, operands);
    ++counts.branches;
    return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Code after an op that cannot complete
//===----------------------------------------------------------------------===//

/// Whether control can leave `region` to the op that holds it: the region
/// is empty, or one of its blocks is empty or ends in cir.yield. A block
/// ends in cir.unreachable or cir.trap where CIRGen puts them, after a
/// noreturn call, a throw or std::terminate; cir.return, cir.break and
/// cir.continue leave for somewhere else.
bool regionCanComplete(Region &region) {
  if (region.empty())
    return true;
  return llvm::any_of(region, [](Block &block) {
    return block.empty() || isa<cir::YieldOp>(block.back());
  });
}

/// Whether control can go from `op` to the op after it. Only cir.scope,
/// cir.if, cir.ternary and cir.do are looked into; any other op may
/// complete.
bool canComplete(Operation *op) {
  if (auto scope = dyn_cast<cir::ScopeOp>(op))
    return regionCanComplete(scope.getScopeRegion());
  if (auto ifOp = dyn_cast<cir::IfOp>(op))
    return ifOp.getElseRegion().empty() ||
           regionCanComplete(ifOp.getThenRegion()) ||
           regionCanComplete(ifOp.getElseRegion());
  if (auto ternary = dyn_cast<cir::TernaryOp>(op))
    return regionCanComplete(ternary.getTrueRegion()) ||
           regionCanComplete(ternary.getFalseRegion());
  if (auto doWhile = dyn_cast<cir::DoWhileOp>(op))
    return regionCanComplete(doWhile.getBody()) ||
           hasOwnBreakOrContinue(op, doWhile.getBody());
  return true;
}

/// Whether `block` may end in cir.unreachable in place of its terminator:
/// a block of the function, of a scope's body, of cir.if, cir.ternary or
/// cir.case, of a loop's body, or of a try's body. Not a switch's body,
/// whose cases a dispatch reaches, nor a loop's condition or step, nor a
/// cleanup or a handler.
bool mayEndUnreachable(Block &block) {
  Operation *parent = block.getParentOp();
  Region *region = block.getParent();
  if (isa<cir::FuncOp, cir::IfOp, cir::TernaryOp, cir::CaseOp>(parent))
    return true;
  if (auto scope = dyn_cast<cir::ScopeOp>(parent))
    return region == &scope.getScopeRegion();
  if (auto loop = dyn_cast<cir::LoopOpInterface>(parent))
    return region == &loop.getBody();
  if (auto tryOp = dyn_cast<cir::TryOp>(parent))
    return region == &tryOp.getTryRegion();
  return false;
}

/// Erases the ops of `block` after the first one that cannot complete and
/// ends the block with cir.unreachable; returns how many ops went. Nothing
/// goes when a value of those ops is used outside them. The op that cannot
/// complete stays whole, with the cleanups and handlers inside it.
unsigned eraseDeadTail(IRRewriter &rewriter, Block &block) {
  if (block.empty() || !mayEndUnreachable(block))
    return 0;
  Operation *stop = nullptr;
  for (Operation &op : block.without_terminator()) {
    if (!canComplete(&op)) {
      stop = &op;
      break;
    }
  }
  if (!stop)
    return 0;
  Operation *first = stop->getNextNode();
  if (first == &block.back() && isa<cir::UnreachableOp, cir::TrapOp>(first))
    return 0;
  auto inTail = [&](Operation *user) {
    Operation *ancestor = block.findAncestorOpInBlock(*user);
    return ancestor && stop->isBeforeInBlock(ancestor);
  };
  for (Operation *op = first; op; op = op->getNextNode())
    for (Value result : op->getResults())
      for (Operation *user : cir::nonDebugUsers(result))
        if (!inTail(user))
          return 0;
  unsigned erased = 0;
  while (&block.back() != stop) {
    cir::releaseDebugUses(&block.back());
    rewriter.eraseOp(&block.back());
    ++erased;
  }
  rewriter.setInsertionPointToEnd(&block);
  cir::UnreachableOp::create(rewriter, stop->getLoc());
  return erased;
}

/// Erases the code after ops that cannot complete, inner blocks first so
/// that an op whose regions all lost their exits is seen as unable to
/// complete in turn; returns whether anything went.
bool eraseDeadTails(IRRewriter &rewriter, cir::FuncOp func, Counts &counts) {
  SmallVector<Block *> blocks;
  func->walk<WalkOrder::PostOrder>(
      [&](Block *block) { blocks.push_back(block); });
  // A tail's own blocks come before its block in post order, so no block
  // left in the list is erased before it is visited.
  bool changed = false;
  for (Block *block : blocks) {
    if (unsigned erased = eraseDeadTail(rewriter, *block)) {
      ++counts.deadTails;
      counts.deadTailOps += erased;
      changed = true;
    }
  }
  // A cir.do whose body cannot complete never runs its condition: it is
  // its body.
  SmallVector<cir::DoWhileOp> loops;
  func->walk([&](cir::DoWhileOp loop) {
    if (loop->getNumResults() == 0 && !canComplete(loop))
      loops.push_back(loop);
  });
  for (cir::DoWhileOp loop : loops) {
    replaceWithRegion(rewriter, loop, loop.getBody());
    ++counts.loopsUnwrapped;
    changed = true;
  }
  return changed;
}

unsigned countBlocks(cir::FuncOp func) {
  unsigned n = 0;
  func->walk([&](Operation *op) {
    for (Region &region : op->getRegions())
      n += region.getBlocks().size();
  });
  return n;
}

//===----------------------------------------------------------------------===//
// Functions whose regions hold one block each
//===----------------------------------------------------------------------===//

/// A constant value with the dialect that materializes it, as the solver's
/// `ConstantValue` carries them; a null `attr` is the unknown value.
struct LocalConstant {
  Attribute attr;
  Dialect *dialect = nullptr;
};

/// The solver's two analyses, dead code and CIRConstantPropagation, computed
/// in one forward pass for a function whose regions each hold one block
/// without arguments and whose terminators branch to no block. There, no
/// value flows around a loop except through memory, so each value's state
/// follows from the states before it, and a region's values do not depend on
/// which edge made it live: one visit of each live region in order gives the
/// solver's fixpoint. The pass asks the region ops and their terminators for
/// their successors with the same operand constants the dead-code analysis
/// gives them, and joins a region op's results over the terminators that
/// return to it, as the solver does. A value without an entry in `states` is
/// uninitialized: in a region never live, or computed from one.
class LocalPropagation {
public:
  LocalPropagation(llvm::DenseMap<Value, LocalConstant> &states,
                   bool evaluateCasts)
      : states(states), evaluateCasts(evaluateCasts) {}

  /// Returns false when the function has a shape the pass does not model;
  /// the solver must run then.
  bool run(cir::FuncOp func) {
    Region &body = func.getBody();
    if (!body.hasOneBlock())
      return false;
    for (BlockArgument arg : body.getArguments())
      states[arg] = LocalConstant();
    return visitBlock(body.front());
  }

private:
  llvm::DenseMap<Value, LocalConstant> &states;
  bool evaluateCasts;

  const LocalConstant *lookup(Value value) const {
    auto it = states.find(value);
    return it == states.end() ? nullptr : &it->second;
  }

  /// What `DeadCodeAnalysis::getOperandValues` gives: nothing when an
  /// operand is uninitialized.
  std::optional<SmallVector<Attribute>> operandValues(Operation *op) const {
    SmallVector<Attribute> values;
    for (Value operand : op->getOperands()) {
      const LocalConstant *state = lookup(operand);
      if (!state)
        return std::nullopt;
      values.push_back(state->attr);
    }
    return values;
  }

  void setUnknown(Operation &op) {
    for (Value result : op.getResults())
      states[result] = LocalConstant();
  }

  bool visitBlock(Block &block) {
    for (Operation &op : block) {
      if (op.getNumSuccessors())
        return false;
      bool hasBody = llvm::any_of(
          op.getRegions(), [](Region &region) { return !region.empty(); });
      if (auto branch = dyn_cast<RegionBranchOpInterface>(op)) {
        if (!visitRegionBranch(branch))
          return false;
        continue;
      }
      if (hasBody) {
        // The dead-code analysis makes every entry block live; the results
        // are unknown, from the call rules or from CIRConstantPropagation.
        if (isa<CallableOpInterface>(op))
          return false;
        for (Region &region : op.getRegions()) {
          if (region.empty())
            continue;
          if (!region.hasOneBlock() || region.front().getNumArguments() ||
              !visitBlock(region.front()))
            return false;
        }
        setUnknown(op);
        continue;
      }
      if (op.getNumResults() == 0)
        continue;
      if (isa<CallOpInterface>(op) || op.getNumRegions()) {
        setUnknown(op);
        continue;
      }
      transfer(op);
    }
    return true;
  }

  /// CIRConstantPropagation::visitOperation for an op without regions.
  void transfer(Operation &op) {
    SmallVector<Attribute, 8> constants;
    for (Value operand : op.getOperands()) {
      const LocalConstant *state = lookup(operand);
      if (!state)
        return;
      constants.push_back(state->attr);
    }
    if (isa<cir::BinOp, cir::ShiftOp, cir::CmpOp>(op) &&
        constants.size() == 2 && op.getNumResults() == 1) {
      Attribute folded;
      if (constants[0] && constants[1]) {
        if (auto binOp = dyn_cast<cir::BinOp>(op))
          folded = evaluate(binOp, constants[0], constants[1]);
        else if (auto shiftOp = dyn_cast<cir::ShiftOp>(op))
          folded = evaluate(shiftOp, constants[0], constants[1]);
        else
          folded = evaluate(cast<cir::CmpOp>(op), constants[0], constants[1]);
      }
      states[op.getResult(0)] = {folded, folded ? op.getDialect() : nullptr};
      return;
    }
    if (evaluateCasts && isa<cir::CastOp>(op) && constants.size() == 1 &&
        constants[0] && op.getNumResults() == 1) {
      if (Attribute folded = evaluate(cast<cir::CastOp>(op), constants[0])) {
        states[op.getResult(0)] = {folded, op.getDialect()};
        return;
      }
    }
    SmallVector<Value, 8> originalOperands(op.getOperands());
    DictionaryAttr originalAttrs = op.getAttrDictionary();
    SmallVector<OpFoldResult, 8> foldResults;
    if (failed(op.fold(constants, foldResults))) {
      setUnknown(op);
      return;
    }
    if (foldResults.empty()) {
      op.setOperands(originalOperands);
      op.setAttrs(originalAttrs);
      setUnknown(op);
      return;
    }
    for (auto [result, foldResult] : llvm::zip(op.getResults(), foldResults)) {
      if (auto attr = dyn_cast_if_present<Attribute>(foldResult)) {
        states[result] = {attr, op.getDialect()};
        continue;
      }
      auto *it = llvm::find(originalOperands, cast<Value>(foldResult));
      if (it == originalOperands.end()) {
        states[result] = LocalConstant();
        continue;
      }
      // The operand is initialized: transfer returned above otherwise. Copy
      // its state first: inserting `result` can grow the map.
      LocalConstant operandState = *lookup(*it);
      states[result] = operandState;
    }
  }

  /// The dead-code analysis's region edges and the solver's joins of a
  /// region op's results.
  bool visitRegionBranch(RegionBranchOpInterface branch) {
    std::optional<SmallVector<Attribute>> operands =
        operandValues(branch.getOperation());
    // No region is live, and the results stay uninitialized.
    if (!operands)
      return true;
    SmallVector<OperandRange> toParent;
    SmallVector<Region *> worklist;
    llvm::SmallPtrSet<Region *, 4> live;
    auto addEdges =
        [&](ArrayRef<RegionSuccessor> successors,
            llvm::function_ref<OperandRange(RegionSuccessor)> operandsTo) {
          for (const RegionSuccessor &successor : successors) {
            if (successor.isParent()) {
              toParent.push_back(operandsTo(successor));
              continue;
            }
            Region *region = successor.getSuccessor();
            if (live.insert(region).second)
              worklist.push_back(region);
          }
        };
    SmallVector<RegionSuccessor> successors;
    branch.getEntrySuccessorRegions(*operands, successors);
    addEdges(successors, [&](RegionSuccessor successor) {
      return branch.getEntrySuccessorOperands(successor);
    });
    for (size_t i = 0; i < worklist.size(); ++i) {
      Region *region = worklist[i];
      if (!region->hasOneBlock() || region->front().getNumArguments())
        return false;
      Block &block = region->front();
      if (!visitBlock(block))
        return false;
      if (block.empty() || !block.back().hasTrait<OpTrait::IsTerminator>())
        return false;
      auto terminator =
          dyn_cast<RegionBranchTerminatorOpInterface>(block.back());
      if (!terminator)
        continue;
      std::optional<SmallVector<Attribute>> values =
          operandValues(terminator.getOperation());
      if (!values)
        continue;
      successors.clear();
      terminator.getSuccessorRegions(*values, successors);
      addEdges(successors, [&](RegionSuccessor successor) {
        return terminator.getSuccessorOperands(successor);
      });
    }
    for (OperandRange incoming : toParent)
      if (incoming.size() != branch->getNumResults())
        return false;
    for (OpResult result : branch->getResults()) {
      std::optional<LocalConstant> joined;
      for (OperandRange incoming : toParent) {
        const LocalConstant *state = lookup(incoming[result.getResultNumber()]);
        if (!state)
          continue;
        if (!joined)
          joined = *state;
        else if (joined->attr != state->attr)
          joined = LocalConstant();
        // Equal constants from two dialects: the solver keeps the one its
        // worklist reaches first, so let it decide.
        else if (joined->attr && joined->dialect != state->dialect)
          return false;
      }
      if (joined)
        states[result] = *joined;
    }
    return true;
  }
};

/// One round of analysis and rewrite; sets `changed` when the control flow
/// changed, which can make more values constant.
LogicalResult runOnce(cir::FuncOp func, Counts &counts, bool &changed,
                      bool eraseTails, bool solverOnly, bool evaluateCasts) {
  MLIRContext *context = func.getContext();
  IRRewriter rewriter(context);
  // The analysis does not run what follows an op that cannot complete, so
  // its values would stay unknown: erase that code first.
  if (eraseTails && eraseDeadTails(rewriter, func, counts))
    changed = true;

  // Where every region holds one block, one forward pass computes what the
  // solver would, without its per-op states.
  llvm::DenseMap<Value, LocalConstant> local;
  std::unique_ptr<DataFlowSolver> solver;
  if (!solverOnly && LocalPropagation(local, evaluateCasts).run(func)) {
    ++counts.solverFree;
  } else {
    local.clear();
    solver = std::make_unique<DataFlowSolver>(
        DataFlowConfig().setInterprocedural(false));
    solver->load<DeadCodeAnalysis>();
    solver->load<CIRConstantPropagation>(evaluateCasts);
    if (failed(solver->initializeAndRun(func)))
      return failure();
  }
  auto lookup = [&](Value value) -> LocalConstant {
    if (!solver) {
      auto it = local.find(value);
      return it == local.end() ? LocalConstant() : it->second;
    }
    const auto *lattice = solver->lookupState<Lattice<ConstantValue>>(value);
    if (!lattice || lattice->getValue().isUninitialized())
      return {};
    return {lattice->getValue().getConstantValue(),
            lattice->getValue().getConstantDialect()};
  };

  OperationFolder folder(context);
  Block *entry = &func.getBody().front();
  // Replaces a value known to be constant; true when code used it. Debug
  // values of a value only they use take the constant too (-g), and that
  // counts as no replacement, so the op goes or stays as without -g.
  auto replace = [&](Value value) {
    bool code = cir::hasNonDebugUses(value);
    if (!code && value.use_empty()) // debug-uses: no use at all
      return false;
    LocalConstant known = lookup(value);
    auto attr = dyn_cast_if_present<TypedAttr>(known.attr);
    if (!attr || attr.getType() != value.getType())
      return false;
    Value constant =
        folder.getOrCreateConstant(entry, known.dialect, attr, value.getType());
    if (!constant)
      return false;
    value.replaceAllUsesWith(constant);
    if (!code)
      return false;
    ++counts.values;
    return true;
  };

  // Results, innermost first, so that an op whose results became constants
  // and that is otherwise dead goes after the ops in it.
  func.getBody().walk([&](Operation *op) {
    if (op->getNumResults() == 0 || isa<cir::ConstantOp>(op))
      return;
    bool any = false, all = true;
    for (Value result : op->getResults()) {
      if (replace(result))
        any = true;
      else if (cir::hasNonDebugUses(result))
        all = false;
    }
    // Not wouldOpBeTriviallyDead: it erases reads, and an atomic load
    // reads.
    if (any && all && isErasable(op))
      cir::eraseWithDebugUses(op);
  });
  func.getBody().walk([&](Block *block) {
    if (block == entry)
      return;
    for (BlockArgument arg : block->getArguments())
      replace(arg);
  });

  // Decided ops, innermost first: folding an outer op may erase a region
  // that holds inner ones only after they were visited.
  SmallVector<Operation *> candidates;
  func.getBody().walk([&](Operation *op) {
    if (isa<cir::IfOp, cir::TernaryOp, cir::WhileOp, cir::ForOp, cir::DoWhileOp,
            cir::BrCondOp, cir::SwitchFlatOp>(op))
      candidates.push_back(op);
  });
  for (Operation *op : candidates)
    changed |= foldDecidedOp(rewriter, op, counts);

  unsigned before = countBlocks(func);
  if (succeeded(eraseUnreachableBlocks(rewriter, func->getRegions()))) {
    counts.blocks += before - countBlocks(func);
    changed = true;
  }

  // The constants and arithmetic nothing uses any more, and then what only
  // they used: only ops that isErasable allows, without regions.
  // A constant that only debug values use and that is among the constants
  // at the start of the function already stays: erasing it would give its
  // debug values an equal constant there again (releaseDebugUses).
  Block *entryBlock = &func.getBody().front();
  auto isLeadingConstant = [entryBlock](Operation *op) {
    if (!isa<cir::ConstantOp>(op) || op->getBlock() != entryBlock)
      return false;
    for (Operation *prev = op->getPrevNode(); // debug-ops: constants only
         prev; prev = prev->getPrevNode())    // debug-ops: constants only
      if (!isa<cir::ConstantOp>(prev))
        return false;
    return true;
  };
  auto isDead = [&](Operation *op) {
    if (!op->use_empty() && // debug-uses: has uses, and all are debug ops
        isLeadingConstant(op))
      return false;
    return cir::hasNoNonDebugUses(op) && op->getNumRegions() == 0 &&
           isErasable(op);
  };
  llvm::SetVector<Operation *> dead;
  func.getBody().walk([&](Operation *op) {
    if (isDead(op))
      dead.insert(op);
  });
  while (!dead.empty()) {
    Operation *op = dead.pop_back_val();
    SmallVector<Operation *, 4> defs;
    for (Value operand : op->getOperands())
      if (Operation *def = operand.getDefiningOp())
        defs.push_back(def);
    cir::eraseWithDebugUses(op);
    ++counts.deadOps;
    for (Operation *def : defs)
      if (isDead(def))
        dead.insert(def);
  }
  return success();
}

/// What a function's rounds of analysis and rewrite run with.
struct Options {
  unsigned maxIterations;
  bool remarks, eraseTails, solverOnly, evaluateCasts;
};

/// The outcome of simplifying one function.
enum class Simplified { Empty, Skipped, Ran };

/// Runs rounds of analysis and rewrite on `func` until nothing changes, at
/// most `options.maxIterations`; a function with control flow the regions
/// do not describe is left alone.
FailureOr<Simplified> simplifyFunction(cir::FuncOp func, const Options &options,
                                       Counts &counts, unsigned &iterations,
                                       bool &everChanged) {
  if (func.getBody().empty())
    return Simplified::Empty;
  if (Operation *unmodeled = findUnmodeledControlFlow(func)) {
    if (options.remarks)
      func.emitRemark("not simplified: control flow at ")
          << unmodeled->getName();
    return Simplified::Skipped;
  }
  for (unsigned i = 0; i < options.maxIterations; ++i) {
    ++iterations;
    bool changed = false;
    if (failed(runOnce(func, counts, changed, options.eraseTails,
                       options.solverOnly, options.evaluateCasts)))
      return failure();
    everChanged |= changed;
    if (!changed)
      break;
  }
  return Simplified::Ran;
}

struct StructuredSCCPPass
    : public impl::StructuredSCCPBase<StructuredSCCPPass> {
  using StructuredSCCPBase::StructuredSCCPBase;

  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    Options options{maxIterations, remarks, eraseDeadTailsOption, solverOnly,
                    evaluateCastsOption};
    Counts counts;
    unsigned iterations = 0;
    bool everChanged = false;
    FailureOr<Simplified> simplified =
        simplifyFunction(func, options, counts, iterations, everChanged);
    if (failed(simplified))
      return signalPassFailure();
    numIterations += iterations;
    if (*simplified == Simplified::Empty)
      return;
    if (*simplified == Simplified::Skipped) {
      ++numSkippedFunctions;
      markAllAnalysesPreserved();
      return;
    }
    numValues += counts.values;
    numIfs += counts.ifs;
    numTernaries += counts.ternaries;
    numLoopsErased += counts.loopsErased;
    numLoopsUnwrapped += counts.loopsUnwrapped;
    numBranches += counts.branches;
    numBlocks += counts.blocks;
    numDeadOps += counts.deadOps;
    numDeadTails += counts.deadTails;
    numDeadTailOps += counts.deadTailOps;
    numSolverFree += counts.solverFree;
    if (!everChanged && counts.values == 0 && counts.deadOps == 0)
      markAllAnalysesPreserved();
  }
};

//===----------------------------------------------------------------------===//
// Constants across calls
//===----------------------------------------------------------------------===//

/// The constant a cir.const defining `value` holds.
TypedAttr getConstantAttr(Value value) {
  auto constant = value.getDefiningOp<cir::ConstantOp>();
  return constant ? constant.getValue() : TypedAttr();
}

/// Whether this unit's body is the only definition any call of a function
/// with `linkage` can run: only a local function. A linkonce or weak copy
/// may lose to another unit's copy, which may have been optimized
/// differently; an available_externally body stands for an external
/// definition that may differ from it; an external function may be replaced
/// at run time.
bool isOnlyDefinition(cir::GlobalLinkageKind linkage) {
  return cir::isLocalLinkage(linkage);
}

struct StructuredIPSCCPPass
    : public impl::StructuredIPSCCPBase<StructuredIPSCCPPass> {
  using StructuredIPSCCPBase::StructuredIPSCCPBase;

  void runOnOperation() override;

private:
  /// Direct calls of each function, and the names used other than as the
  /// callee of a direct call: an address taken, an alias, or a string that
  /// names a function, as `cir.global_ctors` does.
  llvm::DenseMap<StringAttr, SmallVector<cir::CallOp>> calls;
  llvm::DenseSet<StringAttr> otherUses;
  void collectCalls(ModuleOp module);
  void collectOtherUses(ModuleOp module);
  /// Whether `attr` can stand for the same value wherever it is evaluated:
  /// not the address of a thread-local variable, which a coroutine resumed
  /// on another thread would read as that thread's.
  bool isPortableConstant(TypedAttr attr);
  std::optional<SymbolTable> symbols;
};

void StructuredIPSCCPPass::collectCalls(ModuleOp module) {
  calls.clear();
  module.walk([&](cir::CallOp call) {
    if (call.getCalleeAttr())
      calls[call.getCalleeAttr().getAttr()].push_back(call);
  });
}

/// Collected once, after the first round's folds: later folds only remove
/// uses, and the constants the pass creates copy attributes already in the
/// module, so these names stay a superset of those used later.
void StructuredIPSCCPPass::collectOtherUses(ModuleOp module) {
  otherUses.clear();
  // One walker for every attribute, so that each attribute and type it
  // reaches is walked once, however many ops carry it.
  AttrTypeWalker walker;
  walker.addWalk([&](StringAttr string) { otherUses.insert(string); });
  // Debug information names a function (a subprogram's linkage name) without
  // calling it or taking its address: it is no use of the function, or -g
  // would keep its arguments from taking the constants every call passes.
  walker.addWalk([](mlir::LLVM::DINodeAttr) { return WalkResult::skip(); });
  auto note = [&](Attribute attr) { walker.walk<WalkOrder::PreOrder>(attr); };
  note(module->getAttrDictionary());
  NamedAttrList attrs;
  module.walk([&](Operation *op) {
    // The discardable attributes and the inherent ones kept as properties,
    // such as cir.get_global's symbol, without making a dictionary of them
    // for each op.
    attrs.assign(op->getRawDictionaryAttrs().getValue());
    op->getName().populateInherentAttrs(op, attrs);
    bool isFunc = isa<cir::FuncOp>(op);
    auto call = dyn_cast<cir::CallOp>(op);
    for (NamedAttribute attr : attrs) {
      // A function's own name and type are not uses of it, nor is the
      // callee of a direct call.
      if (isFunc && (attr.getName() == SymbolTable::getSymbolAttrName() ||
                     attr.getName() == "function_type"))
        continue;
      if (call && attr.getName() == call.getCalleeAttrName())
        continue;
      note(attr.getValue());
    }
  });
}

bool StructuredIPSCCPPass::isPortableConstant(TypedAttr attr) {
  bool portable = true;
  attr.walk([&](SymbolRefAttr ref) {
    Operation *symbol = symbols->lookup(ref.getRootReference());
    if (auto global = dyn_cast_or_null<cir::GlobalOp>(symbol))
      portable &= !global.getTlsModel();
    else if (!isa_and_nonnull<cir::FuncOp>(symbol))
      portable = false;
  });
  return portable;
}

void StructuredIPSCCPPass::runOnOperation() {
  ModuleOp module = getOperation();
  symbols.emplace(module);
  SmallVector<cir::FuncOp> funcs;
  for (auto func : module.getOps<cir::FuncOp>())
    if (!func.getBody().empty())
      funcs.push_back(func);

  Options options{maxIterations, remarks, eraseDeadTailsOption, solverOnly,
                  evaluateCastsOption};
  Counts counts;
  unsigned iterations = 0;
  llvm::SetVector<Operation *> dirty(funcs.begin(), funcs.end());
  for (unsigned round = 0; round < maxRounds && !dirty.empty(); ++round) {
    ++numRounds;
    // Fold inside each function that changed.
    for (Operation *op : dirty) {
      bool everChanged = false;
      FailureOr<Simplified> simplified = simplifyFunction(
          cast<cir::FuncOp>(op), options, counts, iterations, everChanged);
      if (failed(simplified))
        return signalPassFailure();
      if (round == 0 && *simplified == Simplified::Skipped)
        ++numSkippedFunctions;
    }
    dirty.clear();

    // Then carry constants across calls.
    collectCalls(module);
    if (round == 0)
      collectOtherUses(module);
    for (cir::FuncOp func : funcs) {
      auto it = calls.find(func.getSymNameAttr());
      if (it == calls.end() || func.getOptNone() || func.getCoroutine())
        continue;
      ArrayRef<cir::CallOp> sites = it->second;
      Block &entry = func.getBody().front();
      cir::GlobalLinkageKind linkage = func.getLinkage();

      // Only this body runs for these calls, and no other call reaches it.
      if (!isOnlyDefinition(linkage))
        continue;

      // Arguments: every call passes the same constant.
      if (!otherUses.contains(func.getSymNameAttr()) &&
          !func.getFunctionType().isVarArg()) {
        for (BlockArgument arg : entry.getArguments()) {
          if (!cir::hasNonDebugUses(arg))
            continue;
          TypedAttr common;
          bool same = true;
          for (cir::CallOp call : sites) {
            if (call.getArgOperands().size() != entry.getNumArguments() ||
                call.getCallingConv() != func.getCallingConv()) {
              same = false;
              break;
            }
            TypedAttr attr =
                getConstantAttr(call.getArgOperands()[arg.getArgNumber()]);
            if (!attr || attr.getType() != arg.getType() ||
                (common && attr != common)) {
              same = false;
              break;
            }
            common = attr;
          }
          if (!same || !common || !isPortableConstant(common))
            continue;
          OpBuilder builder = OpBuilder::atBlockBegin(&entry);
          Value constant =
              cir::ConstantOp::create(builder, func.getLoc(), common);
          arg.replaceAllUsesWith(constant);
          ++numArguments;
          dirty.insert(func);
        }
      }

      // Results: every return of this body returns the same constant.
      if (func.getFunctionType().hasVoidReturn())
        continue;
      TypedAttr common;
      bool same = true;
      func.walk([&](cir::ReturnOp ret) {
        TypedAttr attr = ret.getNumOperands() == 1
                             ? getConstantAttr(ret.getOperand(0))
                             : TypedAttr();
        if (!attr || (common && attr != common)) {
          same = false;
          return WalkResult::interrupt();
        }
        common = attr;
        return WalkResult::advance();
      });
      if (!same || !common || !isPortableConstant(common))
        continue;
      for (cir::CallOp call : sites) {
        // A call in a global's initializer region has no caller to fold.
        auto caller = call->getParentOfType<cir::FuncOp>();
        if (!caller || call.getNumResults() != 1 ||
            !cir::hasNonDebugUses(call->getResult(0)) ||
            call->getResult(0).getType() != common.getType() ||
            caller.getOptNone())
          continue;
        OpBuilder builder(call);
        Value constant =
            cir::ConstantOp::create(builder, call.getLoc(), common);
        call->getResult(0).replaceAllUsesWith(constant);
        ++numResults;
        dirty.insert(caller);
      }
    }
  }

  numIterations += iterations;
  numValues += counts.values;
  numIfs += counts.ifs;
  numTernaries += counts.ternaries;
  numLoopsErased += counts.loopsErased;
  numLoopsUnwrapped += counts.loopsUnwrapped;
  numBranches += counts.branches;
  numBlocks += counts.blocks;
  numDeadOps += counts.deadOps;
  numDeadTails += counts.deadTails;
  numDeadTailOps += counts.deadTailOps;
  numSolverFree += counts.solverFree;
}

} // namespace

std::unique_ptr<Pass> mlir::createStructuredSCCPPass() {
  return std::make_unique<StructuredSCCPPass>();
}

std::unique_ptr<Pass> mlir::createStructuredIPSCCPPass() {
  return std::make_unique<StructuredIPSCCPPass>();
}
