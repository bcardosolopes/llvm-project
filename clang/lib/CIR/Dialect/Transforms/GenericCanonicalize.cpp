//===- GenericCanonicalize.cpp - canonicalize kept off goto targets -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// MLIR's greedy rewrite driver erases, at the start of each iteration, every
// block of a region that no block successor reaches from the region's entry,
// whatever the region simplification level. A `cir.goto` names its label; it
// is not a successor. So in structured ClangIR a block that only gotos reach
// looks unreachable, and `canonicalize` erases it with its `cir.label` and all
// of its code. The function then has a goto without its label: it no longer
// verifies, and GotoSolver asserts on the goto.
//
// This pass applies the patterns and folders that `canonicalize` applies. On
// a function without a label it runs the same driver as `canonicalize`, with
// its default configuration. On a function with a label it runs one round of
// the op-list driver, which erases no blocks, simplifies no regions and
// deduplicates no constants. There it roots nothing at an op whose regions
// hold a label: a fold of such an op would drop the label with its region.
// Nor does it fold in a block that no block successor reaches, which every
// block that only gotos reach is, or at an op that holds such a block. The
// verifier checks dominance only in blocks that a successor reaches, so an
// op there may use its own result, directly, through other ops or through a
// region, and a folder may never stop on it or may make IR that is not
// valid. The region driver erases those blocks before it folds for this
// reason; this pass leaves them as they are.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/GenericCanonicalize.h"

#include "mlir/IR/PatternMatch.h"
#include "mlir/Rewrite/FrozenRewritePatternSet.h"
#include "mlir/Transforms/GreedyPatternRewriteDriver.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DepthFirstIterator.h"
#include "llvm/ADT/SmallPtrSet.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRGENERICCANONICALIZE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

struct CIRGenericCanonicalizePass
    : public impl::CIRGenericCanonicalizeBase<CIRGenericCanonicalizePass> {
  using CIRGenericCanonicalizeBase::CIRGenericCanonicalizeBase;

  LogicalResult initialize(MLIRContext *context) override {
    RewritePatternSet owningPatterns(context);
    for (Dialect *dialect : context->getLoadedDialects())
      dialect->getCanonicalizationPatterns(owningPatterns);
    for (RegisteredOperationName op : context->getRegisteredOperations())
      op.getCanonicalizationPatterns(owningPatterns, context);
    patterns =
        std::make_shared<FrozenRewritePatternSet>(std::move(owningPatterns));
    return success();
  }

  void runOnOperation() override;

  std::shared_ptr<const FrozenRewritePatternSet> patterns;
};

/// The ops of `func` that the verifier does not check for dominance: the ops,
/// at any depth, of every block that no block successor reaches from the
/// entry of its region. Also every op that holds one in its regions.
static llvm::SmallPtrSet<Operation *, 16> getUnverifiedOps(cir::FuncOp func) {
  llvm::SmallPtrSet<Operation *, 16> unverified;
  // The ops whose regions are in `unverified` in full. A holder is in
  // `unverified` without its regions.
  llvm::SmallPtrSet<Operation *, 16> whole;
  auto addHolders = [&](Operation *op) {
    for (; op && op != func; op = op->getParentOp())
      if (!unverified.insert(op).second)
        break;
  };
  func.walk([&](Operation *op) {
    for (Region &region : op->getRegions()) {
      if (region.empty() || region.hasOneBlock())
        continue;
      llvm::df_iterator_default_set<Block *, 16> reachable;
      for (Block *block : llvm::depth_first_ext(&region.front(), reachable))
        (void)block;
      for (Block &block : region) {
        if (reachable.count(&block) || block.empty())
          continue;
        // The walk is post-order, so the ops of an unreachable block nested
        // in this one are in `whole` already.
        for (Operation &inner : block)
          inner.walk<WalkOrder::PreOrder>([&](Operation *nested) {
            if (!whole.insert(nested).second)
              return WalkResult::skip();
            unverified.insert(nested);
            return WalkResult::advance();
          });
        addHolders(op);
      }
    }
  });
  return unverified;
}

/// Erases the ops of `func` that only debug ops keep (-g): dead but for debug
/// uses, or but for debug ops nested in them, after releasing the uses.
/// MLIR's driver asks `isOpTriviallyDead`, which counts both, so without this
/// such an op stays with -g and goes without it. Without -g there are no
/// debug ops and this erases nothing.
/// A constant that is among the constants at the start of the function stays:
/// releasing it would make it there again. Only ops `visited` accepts go: the
/// ops the driver that follows looks at. Returns whether it erased an op.
static bool
eraseDebugOnlyOps(cir::FuncOp func,
                  llvm::function_ref<bool(Operation *)> visited = nullptr) {
  if (func.getBody().empty()) // debug-ops: a region without blocks
    return false;
  Block *entry = &func.getBody().front();
  auto isLeadingConstant = [entry](Operation *op) {
    if (!isa<cir::ConstantOp>(op) || op->getBlock() != entry)
      return false;
    for (Operation *prev = op->getPrevNode(); // debug-ops: constants only
         prev; prev = prev->getPrevNode())    // debug-ops: constants only
      if (!isa<cir::ConstantOp>(prev))
        return false;
    return true;
  };
  // Pre-order, and not into an op that goes: what is nested in it goes with
  // it.
  llvm::SmallVector<Operation *> doomed;
  func.walk<WalkOrder::PreOrder>([&](Operation *op) {
    if (op == func.getOperation() || cir::isDebugOp(op) ||
        (visited && !visited(op)) || !cir::isTriviallyDeadIgnoringDebug(op) ||
        isLeadingConstant(op))
      return WalkResult::advance();
    // Only what the driver would keep: an op with uses, all debug ops, or
    // one dead only once the debug ops nested in it are skipped.
    if (op->use_empty() && // debug-uses: has uses, and all are debug ops
        mlir::wouldOpBeTriviallyDead(op))
      return WalkResult::advance();
    doomed.push_back(op);
    return WalkResult::skip();
  });
  for (Operation *op : llvm::reverse(doomed)) {
    // The debug ops nested in `op` go with it.
    op->walk([](Operation *nested) {
      if (cir::isDebugOp(nested))
        nested->dropAllReferences();
    });
    cir::eraseWithDebugUses(op);
  }
  return !doomed.empty();
}

/// Whether control enters at `op` other than from the op before it: a
/// `cir.label`, which gotos reach, or a `cir.case` below the top level of its
/// switch, which the switch enters past the ops before it, as in Duff's
/// device. Such a case can sit in a block that no block successor reaches.
static bool isEntryPoint(Operation *op) {
  if (isa<cir::LabelOp>(op))
    return true;
  auto caseOp = dyn_cast<cir::CaseOp>(op);
  return caseOp && !isa_and_nonnull<cir::SwitchOp>(caseOp->getParentOp());
}

/// The ops that hold an entry point (isEntryPoint) of `func` in their
/// regions.
static llvm::SmallPtrSet<Operation *, 8> getEntryHolders(cir::FuncOp func) {
  llvm::SmallPtrSet<Operation *, 8> holders;
  func.walk([&](Operation *entry) {
    if (!isEntryPoint(entry))
      return;
    for (Operation *op = entry->getParentOp(); op && op != func;
         op = op->getParentOp())
      if (!holders.insert(op).second)
        break;
  });
  return holders;
}

void CIRGenericCanonicalizePass::runOnOperation() {
  cir::FuncOp func = getOperation();
  if (func.isDeclaration())
    return;

  // The configuration of `canonicalize` with its default options.
  GreedyRewriteConfig config;
  config.setUseTopDownTraversal(true);
  config.setRegionSimplificationLevel(GreedySimplifyRegionLevel::Normal);
  config.setMaxIterations(10);

  bool hasEntryPoint = func.walk([](Operation *op) {
                             return isEntryPoint(op) ? WalkResult::interrupt()
                                                     : WalkResult::advance();
                           })
                           .wasInterrupted();
  if (!hasEntryPoint) {
    // With -g, a pattern may leave an op that only debug ops use; without -g
    // the driver erases it and goes on folding. So the driver runs again
    // while one is released, as many times as it iterates at most. Without
    // -g it runs once.
    (void)eraseDebugOnlyOps(func);
    for (int round = 0; round < 10; ++round) {
      (void)applyPatternsGreedily(func, *patterns, config);
      if (!eraseDebugOnlyOps(func))
        break;
    }
    return;
  }

  // The op-list driver: every op of the function in pre-order, but no entry
  // point, no op that holds one, and no op that the verifier does not check
  // for dominance or that holds one. Only these ops: an op that a rewrite
  // creates or moves is not added, so an entry point or a holder that a
  // pattern moves stays out too.
  llvm::SmallPtrSet<Operation *, 8> holders = getEntryHolders(func);
  llvm::SmallPtrSet<Operation *, 16> unverified = getUnverifiedOps(func);
  auto listed = [&](Operation *op) {
    return op != func && !isEntryPoint(op) && !holders.contains(op) &&
           !unverified.contains(op);
  };

  // The driver roots nothing at a new op, so debug-only ops go before it
  // runs; only listed ones, since it erases a dead op only when listed.
  (void)eraseDebugOnlyOps(func, listed);

  llvm::SmallVector<Operation *> ops;
  func.walk<WalkOrder::PreOrder>([&](Operation *op) {
    if (listed(op))
      ops.push_back(op);
  });
  config.setStrictness(GreedyRewriteStrictness::ExistingOps);
  (void)applyOpPatternsGreedily(ops, *patterns, config);
}

} // namespace

std::unique_ptr<Pass> mlir::createCIRGenericCanonicalizePass() {
  return std::make_unique<CIRGenericCanonicalizePass>();
}
