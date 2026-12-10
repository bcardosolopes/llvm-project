//===- LiveObjectAnalysis.cpp - Live object analysis ---------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "LiveObjectAnalysis.h"
#include "MoveSemanticsUtils.h"
#include "PassDetail.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"

#define DEBUG_TYPE "cir-live-object-analysis"

// Functions surrendered to either budget. Like the CIR
// optimization pass counters this is ALWAYS_ENABLED_STATISTIC, not plain
// STATISTIC, so it keeps counting on the shipping (NDEBUG) toolchain -- a
// bail-out on release is exactly the thing we cannot see any other way, since a
// bailed function reports no error and every consumer silently degrades.
ALWAYS_ENABLED_STATISTIC(
    NumLiveObjectBailedFunctions,
    "live-object-analysis: gave up on a function over budget (op count "
    "or live-set size); queries answer conservatively (counted per "
    "rejected function)");

// Points-to keys the walk of the analyzed op does not reach, and of those the
// keys no walk of the enclosing module reaches either, which seed the solver
// in map order. Both are expected to stay 0; see analyze().
ALWAYS_ENABLED_STATISTIC(
    NumLiveObjectPointersOutsideOp,
    "live-object-analysis: points-to keys outside the analyzed op, seeded in "
    "the enclosing module's IR order");
ALWAYS_ENABLED_STATISTIC(
    NumLiveObjectUnorderedPointers,
    "live-object-analysis: points-to keys outside the module's IR, seeded "
    "in map order");

using namespace cir;
using namespace mlir;

// Off by default: on, leaving a region goes on only with what follows its
// operation. The operation's OUT set also holds the region's own entry, so
// reading it made every scope and cleanup scope a loop: an object used
// anywhere in a scope stayed live to its end. And since nothing re-queues a
// region's exits when that set grows, whether the extra liveness arrived
// depended on the order the solver took its work items in. No real flow goes
// through it: loops come back through their own successor regions, and break
// and continue are handled apart.
static llvm::cl::opt<bool> clPreciseRegionExits(
    "cir-live-object-precise-region-exits", llvm::cl::Hidden,
    llvm::cl::init(false),
    llvm::cl::desc("Live-object analysis: leaving a region goes on only with "
                   "what follows its operation"));

// Testing only: the fixpoint must not depend on the order of the work items.
static llvm::cl::opt<unsigned> clTestShuffleSeed(
    "cir-live-object-test-shuffle-seed", llvm::cl::Hidden, llvm::cl::init(0),
    llvm::cl::desc("Testing only: take the live-object solver's work items in "
                   "a pseudo-random order from this seed"));

// Testing only. LiveObjectAnalysis must not depend on the order the points-to
// map iterates in, and that order follows pointer hashes, which a test cannot
// control. This rebuilds the map with a bucket array grown by the given factor
// before the analysis reads it: the same keys then iterate in a different
// order, so an output that depends on that order changes with the factor.
static llvm::cl::opt<unsigned> clTestRebucketPointsTo(
    "cir-live-object-test-rebucket-points-to", llvm::cl::Hidden,
    llvm::cl::init(0),
    llvm::cl::desc("Testing only: rebuild the points-to map with its bucket "
                   "array grown by this factor before live-object analysis"));

namespace mlir {
#define GEN_PASS_DEF_LIVEOBJECTDIAGNOSTIC
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

struct LiveObjectDiagnosticPass
    : public mlir::impl::LiveObjectDiagnosticBase<LiveObjectDiagnosticPass> {

  bool canScheduleOn(mlir::RegisteredOperationName opInfo) const override {
    return opInfo.hasInterface<mlir::FunctionOpInterface>();
  }

  void runOnOperation() override final;
};

// `getAnalysis` already answers from the cache when there is one -- both it and
// `getCachedAnalysis` read the same map on the same AnalysisManager, and both
// hand back the same object. So this is a plain `getAnalysis`; the
// `getCachedAnalysis(...).value_or(getAnalysis(...))` it replaces looked like a
// cheap path but had to evaluate its argument either way, and so did exactly
// the work it appeared to be avoiding.
LiveObjectAnalysis::LiveObjectAnalysis(mlir::Operation *op,
                                       mlir::AnalysisManager &am)
    : pta(am.getAnalysis<PointsToAnalysis>()) {
  // Analyze the operation.
  analyze(op);
}

LiveObjectAnalysis::LiveObjectAnalysis(mlir::Operation *op,
                                       PointsToAnalysis &pta)
    : pta(pta) {
  analyze(op);
}

LiveObjectAnalysis::LiveObjectAnalysis(mlir::Operation *op,
                                       PointsToAnalysis &pta,
                                       bool ownDtorEndsLife)
    : pta(pta), ownDtorEndsLife(ownDtorEndsLife) {
  analyze(op);
}

// `call` destroys `obj` itself: a destructor taking the object's own alloca
// as `this`. The destructor is the end of the object's life, so it does not
// make the object live before it: whatever state the object is in -- copied
// from or moved from -- the destructor accepts it.
bool LiveObjectAnalysis::isOwnDestructorCall(mlir::OpOperand &use,
                                             mlir::Value obj) {
  auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner());
  if (!call || use.get() != obj || use.getOperandNumber() != 0 ||
      call.getNumOperands() != 1)
    return false;
  auto calleeAttr = call.getCalleeAttr();
  if (!calleeAttr)
    return false;
  auto [it, inserted] = dtorCallees.try_emplace(calleeAttr.getAttr(), false);
  if (inserted) {
    auto func = mlir::SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(
        call, calleeAttr);
    auto sm = func ? func.getCxxSpecialMember() : std::nullopt;
    it->second = sm && mlir::isa<cir::CXXDtorAttr>(*sm);
  }
  return it->second;
}

bool LiveObjectAnalysis::isLastUse(mlir::OpOperand &use) {
  mlir::Value ptr = use.get();
  mlir::Operation *user = use.getOwner();

  // Bailed functions carry no liveness evidence. This early-out is
  // load-bearing, not a fast path: without it the empty live-out set below
  // would read as "no live pointee" and report a last use on no evidence at
  // all -- the permissive answer, and exactly the absence-read-as-benign
  // trap (a surrendered function would report every copy in it converted).
  if (inBailedFunction(user))
    return false;

  // "None of the pointees are live after this use" is not a statement we can
  // make about a set whose members we discarded. A clamped set holds `unknown`,
  // which is never an object in the live-out sets below, so the loop would find
  // no live pointee and report a last use for a pointer the analysis gave up
  // on -- the permissive answer, in the one case built to be conservative.
  if (pta.valSetClamped(ptr))
    return false;

  // No evidence is not the same as "points at nothing". When the points-to
  // analysis surrendered -- on this function, or on the module -- the set
  // below is empty, the loop finds no live pointee, and this reports a LAST
  // USE for a pointer nothing was ever proven about. MoveOpt and
  // DeadMovedFromDtor act on last-use, so that is a miscompile.
  if (!pta.hasEvidenceFor(ptr))
    return false;

  // Analyze the points where this object is live.
  const auto &pointsTo = pta.valPointsTo[ptr];

  // Are all of the pointees dead after this use?
  // getOut() rather than `out[user]`: the subscript inserts on a miss, so a
  // pure query was growing (and potentially rehashing) the map behind any
  // reference a consumer pass was holding.
  const ObjectSet &liveOut = getOut(user);
  for (auto obj : pointsTo)
    if (liveOut.contains(obj))
      return false;

  return true;
}

// These hand out a reference INTO the map, so they must not be able to grow it.
// `in[op]` / `out[op]` insert a default-constructed set when the key is absent,
// and that insert can rehash -- which would invalidate a reference a caller is
// still holding from an earlier getIn()/getOut() call. Looking the key up
// without inserting removes the hazard at the source, and querying an operation
// the analysis never saw is a read, not a reason to mutate the map.
const llvm::SmallSetVector<mlir::Value, 8> &
LiveObjectAnalysis::getIn(mlir::Operation *op) {
  static const ObjectSet empty;
  // Bailed functions answer empty, and that is the conservative direction
  // for every consumer: RefcountOpt rejects when the source is not live
  // (unless its storage-based outlives proof fires, which never consults
  // liveness), and isLastUse has its own early-out because emptiness there
  // would read as a last use.
  if (inBailedFunction(op))
    return empty;
  auto it = in.find(op);
  return it == in.end() ? empty : it->second;
}

const llvm::SmallSetVector<mlir::Value, 8> &
LiveObjectAnalysis::getOut(mlir::Operation *op) {
  static const ObjectSet empty;
  // Same conservative-empty answer as getIn -- see the comment there.
  if (inBailedFunction(op))
    return empty;
  auto it = out.find(op);
  return it == out.end() ? empty : it->second;
}

static bool usesPtr(mlir::OpOperand &use) {
  mlir::Value ptr = use.get();
  mlir::Operation *user = use.getOwner();
  if (mlir::hasEffect<mlir::MemoryEffects::Read>(user, ptr) ||
      mlir::hasEffect<mlir::MemoryEffects::Write>(user, ptr))
    return true;
  else if (auto call = mlir::dyn_cast<cir::CallOp>(user))
    switch (call.getSideEffect()) {
    case cir::SideEffect::All:
    case cir::SideEffect::Pure:
      return true;
    case cir::SideEffect::Const:
      return false;
    }
  else if (mlir::isa<cir::ReturnOp>(user))
    return true;

  return false;
}

void LiveObjectAnalysis::initialize(mlir::Value obj) {
  // The definition of the object kills it.
  auto *def = obj.getDefiningOp();
  if (!def)
    return;
  // Objects in bailed functions are never initialized; escaped() must answer
  // conservatively for them via bailedFunctions -- see inBailedFunction().
  if (inBailedFunction(def))
    return;
  kill[def].insert(obj);
  workset.insert(def);

  // Find all pointers that point to this object.
  for (mlir::Value ptr : pointedBy.lookup(obj)) {
    // Find all uses of this pointer.
    for (auto &use : ptr.getUses()) {
      auto *user = use.getOwner();
      if (ownDtorEndsLife && isOwnDestructorCall(use, obj))
        continue;
      if (usesPtr(use)) {
        // Add the read to the GEN set and enqueue it.
        gen[user].insert(obj);
        workset.insert(user);
      }
    }
  }

  // If the object escapes the function, mark it as live at all exit points.
  if (pta.escaped(obj)) {
    auto funcOp = def->getParentOfType<cir::FuncOp>();
    if (!funcOp)
      return;
    funcOp->walk([&](cir::ReturnOp retOp) {
      out[retOp].insert(obj);
      workset.insert(retOp);
    });
  }
}

static mlir::Operation *getEntryOp(mlir::Block *block) {
  if (!block || block->empty())
    return nullptr;
  mlir::Operation &entryOp = block->front();
  return &entryOp;
}

static mlir::Operation *getEntryOp(mlir::Region *region) {
  if (!region || region->empty())
    return nullptr;
  mlir::Block &entryBlock = region->front();
  return getEntryOp(&entryBlock);
}

// Find the innermost breakable (loop or switch) parent for a break op.
static mlir::Operation *getBreakTarget(cir::BreakOp breakOp) {
  mlir::Operation *parent = breakOp->getParentOp();
  while (parent) {
    if (mlir::isa<cir::LoopOpInterface, cir::SwitchOp>(parent))
      return parent;
    parent = parent->getParentOp();
  }
  return nullptr;
}

// The first operation of the next iteration of `loop`, where a `cir.continue`
// resumes: the step of a for loop, otherwise the condition.
static mlir::Operation *getContinueEntry(cir::LoopOpInterface loop) {
  if (mlir::Region *step = loop.maybeGetStep())
    if (mlir::Operation *entry = getEntryOp(step))
      return entry;
  return getEntryOp(&loop.getCond());
}

void LiveObjectAnalysis::unionExit(ObjectSet &opOut, mlir::Operation *op) {
  if (mlir::Operation *succOp = op->getNextNode()) {
    opOut.set_union(in[succOp]);
    return;
  }
  unionSuccessors(opOut, op->getBlock());
}

// The regions an exception leaving `region` of `parent` enters: the handlers
// of a try, or the cleanup of a cleanup scope. None for any other region.
static void
getUnwindRegions(mlir::Operation *parent, mlir::Region *region,
                 llvm::SmallVectorImpl<mlir::Region *> &unwindRegions) {
  if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent)) {
    if (region == &tryOp.getTryRegion())
      for (mlir::Region &handler : tryOp.getHandlerRegions())
        unwindRegions.push_back(&handler);
    return;
  }
  if (auto cleanupOp = mlir::dyn_cast<cir::CleanupScopeOp>(parent))
    if (region == &cleanupOp.getBody())
      unwindRegions.push_back(&cleanupOp.getCleanup());
}

static bool mayThrow(mlir::Operation *op) {
  if (auto callOp = mlir::dyn_cast<cir::CallOp>(op))
    return !callOp.getNothrow();
  return mlir::isa<cir::TryCallOp, cir::ThrowOp>(op);
}

void LiveObjectAnalysis::unionUnwindSuccessors(ObjectSet &opOut,
                                               mlir::Operation *op) {
  for (mlir::Operation *parent = op->getParentOp(); parent;
       op = parent, parent = parent->getParentOp()) {
    if (mlir::isa<cir::FuncOp, mlir::ModuleOp>(parent))
      return;
    llvm::SmallVector<mlir::Region *, 2> unwindRegions;
    getUnwindRegions(parent, op->getParentRegion(), unwindRegions);
    for (mlir::Region *unwindRegion : unwindRegions)
      if (mlir::Operation *entry = getEntryOp(unwindRegion))
        opOut.set_union(in[entry]);
  }
}

void LiveObjectAnalysis::unionEntries(
    ObjectSet &opOut, mlir::RegionBranchOpInterface regionBranch) {
  // Fetch the successors of this program point.
  llvm::SmallVector<mlir::RegionSuccessor> successors;
  regionBranch.getSuccessorRegions(mlir::RegionBranchPoint::parent(),
                                   successors);

  for (const mlir::RegionSuccessor &succ : successors) {
    // Union with the first op's IN set.
    mlir::Operation *entryOp = getEntryOp(succ.getSuccessor());
    if (!entryOp)
      continue;
    opOut.set_union(in[entryOp]);
  }
}

void LiveObjectAnalysis::unionSuccessors(ObjectSet &opOut,
                                         mlir::Region *region) {
  if (!region)
    return;

  // Get the parent operation of this region..
  mlir::Operation *parentOp = region->getParentOp();

  // If the parent is not a region branch operation, we have no successors to
  // union with.
  auto regionBranch = mlir::dyn_cast<mlir::RegionBranchOpInterface>(parentOp);
  if (!regionBranch)
    return;

  // Fetch the successors of this region.
  llvm::SmallVector<mlir::RegionSuccessor> successors;
  regionBranch.getSuccessorRegions(*region, successors);

  // Handle each region successor.
  for (const mlir::RegionSuccessor &succ : successors) {
    // Leaving the region: union the parent's OUT set, and also read what
    // follows the parent directly. That set is part of the parent's OUT set,
    // but when it grows enqueuePredecessors re-queues the parent's exits,
    // possibly before the parent itself, and an exit that read only the
    // parent's stale OUT set would never see the growth.
    if (succ.isParent()) {
      // A cir.obj.init or cir.obj.destroy runs its body once and stands for
      // the code in it: leaving the body goes on with what follows the
      // operation, as that code does without the operation. Its OUT set
      // holds its body's entry, and reading it would make the body a loop.
      if (!clPreciseRegionExits &&
          !mlir::isa<cir::ObjInitOp, cir::ObjDestroyOp>(parentOp))
        opOut.set_union(out[parentOp]);
      unionExit(opOut, parentOp);
    }

    // Otherwise, union with the first op's IN set, if it exists.
    if (mlir::Operation *succOp = getEntryOp(succ.getSuccessor()))
      opOut.set_union(in[succOp]);
  }

  return;
}

void LiveObjectAnalysis::unionSuccessors(ObjectSet &opOut, mlir::Block *block) {
  if (!block)
    return;

  // If the block has no successors, it terminates the region.
  if (block->hasNoSuccessors()) {
    auto *parent = block->getParent();
    if (!parent)
      return;
    unionSuccessors(opOut, parent);
  }

  // Otherwise, union with the immediate successors of this block.
  for (auto *succBlock : block->getSuccessors()) {
    if (mlir::Operation *succOp = getEntryOp(succBlock))
      opOut.set_union(in[succOp]);
  }
}

void LiveObjectAnalysis::unionSuccessors(ObjectSet &opOut,
                                         mlir::Operation *op) {
  // Skip non-operations.
  if (!op)
    return;

  // Do not propagate past function or module boundaries.
  if (mlir::isa<cir::FuncOp>(op) || mlir::isa<mlir::ModuleOp>(op))
    return;

  // If this is a goto, find and union with the label.
  if (auto gotoOp = mlir::dyn_cast<cir::GotoOp>(op)) {
    mlir::Operation *funcOp = gotoOp->getParentOfType<cir::FuncOp>();
    cir::LabelOp foundLabelOp;
    funcOp->walk([&](cir::LabelOp labelOp) {
      if (labelOp.getLabelAttr() == gotoOp.getLabelAttr())
        foundLabelOp = labelOp;
    });
    if (!foundLabelOp)
      llvm_unreachable("NYI, failed to find label for goto");
    opOut.set_union(in[foundLabelOp]);
    return;
  }

  // `cir.break`, `cir.continue` and `cir.indirect_goto` are not region branch
  // terminators, so the generic region path below finds no successor for them.
  if (auto breakOp = mlir::dyn_cast<cir::BreakOp>(op)) {
    if (mlir::Operation *target = getBreakTarget(breakOp))
      unionExit(opOut, target);
    return;
  }
  if (auto continueOp = mlir::dyn_cast<cir::ContinueOp>(op)) {
    if (auto loop = continueOp->getParentOfType<cir::LoopOpInterface>())
      if (mlir::Operation *entry = getContinueEntry(loop))
        opOut.set_union(in[entry]);
    return;
  }
  if (mlir::isa<cir::IndirectGotoOp>(op)) {
    op->getParentOfType<cir::FuncOp>()->walk(
        [&](cir::LabelOp labelOp) { opOut.set_union(in[labelOp]); });
    return;
  }

  // An op that may throw also reaches the handlers and exception cleanups of
  // every try and cleanup scope around it.
  if (mayThrow(op))
    unionUnwindSuccessors(opOut, op);

  // If the operation is a region branch, or a loop, union with all of its entry
  // operations.
  if (auto regionBranch = mlir::dyn_cast<mlir::RegionBranchOpInterface>(op))
    unionEntries(opOut, regionBranch);

  // If the operation has a successor operation, union with it and return.
  if (mlir::Operation *succOp = op->getNextNode()) {
    opOut.set_union(in[succOp]);
    return;
  }

  // Otherwise, we are the block terminator.
  auto *block = op->getBlock();
  if (!block)
    return;
  unionSuccessors(opOut, block);
}

void LiveObjectAnalysis::enqueueExits(mlir::Region *region) {
  auto *parentOp = region->getParentOp();
  region->walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::ContinueOp, cir::ConditionOp>(op)) {
      if (op->getParentOfType<cir::LoopOpInterface>() == parentOp)
        workset.insert(op);
      return;
    }

    if (mlir::isa<cir::YieldOp>(op)) {
      if (op->getParentOp() == parentOp)
        workset.insert(op);
      return;
    }
  });
}

void LiveObjectAnalysis::enqueuePredecessors(mlir::Region *region) {
  if (!region)
    return;

  auto *parent = region->getParentOp();

  // Do not propagate past function or module boundaries.
  if (!parent || mlir::isa<cir::FuncOp>(parent) ||
      mlir::isa<mlir::ModuleOp>(parent))
    return;

  // Find all predecessors for the given region.
  // FIXME(cir): This could be refactored into a `getPredecessorRegions` method
  // in `cir::LoopOpInterface`.
  if (auto whileLoop = mlir::dyn_cast<cir::WhileOp>(parent)) {
    // :op
    // while(:cond) // preds = { :op, :body }
    // { :body }    // preds = { :cond }
    mlir::Region *cond = &whileLoop.getCond();
    mlir::Region *body = &whileLoop.getBody();
    if (region == cond) {
      enqueueExits(body);
      workset.insert(parent);
    } else if (region == body) {
      enqueueExits(cond);
    }
    return;
  }

  if (auto doWhileLoop = mlir::dyn_cast<cir::DoWhileOp>(parent)) {
    // :op
    // do { :body } // preds = { :op, :cond }
    // while(:cond) // preds = { :body }
    mlir::Region *body = &doWhileLoop.getBody();
    mlir::Region *cond = &doWhileLoop.getCond();
    if (region == body) {
      enqueueExits(cond);
      workset.insert(parent);
    } else if (region == cond) {
      enqueueExits(body);
    }
    return;
  }

  if (auto forLoop = mlir::dyn_cast<cir::ForOp>(parent)) { // :op
    // for (:op ;
    //      :cond ; // preds = { :op, :step }
    //      :step ) // preds = { :body }
    // { :body }    // preds = { :cond }
    mlir::Region *cond = &forLoop.getCond();
    mlir::Region *step = &forLoop.getStep();
    mlir::Region *body = &forLoop.getBody();
    if (region == cond) {
      enqueueExits(step);
      if (!getEntryOp(step))
        enqueueExits(body);
      workset.insert(parent);
    } else if (region == step) {
      enqueueExits(body);
    } else if (region == body) {
      enqueueExits(cond);
    }
    return;
  }

  // An unwind region is entered from every op that may throw in the region it
  // protects.
  for (mlir::Region &protectedRegion : parent->getRegions()) {
    llvm::SmallVector<mlir::Region *, 2> unwindRegions;
    getUnwindRegions(parent, &protectedRegion, unwindRegions);
    if (llvm::is_contained(unwindRegions, region))
      protectedRegion.walk([&](mlir::Operation *op) {
        if (mayThrow(op))
          workset.insert(op);
      });
  }

  // Otherwise, the parent is the only predecessor.
  workset.insert(parent);
}

void LiveObjectAnalysis::enqueuePredecessors(mlir::Block *block) {
  if (!block)
    return;

  // If the block has no predecessors, it is the entry block for the region.
  // Look at the parent region to determine its predecessors.
  if (block->hasNoPredecessors()) {
    enqueuePredecessors(block->getParent());
    return;
  }

  // Otherwise, enqueue the direct block predecessors.
  for (auto *pred : block->getPredecessors()) {
    mlir::Operation *terminator = pred->getTerminator();
    if (!terminator)
      continue;
    workset.insert(terminator);
  }
}

void LiveObjectAnalysis::enqueueExits(mlir::Operation *op) {

  // If the previous operation is a loop, find all cir.break and cir.condition
  // operations for the loop.
  if (auto loopOp = mlir::dyn_cast<cir::LoopOpInterface>(op)) {
    loopOp->walk([&](mlir::Operation *op) {
      // Enqueue break operations whose target is this loop.
      if (auto breakOp = mlir::dyn_cast<cir::BreakOp>(op)) {
        auto breakTarget = getBreakTarget(breakOp);
        if (breakTarget == loopOp)
          workset.insert(op);
        return;
      }

      // Enqueue condition operations whose innermost parent loop is this
      // loop.
      if (mlir::isa<cir::ConditionOp>(op)) {
        auto innerLoopOp = op->getParentOfType<cir::LoopOpInterface>();
        if (innerLoopOp == loopOp)
          workset.insert(op);
        return;
      }
    });
    return;
  }

  // If the previous operation is a switch, find its cir.break operations.
  if (auto switchOp = mlir::dyn_cast<cir::SwitchOp>(op)) {
    switchOp->walk([&](mlir::Operation *exit) {
      // Enqueue break operations whose target is this switch, and the yields
      // that end its body.
      if (auto breakOp = mlir::dyn_cast<cir::BreakOp>(exit)) {
        if (getBreakTarget(breakOp) == switchOp)
          workset.insert(breakOp);
      } else if (mlir::isa<cir::YieldOp>(exit) &&
                 exit->getParentOp() == switchOp) {
        workset.insert(exit);
      }
    });
    return;
  }

  // Enqueue all immediate yield ops.
  op->walk([&](cir::YieldOp yieldOp) {
    if (yieldOp->getParentOp() == op)
      workset.insert(yieldOp);
  });
}

void LiveObjectAnalysis::enqueuePredecessors(mlir::Operation *op) {
  if (!op)
    return;

  // Do not propagate past function or module boundaries.
  if (mlir::isa<cir::FuncOp>(op) || mlir::isa<mlir::ModuleOp>(op))
    return;

  // If the operation is a label, find all gotos that target it.
  if (auto labelOp = mlir::dyn_cast<cir::LabelOp>(op)) {
    // Find all gotos that target this label.
    mlir::StringAttr label = labelOp.getLabelAttr();
    cir::FuncOp func = labelOp->getParentOfType<cir::FuncOp>();
    func->walk([&](cir::GotoOp gotoOp) {
      if (gotoOp.getLabelAttr() == label)
        workset.insert(gotoOp);
    });
    func->walk(
        [&](cir::IndirectGotoOp indirectOp) { workset.insert(indirectOp); });

    // We may fall-through to the label, so don't return early.
  }

  // Get the previous operation in the block, if it exists.
  auto *prevOp = op->getPrevNode();

  // If the previous operation does not exist, get the predecessor of its
  // block.
  if (!prevOp) {
    // Otherwise, enqueue the block's predecessors.
    enqueuePredecessors(op->getBlock());
    return;
  }

  // If the previous operation is a region branch, enqueue all of its exit
  // operations.
  if (mlir::isa<mlir::RegionBranchOpInterface>(prevOp))
    enqueueExits(prevOp);

  // Enqueue the previous operation.
  workset.insert(prevOp);
}

// Union src into dst, skipping members of skip (which may be null), and
// report whether dst grew. compute() uses this for exact change detection
// instead of the copy-and-compare idiom: three full-set copies plus a full
// compare per worklist visit made the fixpoint quadratic in live-set size
// (10GB peak on a 400-copy function, all in set_union plus operator=).
// Skipping kill members during the unions subsumes the old subtract: IN sets
// only grow across visits and kill[op] is constant, so the skipped form
// reaches exactly the same set while keeping the change flag exact (a killed
// value re-added and removed within one visit is not a change).
static bool unionIntoSkipping(ObjectSet &dst, const ObjectSet &src,
                              const ObjectSet *skip) {
  bool changed = false;
  for (mlir::Value v : src) {
    if (skip && skip->contains(v))
      continue;
    changed |= dst.insert(v);
  }
  return changed;
}

void LiveObjectAnalysis::compute() {
  // Iterate until we've exhausted the workset.
  while (!workset.empty()) {
    mlir::Operation *op = workset.back();
    if (clTestShuffleSeed) {
      shuffleState =
          shuffleState * 6364136223846793005ULL + 1442695040888963407ULL;
      op = workset[(shuffleState >> 33) % workset.size()];
      workset.remove(op);
    } else {
      workset.pop_back();
    }

    // Bailed functions' ops should never be enqueued (their objects are
    // never initialized), but predecessors of a bailed op would be: skip
    // defensively so a mid-compute trip never processes a dead function.
    if (inBailedFunction(op))
      continue;

    // Skip operations at or above function boundaries (e.g. cir.func,
    // cir.global, builtin.module) — the analysis is intra-procedural.
    if (mlir::isa<cir::FuncOp>(op) || mlir::isa<mlir::ModuleOp>(op))
      continue;
    if (!op->getBlock())
      continue;

    // Populate the OUT set with the IN set of each successor, unioning in
    // place. This used to copy out[op] out, union into the copy, and copy
    // back -- and it did the same copy-and-compare dance for IN below -- which
    // made every worklist visit cost three full-set copies plus a full
    // compare, i.e. quadratic in live-set size. Holding a reference into the
    // map is safe now: `in`/`out` are reserved for every op up front in
    // analyze(), so no union below can rehash (every key ever inserted is an
    // op within the analyzed op, each at most once). The old comment's
    // use-after-free needed a rehash mid-union; the reserve rules that out by
    // construction rather than by copying around it.
    ObjectSet &opOut = out[op];
    unionSuccessors(opOut, op);

    // OUT = (IN + GEN) \ KILL, with exact change detection from the
    // insert flags instead of copy-and-compare (see above).
    ObjectSet &opIn = in[op];
    const ObjectSet *killSet = kill.contains(op) ? &kill[op] : nullptr;
    bool changed = unionIntoSkipping(opIn, opOut, killSet);
    if (gen.contains(op))
      changed |= unionIntoSkipping(opIn, gen[op], killSet);

    // No explicit KILL subtract: kill members are skipped during the unions
    // (IN sets only grow across visits and kill[op] is constant, so the
    // skipped form reaches exactly the same set as subtract-after-union).
    // Live-set tripwire: a dense-but-small function the op-count pre-check
    // passed can still blow the quadratic term, so surrender the function
    // instead of paying it. Partial sets stay in the maps but no query
    // observes them (getIn/getOut/isLastUse all check the bail set first).
    if (opIn.size() > MaxLiveSetSize || opOut.size() > MaxLiveSetSize) {
      if (auto func = op->getParentOfType<cir::FuncOp>())
        if (bailedFunctions.insert(func.getOperation()).second)
          ++NumLiveObjectBailedFunctions;
      continue;
    }
    // If the IN set didn't change, we're done with this operation.
    if (!changed)
      continue;

    // Otherwise, enqueue the predecessors.
    enqueuePredecessors(op);
  }
}

// True when `op` sits inside a function the per-function budget rejected.
bool LiveObjectAnalysis::inBailedFunction(mlir::Operation *op) const {
  if (bailedFunctions.empty())
    return false;
  for (mlir::Operation *cur = op; cur; cur = cur->getParentOp())
    if (mlir::isa<cir::FuncOp>(cur))
      return bailedFunctions.contains(cur);
  return false;
}

void LiveObjectAnalysis::rejectOversizedFunctions(mlir::Operation *op) {
  op->walk([&](cir::FuncOp func) {
    unsigned count = 0;
    func->walk([&](mlir::Operation *o) {
      if (!cir::isObjectOpOverhead(o) && ++count > MaxFunctionOperations)
        return mlir::WalkResult::interrupt();
      return mlir::WalkResult::advance();
    });
    if (count > MaxFunctionOperations)
      if (bailedFunctions.insert(func.getOperation()).second)
        ++NumLiveObjectBailedFunctions;
  });
}

void LiveObjectAnalysis::analyze(mlir::Operation *op) {
  shuffleState = clTestShuffleSeed;
  if (unsigned factor = clTestRebucketPointsTo) {
    decltype(pta.valPointsTo) rebucketed;
    rebucketed.reserve((pta.valPointsTo.size() + 1) * factor);
    for (const auto &entry : pta.valPointsTo)
      rebucketed.try_emplace(entry.first, entry.second);
    pta.valPointsTo = std::move(rebucketed);
  }

  // Reject oversized functions before doing any work for them.
  rejectOversizedFunctions(op);

  // Reserve the IN/OUT maps for every op up front: compute() unions in place
  // while holding references into them, and must never trigger a rehash.
  // Every key ever inserted is an op within the analyzed op, each at most
  // once, so the walk count is an exact bound.
  unsigned numOps = 0;
  op->walk([&](mlir::Operation *) { ++numOps; });
  in.reserve(numOps);
  out.reserve(numOps);

  // Invert valPointsTo once. initialize() needs the pointers that reach one
  // object, and the forward map only answers the opposite question, so it used
  // to scan every entry of valPointsTo per allocation -- O(allocations x
  // pointers) membership tests over the whole module. The null/unknown pointer
  // is dropped here because it has no uses to iterate.
  //
  // The pointers are visited in IR order, not in valPointsTo's: the map
  // iterates in the order of its keys' addresses, which changes with the heap
  // layout, and initialize() seeds the workset in pointedBy's order. The
  // solver does not reach the same answer from every seeding order, so the
  // map's order made the result, and the code MoveOpt emits, vary between
  // runs on the same input.
  llvm::DenseSet<mlir::Value> inverted;
  auto invert = [&](mlir::Value ptr) {
    auto it = pta.valPointsTo.find(ptr);
    if (!ptr || it == pta.valPointsTo.end() || !inverted.insert(ptr).second)
      return;
    for (mlir::Value obj : it->second)
      pointedBy[obj].push_back(ptr);
  };
  auto invertInIROrder = [&](mlir::Operation *root) {
    root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *o) {
      for (mlir::Region &region : o->getRegions())
        for (mlir::Block &block : region)
          for (mlir::BlockArgument arg : block.getArguments())
            invert(arg);
      for (mlir::Value res : o->getResults())
        invert(res);
    });
  };
  invertInIROrder(op);
  // The points-to analysis covers the same op, so the walk should reach every
  // key. A key it misses is still inverted, so no pointer is lost: first in
  // the IR order of the enclosing module, and only a key outside that in the
  // map's order, which the counter reports.
  unsigned numKeys = 0;
  for (const auto &entry : pta.valPointsTo)
    numKeys += entry.first ? 1 : 0;
  if (inverted.size() < numKeys) {
    NumLiveObjectPointersOutsideOp += numKeys - inverted.size();
    if (auto module = op->getParentOfType<mlir::ModuleOp>())
      invertInIROrder(module);
    for (const auto &entry : pta.valPointsTo) {
      if (!entry.first || inverted.contains(entry.first))
        continue;
      ++NumLiveObjectUnorderedPointers;
      invert(entry.first);
    }
  }

  // Populate the GEN and KILL sets with all allocations.
  op->walk([&](mlir::MemoryEffectOpInterface effect) {
    for (auto res : effect->getResults())
      if (mlir::hasEffect<mlir::MemoryEffects::Allocate>(effect, res))
        initialize(res);
  });

  // Compute the live-in and live-out sets.
  compute();
}

static void dump(LiveObjectAnalysis &liveObjects, mlir::Operation *op) {

  // Compute the difference between the in and out sets.
  const auto &in = liveObjects.getIn(op);
  const auto &out = liveObjects.getOut(op);

  auto diff = in;
  diff.set_subtract(out);

  // Emit a remark for each object where this is their last use.
  for (mlir::Value obj : diff) {
    // Fetch the allocation name, if it exists.
    auto *defOp = obj.getDefiningOp();
    if (!defOp)
      continue;
    auto alloca = dyn_cast<cir::AllocaOp>(defOp);
    if (!alloca || alloca.getName().empty())
      continue;
    op->emitRemark("last use of ") << alloca.getName();
  }
}

void LiveObjectDiagnosticPass::runOnOperation() {
  LiveObjectAnalysis &liveObjects = getAnalysis<LiveObjectAnalysis>();
  getOperation()->walk([&](mlir::Operation *op) { dump(liveObjects, op); });
}

std::unique_ptr<mlir::Pass> mlir::createLiveObjectDiagnosticPass() {
  return std::make_unique<LiveObjectDiagnosticPass>();
}

void cir::collectLiveObjectAnalysisAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-live-object-analysis";
  // An analysis transforms nothing, so `applied` stays 0. The single bucket
  // is a health counter for the shared liveness analysis rather than a
  // per-site reject of a transform, which is why it is reported under its
  // own "pass" name instead of being folded into the two consumers' tallies.
  // Per-function surrenders are counted, not remarked: a remark per TU per
  // consumer would restate what the downstream per-site rejects already say
  // at each site in the surrendered function.
  agg.applied = 0;
  cir::addOptReject(agg, NumLiveObjectBailedFunctions,
                    cir::OptRejectReason::LiveObjectBudgetExceeded);
  out.push_back(std::move(agg));
}
