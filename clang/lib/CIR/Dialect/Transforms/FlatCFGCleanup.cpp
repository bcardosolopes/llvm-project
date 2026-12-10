//===- FlatCFGCleanup.cpp - Block cleanup on flat ClangIR -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Flattening gives every structured op its own blocks: a scope's body ends in
// a branch to a continuation block that only it reaches, a nested if's
// continuation only branches on to the enclosing one, and a `do {} while (0)`
// keeps its condition block and back edge. LLVM's SimplifyCFG removes all of
// them after the conversion. This cleanup removes them in flat ClangIR, so the
// converted module does not carry them:
//
//   - a `cir.brcond` on a constant becomes a `cir.br` to the edge it takes;
//   - blocks that no edge reaches from the entry block go, unless one of them
//     holds a label;
//   - a block joins its single predecessor when that ends in a `cir.br` to it;
//   - the predecessors of an argument-less block that holds only a `cir.br`
//     branch to its destination, and the block goes.
//
// With the callees that cannot unwind (cir::FlatCFGCleanupOptions), it also
// does what LLVM's removeUnreachableBlocks does to an invoke of a nounwind
// callee: a `cir.try_call` that the conversion would mark `nounwind` becomes a
// `cir.call` and a `cir.br` to its normal destination, and its landing pad
// goes once no other edge reaches it. The normal edge of a `cir.try_call` may
// then also bypass a block that only branches.
//
// It leaves alone what it cannot see through or must keep in place: a block
// holding a `cir.label` (its address may be taken), a landing pad, the edges
// of `cir.try_call` (but its normal edge with the callees given),
// `cir.indirect_br` and `cir.asm.goto`, a branch with
// attributes (a loop hint rides on the branch), a forwarding block that a back
// edge enters or that branches to a loop header, the blocks that the entry
// block does not reach, a function that still holds a `cir.goto`, and a
// function where a block the entry reaches uses a value that does not
// dominate the use or passes a successor a different number of values than
// it takes.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/FlatCFGCleanup.h"
#include "PassDetail.h"
#include "mlir/IR/Dominance.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRFLATCFGCLEANUP
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// The value of a branch condition that is a constant: a `cir.const` bool, or
/// an `int_to_bool` cast of a `cir.const` integer.
std::optional<bool> constantCondition(Value cond) {
  Operation *def = cond.getDefiningOp();
  if (auto constant = dyn_cast_if_present<cir::ConstantOp>(def)) {
    if (auto b = dyn_cast<cir::BoolAttr>(constant.getValue()))
      return b.getValue();
    return std::nullopt;
  }
  if (auto cast = dyn_cast_if_present<cir::CastOp>(def))
    if (cast.getKind() == cir::CastKind::int_to_bool)
      if (auto constant = cast.getSrc().getDefiningOp<cir::ConstantOp>())
        if (auto i = dyn_cast<cir::IntAttr>(constant.getValue()))
          return !i.getValue().isZero();
  return std::nullopt;
}

Operation *terminatorOf(Block &block) {
  if (block.empty() || !block.back().hasTrait<OpTrait::IsTerminator>())
    return nullptr;
  return &block.back();
}

bool holdsLabel(Block &block) {
  return llvm::any_of(block,
                      [](Operation &op) { return isa<cir::LabelOp>(op); });
}

bool isLandingPad(Block &block) {
  return !block.empty() && isa<cir::EhInflightOp>(block.front());
}

/// A `cir.br` that carries nothing besides its edge.
cir::BrOp plainBranch(Operation *op) {
  auto br = dyn_cast_if_present<cir::BrOp>(op);
  if (!br || !br->getAttrDictionary().empty())
    return nullptr;
  return br;
}

/// Whether the conversion gives `call` `nounwind`: the call carries
/// `nothrow` or a pure or const side effect (convertSideEffectForCall in
/// LowerToLLVM.cpp), or `cannotUnwind` holds for its direct callee.
bool callCannotUnwind(
    cir::TryCallOp call,
    llvm::function_ref<bool(FlatSymbolRefAttr)> cannotUnwind) {
  if (call.getNothrow())
    return true;
  cir::SideEffect effect = call.getSideEffect();
  if (effect == cir::SideEffect::Pure || effect == cir::SideEffect::Const)
    return true;
  FlatSymbolRefAttr callee = call.getCalleeAttr();
  return callee && cannotUnwind(callee);
}

/// Turns each `cir.try_call` that cannot unwind into a `cir.call` with the
/// same callee, call operands and attributes and a `cir.br` to its normal
/// destination. LLVM's removeUnreachableBlocks turns such an invoke into a
/// call too (changeToCall).
bool callsThatCannotUnwind(
    cir::FuncOp func,
    llvm::function_ref<bool(FlatSymbolRefAttr)> cannotUnwind) {
  SmallVector<cir::TryCallOp> tryCalls;
  for (Block &block : func.getBody())
    if (auto tryCall = dyn_cast_if_present<cir::TryCallOp>(terminatorOf(block)))
      if (callCannotUnwind(tryCall, cannotUnwind))
        tryCalls.push_back(tryCall);
  for (cir::TryCallOp tryCall : tryCalls) {
    OpBuilder builder(tryCall);
    Type resultType =
        tryCall.getNumResults() ? tryCall.getResult().getType() : Type();
    // The values the try_call passes to its destinations are not call
    // operands: the normal ones go to the branch, the unwind ones go away with
    // the edge.
    auto call = cir::CallOp::create(
        builder, tryCall.getLoc(), tryCall.getCalleeAttr(), resultType,
        tryCall->getOperands().take_front(cir::getCallOperandsEnd(tryCall)));
    call.setNothrow(tryCall.getNothrow());
    call.setSideEffect(tryCall.getSideEffect());
    call.setCallingConv(tryCall.getCallingConv());
    if (auto extra = tryCall.getExtraAttrsAttr())
      call.setExtraAttrsAttr(extra);
    if (auto ast = tryCall.getAstAttr())
      call.setAstAttr(ast);
    for (NamedAttribute attr : tryCall->getDiscardableAttrs())
      call->setAttr(attr.getName(), attr.getValue());
    tryCall->replaceAllUsesWith(call->getResults());
    cir::BrOp::create(builder, tryCall.getLoc(), tryCall.getNormalDest(),
                      tryCall.getNormalDestOperands());
    tryCall.erase();
  }
  return !tryCalls.empty();
}

/// Turns each `cir.brcond` on a constant into a `cir.br` to the edge it
/// takes. The branch keeps its loop hint only if that edge is still the loop's
/// back edge: a `do {} while (0)` stops being a loop, as in classic codegen.
bool foldConstantBranches(cir::FuncOp func) {
  SmallVector<std::pair<cir::BrCondOp, bool>> folds;
  for (Block &block : func.getBody())
    if (auto brcond = dyn_cast_if_present<cir::BrCondOp>(terminatorOf(block)))
      if (std::optional<bool> taken = constantCondition(brcond.getCond()))
        folds.push_back({brcond, *taken});
  if (folds.empty())
    return false;
  DominanceInfo dominance(func);
  for (auto [brcond, taken] : folds) {
    Block *dest = taken ? brcond.getDestTrue() : brcond.getDestFalse();
    OpBuilder builder(brcond);
    auto br = cir::BrOp::create(builder, brcond.getLoc(), dest,
                                taken ? brcond.getDestOperandsTrue()
                                      : brcond.getDestOperandsFalse());
    if (Attribute hint = brcond->getAttr("loopHint"))
      if (dominance.dominates(dest, brcond->getBlock()))
        br->setAttr("loopHint", hint);
    brcond.erase();
  }
  return true;
}

using BlockSet = llvm::SmallPtrSet<Block *, 32>;

/// The blocks that the entry block reaches.
BlockSet reachableFromEntry(Region &body) {
  BlockSet reached;
  SmallVector<Block *> worklist{&body.front()};
  reached.insert(&body.front());
  while (!worklist.empty())
    for (Block *successor : worklist.pop_back_val()->getSuccessors())
      if (reached.insert(successor).second)
        worklist.push_back(successor);
  return reached;
}

/// Erases the blocks that the entry block does not reach, unless one of them
/// holds a label. Its address may be taken, and the blocks no edge reaches do
/// not obey dominance, so a kept label block may use a value of any of them:
/// then they all stay as they are.
bool eraseUnreachableBlocks(Region &body, const BlockSet &reached) {
  SmallVector<Block *> unreached;
  for (Block &block : body)
    if (!reached.contains(&block))
      unreached.push_back(&block);
  if (llvm::any_of(unreached, [](Block *block) { return holdsLabel(*block); }))
    return false;
  for (Block *block : unreached) {
    block->dropAllDefinedValueUses();
    block->dropAllReferences();
  }
  for (Block *block : unreached)
    block->erase();
  return !unreached.empty();
}

/// Whether an operation in a block that the entry block reaches uses a value
/// that does not dominate it, such as a value of a block that the entry does
/// not reach. Valid code never does, but the verifier is off in the lowering,
/// and computed gotos can reach it with such uses. Merging blocks there could
/// make an operation use its own result.
bool reachedUseNotDominated(cir::FuncOp func, const BlockSet &reached) {
  DominanceInfo dominance(func);
  for (Block &block : func.getBody()) {
    if (!reached.contains(&block))
      continue;
    WalkResult walk = block.walk([&](Operation *op) {
      for (Value operand : op->getOperands())
        if (!dominance.dominates(operand, op))
          return WalkResult::interrupt();
      return WalkResult::advance();
    });
    if (walk.wasInterrupted())
      return true;
  }
  return false;
}

/// Whether a terminator of a block that the entry block reaches passes a
/// successor as many values as the successor takes. Valid code always does,
/// but the verifier is off in the lowering, and joining such a block to its
/// predecessor would read past the values.
bool reachedBranchesMatchArguments(cir::FuncOp func, const BlockSet &reached) {
  for (Block &block : func.getBody()) {
    if (!reached.contains(&block))
      continue;
    auto branch = dyn_cast_if_present<BranchOpInterface>(terminatorOf(block));
    if (!branch)
      continue;
    for (unsigned i = 0, e = branch->getNumSuccessors(); i != e; ++i)
      if (branch.getSuccessorOperands(i).size() !=
          branch->getSuccessor(i)->getNumArguments())
        return false;
  }
  return true;
}

/// The blocks that a back edge enters.
BlockSet loopHeaders(cir::FuncOp func, const BlockSet &reached) {
  DominanceInfo dominance(func);
  BlockSet headers;
  for (Block &block : func.getBody())
    if (reached.contains(&block))
      for (Block *pred : block.getPredecessors())
        if (reached.contains(pred) && dominance.dominates(&block, pred))
          headers.insert(&block);
  return headers;
}

/// Joins `block` to its single predecessor when that ends in a `cir.br` to it.
bool mergeIntoPredecessor(Block &block, BlockSet &reached) {
  Block *pred = block.getSinglePredecessor();
  if (!pred || pred == &block || !reached.contains(&block) ||
      holdsLabel(block) || isLandingPad(block))
    return false;
  cir::BrOp br = plainBranch(terminatorOf(*pred));
  if (!br)
    return false;
  for (auto [arg, operand] :
       llvm::zip_equal(block.getArguments(), br.getDestOperands()))
    arg.replaceAllUsesWith(operand);
  br.erase();
  pred->getOperations().splice(pred->end(), block.getOperations());
  reached.erase(&block);
  block.erase();
  return true;
}

/// Sends the predecessors of an argument-less block that holds only a
/// `cir.br` to that branch's destination, and erases the block. As in LLVM's
/// SimplifyCFG, a block that a back edge enters, or that branches to one,
/// stays: bypassing it would give a loop more latches or let two loops share
/// a header.
bool bypassForwarder(Block &block, BlockSet &reached, const BlockSet &headers,
                     bool throughNormalEdges) {
  if (block.getNumArguments() != 0 || !llvm::hasSingleElement(block) ||
      block.hasNoPredecessors() || !reached.contains(&block) ||
      headers.contains(&block))
    return false;
  cir::BrOp forward = plainBranch(&block.front());
  if (!forward)
    return false;
  Block *dest = forward.getDest();
  if (dest == &block || isLandingPad(*dest) || headers.contains(dest))
    return false;

  llvm::SmallSetVector<Block *, 4> preds(block.pred_begin(), block.pred_end());
  for (Block *pred : preds) {
    Operation *term = terminatorOf(*pred);
    if (!term || !reached.contains(pred))
      return false;
    if (isa<cir::SwitchFlatOp>(term)) {
      if (!forward.getDestOperands().empty())
        return false;
    } else if (auto tryCall = dyn_cast<cir::TryCallOp>(term)) {
      // A `cir.try_call` could pass the block's values on its normal edge,
      // but one of them may be the call's own result, which the call cannot
      // pass. So only a destination without arguments takes its normal edge.
      // Its unwind edge enters a landing pad, never a block that only
      // branches.
      if (!throughNormalEdges || tryCall.getUnwindDest() == &block ||
          dest->getNumArguments() != 0)
        return false;
    } else if (!isa<cir::BrOp, cir::BrCondOp>(term)) {
      return false;
    }
    // A block with arguments takes one set of values per predecessor, so a
    // terminator may not reach it twice.
    if (dest->getNumArguments() != 0 &&
        llvm::count_if(term->getSuccessors(), [&](Block *successor) {
          return successor == &block || successor == dest;
        }) > 1)
      return false;
  }

  for (Block *pred : preds) {
    Operation *term = pred->getTerminator();
    for (unsigned i = 0, e = term->getNumSuccessors(); i != e; ++i) {
      if (term->getSuccessor(i) != &block)
        continue;
      if (auto iface = dyn_cast<BranchOpInterface>(term))
        iface.getSuccessorOperands(i).getMutableForwardedOperands().assign(
            forward.getDestOperands());
      term->setSuccessor(dest, i);
    }
  }
  forward.erase();
  reached.erase(&block);
  block.erase();
  return true;
}

/// Merges and bypasses blocks that the entry block reaches; the blocks no
/// edge reaches stay as they are.
bool simplifyBlocks(Region &body, BlockSet &reached, const BlockSet &headers,
                    bool throughNormalEdges) {
  bool changed = false;
  bool again = true;
  while (again) {
    again = false;
    for (Block &block :
         llvm::make_early_inc_range(llvm::drop_begin(body.getBlocks())))
      if (mergeIntoPredecessor(block, reached) ||
          bypassForwarder(block, reached, headers, throughNormalEdges))
        again = changed = true;
  }
  return changed;
}

struct CIRFlatCFGCleanupPass
    : public impl::CIRFlatCFGCleanupBase<CIRFlatCFGCleanupPass> {
  using CIRFlatCFGCleanupBase::CIRFlatCFGCleanupBase;
  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    // Reads the attributes of the callees, which the cleanup of other
    // functions does not change.
    auto lookup = [&](FlatSymbolRefAttr callee) {
      auto fn = SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(func, callee);
      return fn && cir::functionCannotUnwind(fn);
    };
    cir::FlatCFGCleanupOptions options;
    options.cannotUnwind = lookup;
    if (!cir::cleanupFlatCFG(func, nothrowCalls ? &options : nullptr))
      markAllAnalysesPreserved();
  }
};

} // namespace

bool cir::functionCannotUnwind(cir::FuncOp func) {
  // An alias lowers to an `llvm.mlir.alias` without attributes, so its extra
  // attributes promise nothing about the code it names; LLVM reads no
  // attributes through an alias either.
  if (func.getAliasee())
    return false;
  std::optional<cir::ExtraFuncAttributesAttr> extra = func.getExtraAttrs();
  if (!extra)
    return false;
  DictionaryAttr elements = extra->getElements();
  if (elements.get("nothrow"))
    return true;
  auto effect =
      dyn_cast_or_null<cir::SideEffectAttr>(elements.get("side_effect"));
  return effect && (effect.getValue() == cir::SideEffect::Pure ||
                    effect.getValue() == cir::SideEffect::Const);
}

llvm::DenseSet<StringAttr> cir::functionsThatCannotUnwind(ModuleOp module) {
  llvm::DenseSet<StringAttr> names;
  module.walk([&](cir::FuncOp func) {
    if (functionCannotUnwind(func))
      names.insert(func.getSymNameAttr());
  });
  return names;
}

bool cir::cleanupFlatCFG(cir::FuncOp func,
                         const FlatCFGCleanupOptions *options) {
  if (func.isDeclaration() || func.getBody().empty())
    return false;
  Region &body = func.getBody();
  // Flat code only, with every goto resolved.
  for (Block &block : body)
    if (!terminatorOf(block))
      return false;
  if (func->walk([](cir::GotoOp) { return WalkResult::interrupt(); })
          .wasInterrupted())
    return false;
  bool changed = false;
  if (options && options->cannotUnwind)
    changed |= callsThatCannotUnwind(func, options->cannotUnwind);
  bool callsOnly = options && options->callsOnly;
  if (callsOnly && !changed)
    return false;
  if (!callsOnly)
    changed |= foldConstantBranches(func);
  BlockSet reached = reachableFromEntry(body);
  if (reachedUseNotDominated(func, reached) ||
      !reachedBranchesMatchArguments(func, reached))
    return changed;
  changed |= eraseUnreachableBlocks(body, reached);
  if (callsOnly)
    return changed;
  BlockSet headers = loopHeaders(func, reached);
  changed |= simplifyBlocks(body, reached, headers,
                            /*throughNormalEdges=*/options != nullptr);
  return changed;
}

std::unique_ptr<Pass> mlir::createCIRFlatCFGCleanupPass() {
  return std::make_unique<CIRFlatCFGCleanupPass>();
}
