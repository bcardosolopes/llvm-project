//===- SCCP.cpp - Sparse conditional constant propagation for CIR ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// MLIR's SCCP replaces values it proves constant but leaves the branches it
// decides in place, and leaves the blocks it proves dead. On CIR the branches
// are the point: once the inliner has substituted a constant argument into a
// callee, the callee's tests on that argument are decided and one arm of each
// is dead. This pass runs the same analysis on each function, then folds the
// decided terminators and erases what is unreachable.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "mlir/Analysis/DataFlow/ConstantPropagationAnalysis.h"
#include "mlir/Analysis/DataFlow/DeadCodeAnalysis.h"
#include "mlir/Analysis/DataFlowFramework.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Transforms/FoldUtils.h"
#include "mlir/Transforms/RegionUtils.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/Statistic.h"

#define DEBUG_TYPE "cir-sccp"

using namespace mlir;
using namespace mlir::dataflow;

namespace mlir {
#define GEN_PASS_DEF_CIRSCCP
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

ALWAYS_ENABLED_STATISTIC(NumSCCPValuesReplaced,
                         "sccp: values replaced with a constant");
ALWAYS_ENABLED_STATISTIC(NumSCCPBranchesFolded,
                         "sccp: cir.brcond with a constant condition made a "
                         "cir.br");
ALWAYS_ENABLED_STATISTIC(NumSCCPSwitchesFolded,
                         "sccp: cir.switch.flat with a constant condition made "
                         "a cir.br");
ALWAYS_ENABLED_STATISTIC(NumSCCPBlocksErased,
                         "sccp: blocks erased as unreachable");

namespace {

/// Replace `value` with a constant if the analysis proved it one.
bool replaceWithConstant(DataFlowSolver &solver, OpBuilder &builder,
                         OperationFolder &folder, Value value) {
  if (value.use_empty() || value.getDefiningOp<cir::ConstantOp>())
    return false;
  const auto *lattice = solver.lookupState<Lattice<ConstantValue>>(value);
  if (!lattice || lattice->getValue().isUninitialized())
    return false;
  Attribute attr = lattice->getValue().getConstantValue();
  if (!attr)
    return false;
  Value constant = folder.getOrCreateConstant(
      builder.getInsertionBlock(), lattice->getValue().getConstantDialect(),
      attr, value.getType());
  if (!constant)
    return false;
  value.replaceAllUsesWith(constant);
  ++NumSCCPValuesReplaced;
  return true;
}

/// The successor and operands `switchOp` takes when its condition is `value`.
std::pair<Block *, ValueRange> switchTarget(cir::SwitchFlatOp switchOp,
                                            const llvm::APInt &value) {
  ArrayAttr cases = switchOp.getCaseValues();
  for (auto [i, caseValue] : llvm::enumerate(cases)) {
    auto caseInt = dyn_cast<cir::IntAttr>(caseValue);
    if (!caseInt || caseInt.getValue().getBitWidth() != value.getBitWidth())
      return {nullptr, {}};
    if (caseInt.getValue() == value)
      return {switchOp.getCaseDestinations()[i], switchOp.getCaseOperands()[i]};
  }
  return {switchOp.getDefaultDestination(), switchOp.getDefaultOperands()};
}

/// Make a terminator whose condition is now a constant an unconditional
/// branch to the successor it takes.
void foldDecidedTerminator(Operation *term, OpBuilder &builder) {
  if (auto brCond = dyn_cast<cir::BrCondOp>(term)) {
    auto cond = brCond.getCond().getDefiningOp<cir::ConstantOp>();
    auto value = cond ? dyn_cast<cir::BoolAttr>(cond.getValue()) : nullptr;
    if (!value)
      return;
    builder.setInsertionPoint(brCond);
    if (value.getValue())
      cir::BrOp::create(builder, brCond.getLoc(), brCond.getDestTrue(),
                        brCond.getDestOperandsTrue());
    else
      cir::BrOp::create(builder, brCond.getLoc(), brCond.getDestFalse(),
                        brCond.getDestOperandsFalse());
    brCond.erase();
    ++NumSCCPBranchesFolded;
    return;
  }
  if (auto switchOp = dyn_cast<cir::SwitchFlatOp>(term)) {
    auto cond = switchOp.getCondition().getDefiningOp<cir::ConstantOp>();
    auto value = cond ? dyn_cast<cir::IntAttr>(cond.getValue()) : nullptr;
    if (!value)
      return;
    auto [dest, operands] = switchTarget(switchOp, value.getValue());
    if (!dest)
      return;
    builder.setInsertionPoint(switchOp);
    cir::BrOp::create(builder, switchOp.getLoc(), dest, operands);
    switchOp.erase();
    ++NumSCCPSwitchesFolded;
  }
}

LogicalResult runOnFunction(cir::FuncOp func) {
  Region &body = func.getBody();
  if (body.empty())
    return success();

  DataFlowSolver solver(DataFlowConfig().setInterprocedural(false));
  solver.load<DeadCodeAnalysis>();
  solver.load<SparseConstantPropagation>();
  if (failed(solver.initializeAndRun(func)))
    return failure();

  MLIRContext *context = func.getContext();
  OperationFolder folder(context);
  OpBuilder builder(context);
  for (Block &block : body) {
    builder.setInsertionPointToStart(&block);
    if (!block.isEntryBlock())
      for (BlockArgument arg : block.getArguments())
        replaceWithConstant(solver, builder, folder, arg);
    for (Operation &op : llvm::make_early_inc_range(block)) {
      if (op.getNumResults() == 0)
        continue;
      builder.setInsertionPoint(&op);
      bool replacedAll = true;
      for (Value result : op.getResults())
        replacedAll &= replaceWithConstant(solver, builder, folder, result);
      if (replacedAll && wouldOpBeTriviallyDead(&op))
        op.erase();
    }
  }

  for (Block &block : body)
    if (!block.empty())
      foldDecidedTerminator(&block.back(), builder);

  IRRewriter rewriter(context);
  size_t blocks = body.getBlocks().size();
  (void)eraseUnreachableBlocks(rewriter, body);
  NumSCCPBlocksErased += blocks - body.getBlocks().size();
  return success();
}

struct CIRSCCPPass : public impl::CIRSCCPBase<CIRSCCPPass> {
  void runOnOperation() override {
    WalkResult result = getOperation()->walk([](cir::FuncOp func) {
      return failed(runOnFunction(func)) ? WalkResult::interrupt()
                                         : WalkResult::skip();
    });
    if (result.wasInterrupted())
      signalPassFailure();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRSCCPPass() {
  return std::make_unique<CIRSCCPPass>();
}

void cir::collectSCCPAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-sccp";
  agg.applied = NumSCCPValuesReplaced.getValue();
  cir::addOptDetector(agg, NumSCCPBranchesFolded,
                      cir::OptRejectReason::SccpFolded);
  cir::addOptDetector(agg, NumSCCPSwitchesFolded,
                      cir::OptRejectReason::SccpFolded);
  cir::addOptDetector(agg, NumSCCPBlocksErased,
                      cir::OptRejectReason::SccpFolded);
  out.push_back(std::move(agg));
}
