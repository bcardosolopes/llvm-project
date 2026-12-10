//===- PointsToAnalysis.cpp - Points-to analysis for CIR -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include <algorithm>
#include <vector>

#include "MoveSemanticsUtils.h"
#include "PassDetail.h"
#include "PointsToAnalysis.h"
#include "mlir/IR/SymbolTable.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Dialect/Transforms/OptKnobs.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"

#define DEBUG_TYPE "cir-points-to-analysis"

// Opt-in precision for two operations that, modelled as generic memory ops,
// mark every object they touch escaped. Both default off; without them the
// analysis is unchanged.
//
// -cir-pta-model-memset: `cir.libc.memset` writes a byte pattern, never a
// pointer value with provenance, and does not capture its destination. With
// -ftrivial-auto-var-init=zero every local starts with one, so the generic
// handling (which stores every operand through every other) put every local
// with an address-taken initialization in the escape set.
//
// -cir-pta-dtor-this-no-escape: a destructor call does not capture `this`.
// After the call the object's lifetime has ended, so a copy of `this` the
// destructor kept could not be used without undefined behavior. What the
// object owns does escape (the destructor hands it to free, to release, or to
// anything else), and the destructor may write anything into the object and
// into what it owns.
static llvm::cl::opt<bool> ClPTAModelMemset(
    "cir-pta-model-memset", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("CIR points-to: cir.libc.memset does not make its "
                   "destination escape"));
static llvm::cl::opt<bool> ClPTADtorThisNoEscape(
    "cir-pta-dtor-this-no-escape", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("CIR points-to: a destructor call does not make `this` "
                   "escape (its pointees still do)"));

// The three budgets the analysis can exceed, one counter each. Like the CIR
// optimization pass counters these are ALWAYS_ENABLED_STATISTIC, not plain
// STATISTIC, so they keep counting on the shipping (NDEBUG) toolchain -- a
// budget failure on release is exactly the thing we cannot see any other way,
// since a bailed-out analysis reports no error and every consumer silently
// degrades.
//
// Note these count ANALYSIS CONSTRUCTIONS, not modules: the pass manager does
// not preserve analyses across passes, so a module compiled with N points-to
// consumers builds the analysis N times and a bail-out is counted N times.
ALWAYS_ENABLED_STATISTIC(
    NumPTABailOutFunctionOperations,
    "points-to: gave up on a function that exceeded MaxFunctionOperations, so "
    "its objects were marked escaped (counted per rejected function; the rest "
    "of the module is still analyzed unless EVERY function was rejected)");
ALWAYS_ENABLED_STATISTIC(
    NumPTABailOutSolverIterations,
    "points-to: bailed out — the solver exceeded its iteration budget, so "
    "every object was marked escaped");
ALWAYS_ENABLED_STATISTIC(
    NumPTABailOutFunctionSolverWork,
    "points-to: gave up on one function whose solve exceeded its work budget "
    "under PerFunction, so its objects were marked escaped (the rest of the "
    "module keeps its analysis)");
ALWAYS_ENABLED_STATISTIC(
    NumPTASolverWorksetSeeds,
    "points-to: values seeded into the solver workset (the quantity the "
    "iteration budget has to scale with)");
ALWAYS_ENABLED_STATISTIC(
    NumPTAPointsToSetClamped,
    "points-to: a points-to set exceeded MaxPointsToSetSize and was collapsed "
    "to `unknown`, with its members moved to the escape set");

namespace mlir {
#define GEN_PASS_DEF_POINTSTODIAGNOSTIC
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

struct PointsToDiagnosticPass
    : public mlir::impl::PointsToDiagnosticBase<PointsToDiagnosticPass> {
  void runOnOperation() override final;
};

PointsToAnalysis::PointsToAnalysis(mlir::Operation *op)
    : op(op), modelMemset(ClPTAModelMemset),
      dtorThisNoEscape(ClPTADtorThisNoEscape) {
  applyKnobs();
  runOnOperation();
}

PointsToAnalysis::PointsToAnalysis(mlir::Operation *op,
                                   mlir::SymbolTable &moduleSymbols)
    : op(op), sharedSymTable(&moduleSymbols), modelMemset(ClPTAModelMemset),
      dtorThisNoEscape(ClPTADtorThisNoEscape) {
  applyKnobs();
  runOnOperation();
}

PointsToAnalysis::PointsToAnalysis(mlir::Operation *op,
                                   mlir::SymbolTable *moduleSymbols,
                                   Precision precision)
    : op(op), sharedSymTable(moduleSymbols),
      modelMemset(ClPTAModelMemset || precision.modelMemset),
      dtorThisNoEscape(ClPTADtorThisNoEscape || precision.dtorThisNoEscape) {
  applyKnobs();
  runOnOperation();
}

PointsToAnalysis::PointsToAnalysis(
    mlir::Operation *op, mlir::SymbolTable *moduleSymbols, Precision precision,
    llvm::function_ref<bool(mlir::Operation *, unsigned)> argNotCaptured)
    : op(op), sharedSymTable(moduleSymbols),
      modelMemset(ClPTAModelMemset || precision.modelMemset),
      dtorThisNoEscape(ClPTADtorThisNoEscape || precision.dtorThisNoEscape),
      argNotCaptured(argNotCaptured) {
  applyKnobs();
  runOnOperation();
  // The callback refers to the caller's state; nothing after construction
  // may call it.
  this->argNotCaptured = nullptr;
}

// Reads `cir.opt_knobs` off the module. Absent attribute => every budget keeps
// its Default* value, so an ordinary compilation is unaffected.
void PointsToAnalysis::applyKnobs() {
  OptKnobs knobs = OptKnobs::fromModule(op);
  if (knobs.empty())
    return;

  constexpr llvm::StringLiteral P = "cir-points-to-analysis";
  MinSolverWork = knobs.get(P, "MinSolverWork");
  SolverWorkPerValue = knobs.get(P, "SolverWorkPerValue");
  MaxSolverWorkAbsolute = knobs.get(P, "MaxSolverWorkAbsolute");
  MaxPointsToSetSize = knobs.get(P, "MaxPointsToSetSize");
  MaxFunctionOperations = knobs.get(P, "MaxFunctionOperations");
  MaxModuleOperations = knobs.get(P, "MaxModuleOperations");
  PerFunction = knobs.get(P, "PerFunction");
}

bool PointsToAnalysis::solvesPerFunction(mlir::Operation *op) {
  OptKnobs knobs = OptKnobs::fromModule(op);
  return !knobs.empty() && knobs.get("cir-points-to-analysis", "PerFunction");
}

void PointsToAnalysis::runOnOperation() {
  // Build a symbol table for O(1) lookups, unless the caller lent one.
  if (sharedSymTable) {
    // Nothing to build.
  } else if (auto moduleOp = mlir::dyn_cast<mlir::ModuleOp>(op)) {
    symTable.emplace(moduleOp);
  } else if (auto moduleOp = op->getParentOfType<mlir::ModuleOp>()) {
    symTable.emplace(moduleOp);
  }

  if (PerFunction && mlir::isa<mlir::ModuleOp>(op)) {
    runPerFunction();
    return;
  }

  // Check function complexity limit before analyzing.
  //
  // The budget is per function, so giving up is per function too. It used to be
  // all-or-nothing: one oversized function set bailedOut for the whole module,
  // escaped() then answered "yes" for every object in the TU, and all five
  // consumer passes lost every other function in the file along with the one
  // that was actually too big. Analyze what fits; surrender only what does not.
  if (exceedsComplexityLimit(op)) {
    bailedOut = true;
    ++NumPTABailOutFunctionOperations;
    // Initialize unknown and mark everything as escaped.
    valPointsTo[unknown()].insert(unknown());
    markAllEscaped();
    return;
  }

  // Initialize the unknown mlir::Value/slot.
  valPointsTo[unknown()].insert(unknown());
  valPointsTo[unknown()].insert(unknown());

  // Initialize the points to problem, skipping the interior of any function
  // that blew the per-function budget. Its objects are never initialized, so
  // they never enter valPointsTo and the solver never reasons about them;
  // escaped() answers conservatively for them via bailedFunctions.
  op->walk([&](mlir::Operation *nested) {
    if (!inBailedFunction(nested))
      initialize(nested);
  });

  // Solve the points to problem
  solve();
  if (bailedOut) {
    ++NumPTABailOutSolverIterations;
    markAllEscaped();
  }
}

// Solve every function as its own problem and merge the answers.
//
// The analysis is intraprocedural: a call makes its arguments escape and its
// callee's body is never read, so values of two functions only ever meet in
// `unknown`. Sharing that one node is what makes a single module-wide problem
// scale badly. Every load through an unknown pointer receives the whole escape
// set -- the escaped objects of EVERY function -- and every call's closure
// saturation drags it in again, so sets clamp sooner and solve work grows with
// the module rather than with the function. On a per-TU module that is
// tolerable; on a whole-library module from cir-link (libmantlemerged: 381
// TUs, 4.75M ops) the default budgets bail on the module and lifted budgets
// did not finish in 40 minutes.
//
// Solving one function at a time gives each function the answer it would get
// in a module holding only itself, which is exactly the situation a per-TU
// compile puts it in whenever its callers and callees live in other TUs, so
// this mode is as sound as the per-TU analysis already is. What it drops are
// foreign objects in a function's sets, which no query about that function's
// own objects can observe beyond the `unknown` the set holds anyway.
//
// The solver budget and its bail-out are per function too: a function that
// exhausts its budget joins `bailedFunctions`, which escaped() and
// hasEvidenceFor() already answer conservatively for, and the rest of the
// module keeps its analysis. MaxModuleOperations is not consulted; the cost
// here is a sum of per-function solves, linear in the module.
void PointsToAnalysis::runPerFunction() {
  llvm::DenseMap<mlir::Value, PointsToSet> allVal, allMem;
  llvm::DenseSet<mlir::Value> allValClamped, allMemClamped;
  allVal[unknown()].insert(unknown());
  allMem[unknown()];

  // Solve one unit -- a function, or the operations outside every function --
  // in fresh state, then fold its answers into the module-wide maps. Keys
  // never collide across units except at `unknown`, which is the null Value
  // (see unknown()) and so takes the `!key` branches below: its memory slot,
  // the escape set, is unioned across units, and its value slot is the
  // constant {unknown} -- seeded here and in `allVal`, and never grown, since
  // every value the handlers union into is an op result or block argument.
  auto solveUnit = [&](llvm::function_ref<void()> init) {
    valPointsTo.clear();
    memPointsTo.clear();
    valClamped.clear();
    memClamped.clear();
    workset.clear();
    bailedOut = false;
    valPointsTo[unknown()].insert(unknown());
    init();
    solve();
    if (bailedOut)
      return false;
    for (auto &[key, set] : valPointsTo)
      if (key)
        allVal[key] = std::move(set);
    for (auto &[key, set] : memPointsTo) {
      if (key)
        allMem[key] = std::move(set);
      else
        allMem[unknown()].set_union(set);
    }
    allValClamped.insert(valClamped.begin(), valClamped.end());
    allMemClamped.insert(memClamped.begin(), memClamped.end());
    return true;
  };

  bailedFunctions.clear();
  llvm::SmallVector<mlir::Operation *> residual;
  for (mlir::Operation &nested : op->getRegion(0).front()) {
    auto func = mlir::dyn_cast<cir::FuncOp>(nested);
    if (!func) {
      residual.push_back(&nested);
      continue;
    }
    if (func.isDeclaration())
      continue;

    unsigned count = 0;
    func->walk([&](mlir::Operation *o) {
      if (!cir::isObjectOpOverhead(o))
        ++count;
    });
    if (count > MaxFunctionOperations) {
      bailedFunctions.insert(func.getOperation());
      ++NumPTABailOutFunctionOperations;
      continue;
    }

    if (!solveUnit(
            [&] { func->walk([&](mlir::Operation *o) { initialize(o); }); })) {
      ++NumPTABailOutFunctionSolverWork;
      bailedFunctions.insert(func.getOperation());
    }
  }

  bool residualBailed = !solveUnit([&] {
    for (mlir::Operation *nested : residual)
      nested->walk([&](mlir::Operation *o) { initialize(o); });
  });

  valPointsTo = std::move(allVal);
  memPointsTo = std::move(allMem);
  valClamped = std::move(allValClamped);
  memClamped = std::move(allMemClamped);
  workset.clear();

  // Operations outside every function have no function to own their bail-out,
  // but they are a unit like any other: values never cross from them into a
  // function except through memory, which every function already treats as
  // unknown. So their surrender is recorded for exactly their values, which
  // escaped() and hasEvidenceFor() answer conservatively for, and the
  // functions keep their analyses.
  residualBailedOut = residualBailed;
  if (residualBailedOut)
    ++NumPTABailOutSolverIterations;
  bailedOut = false;
}

// True when `op` sits inside a function the per-function budget rejected.
bool PointsToAnalysis::inBailedFunction(mlir::Operation *op) const {
  if (bailedFunctions.empty())
    return false;
  for (mlir::Operation *cur = op; cur; cur = cur->getParentOp())
    if (auto func = mlir::dyn_cast<cir::FuncOp>(cur))
      return bailedFunctions.contains(func.getOperation());
  return false;
}

// The enclosing function of the value `obj` denotes, or null.
static mlir::Operation *enclosingFunctionOf(mlir::Value obj) {
  mlir::Operation *op = obj.getDefiningOp();
  if (!op) {
    // A block argument (function parameter) has no defining op.
    if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(obj))
      op = arg.getOwner()->getParentOp();
  }
  for (mlir::Operation *cur = op; cur; cur = cur->getParentOp())
    if (mlir::isa<cir::FuncOp>(cur))
      return cur;
  return nullptr;
}

// Unknown pointer is represented by the NULL value.
mlir::Value PointsToAnalysis::unknown() { return {}; }

bool PointsToAnalysis::escaped(mlir::Value obj) {
  // A bail-out means the solver never produced evidence about `obj`, so the
  // only answer that cannot be wrong is "it escaped".
  //
  // markAllEscaped() is meant to supply that, and on the solver-iteration path
  // it does. On the complexity path it cannot: runOnOperation() calls it before
  // initialize() has walked anything, so valPointsTo holds only the unknown
  // slot, the loop marks exactly that, and every real object then comes back
  // non-escaped. The path that exists to be conservative was returning the
  // permissive answer for everything it gave up on.
  if (bailedOut)
    return true;
  // Same reasoning, one function at a time: an object defined inside a function
  // the budget rejected was never initialized, so there is no evidence about it
  // and "escaped" is the only answer that cannot be wrong. Without this the
  // per-function skip above would be unsound -- an un-analyzed object would
  // come back non-escaped, which is the permissive answer.
  if (!bailedFunctions.empty())
    if (mlir::Operation *func = enclosingFunctionOf(obj))
      if (bailedFunctions.contains(func))
        return true;
  // Likewise for an object outside every function when that unit gave up.
  if (residualBailedOut && !enclosingFunctionOf(obj))
    return true;
  return memPointsTo[unknown()].contains(obj);
}

bool PointsToAnalysis::hasEvidenceFor(mlir::Value val) {
  // Nothing was analyzed at all.
  if (bailedOut)
    return false;

  // `unknown` is the summary node, not a value a consumer reasons about.
  if (!val)
    return false;

  // Defined inside a function the per-function budget rejected: its objects
  // were never initialized, so the solver never saw them. escaped() already
  // answers conservatively for exactly this case.
  if (!bailedFunctions.empty())
    if (mlir::Operation *func = enclosingFunctionOf(val))
      if (bailedFunctions.contains(func))
        return false;
  if (residualBailedOut && !enclosingFunctionOf(val))
    return false;

  // No entry, or an entry a consumer's own `operator[]` inserted. Either way
  // the solver never put anything there.
  auto it = valPointsTo.find(val);
  return it != valPointsTo.end() && !it->second.empty();
}

void PointsToAnalysis::initialize(mlir::Operation *op) {
  // TODO: Update this to use mlir::MemorySlot and MemorySlotOpInterface.

  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op)) {
    auto ptr = alloca.getResult();
    // The result of the alloca points to the object allocated by the operation,
    // we represent these with the same mlir::Value.
    valPointsTo[ptr].insert(ptr);
    workset.insert(ptr);
    return;
  }

  if (auto global = mlir::dyn_cast<cir::GetGlobalOp>(op)) {
    auto ptr = global.getResult();
    // Overly conservative, we don't known anything about global state.
    valPointsTo[ptr].insert(unknown());
    memPointsTo[ptr].insert(unknown());
    workset.insert(ptr);
    return;
  }

  if (auto funcOp = mlir::dyn_cast<cir::FuncOp>(op)) {
    // Create memory locations for each argument.
    // NOTE: We will be conservative here and assume that any argument can
    // smuggle out a pointer.
    auto *body = funcOp.getCallableRegion();
    if (!body)
      return;

    for (auto arg : body->getArguments()) {
      valPointsTo[arg].insert(
          unknown()); // overly conservative! could check for restrict
      memPointsTo[arg].insert(unknown());
      workset.insert(arg);
    }

    return;
  }

  if (auto effect = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
    for (mlir::Value res : effect->getResults()) {
      if (mlir::hasEffect<mlir::MemoryEffects::Allocate>(op, res)) {
        valPointsTo[res].insert(res);
        // TODO: should we initialize the memory pointed to? e.g., for a
        // realloc?
        workset.insert(res);
      }
    }
    return;
  }
}

// MaxFunctionOperations is a PER-FUNCTION budget, and this is the only place
// that decides whether it was exceeded.
//
// It used to be compared against a walk of the whole analyzed operation. The
// consumer passes are op-agnostic and anchored at module scope, so "the whole
// analyzed operation" is the entire translation unit, and the budget therefore
// tripped on the module total. A TU made of many moderate functions blew it
// while no single function came anywhere near: an app scan found one
// generated file (78 functions, largest 609 lines) doing exactly that, and
// because the bail-out is module-wide it marked every object escaped for all
// five consumer passes at once -- 7,121 rejects per pass, 35,605 sites, 12.5%
// of the whole addressable pile, from one file.
//
// So: measure the worst single function, which is what the budget is named for
// and what bounds precision loss. Keep a separate, generous module ceiling so a
// genuinely pathological TU still short-circuits before the constraint graph is
// built -- the per-function limit cannot bound total work when the function
// count is what is large.
//
// Relaxing the pre-check is safe against runaway solve time because it is not
// the only guard: MaxSolverIterations still caps the fixpoint and
// MaxPointsToSetSize still clamps individual sets, both of which bail the same
// conservative way.
bool PointsToAnalysis::exceedsComplexityLimit(mlir::Operation *op) {
  unsigned moduleCount = 0;
  unsigned functionCount = 0;

  bailedFunctions.clear();
  op->walk([&](mlir::Operation *nested) {
    if (!cir::isObjectOpOverhead(nested))
      ++moduleCount;
    auto func = mlir::dyn_cast<cir::FuncOp>(nested);
    if (!func)
      return;
    ++functionCount;
    unsigned count = 0;
    func->walk([&](mlir::Operation *o) {
      if (!cir::isObjectOpOverhead(o))
        ++count;
    });
    if (count > MaxFunctionOperations)
      bailedFunctions.insert(func.getOperation());
  });

  // A pathological module short-circuits wholesale: the per-function limit
  // cannot bound total work when the function COUNT is what is large.
  if (moduleCount > MaxModuleOperations) {
    bailedFunctions.clear();
    return true;
  }

  // No functions at all (the analysis was anchored directly on one, or the
  // module is empty), so the walked total IS the function total.
  if (functionCount == 0)
    return moduleCount > MaxFunctionOperations;

  // Every function over budget is the module-wide case by another name; take
  // the cheap path and skip building the constraint graph at all.
  if (bailedFunctions.size() == functionCount) {
    bailedFunctions.clear();
    return true;
  }

  // Partial surrender. Counted per rejected function -- the statistic measures
  // how much precision was given up, and "one function of eighty" and "seventy
  // of eighty" are not the same event.
  NumPTABailOutFunctionOperations += bailedFunctions.size();
  return false;
}

void PointsToAnalysis::markAllEscaped() {
  for (auto &[val, set] : valPointsTo) {
    for (auto obj : set)
      memPointsTo[unknown()].insert(obj);
  }
}

// Record every member of `objs` as escaped.
//
// Clamping throws away the identity of everything that was in the set, and both
// consumers of that identity answer permissively when it is missing: escaped()
// looks an object up in memPointsTo[unknown()], and LiveObjectAnalysis scans
// valPointsTo for the pointers that reach an object in order to build its live
// range. An object dropped by a clamp is invisible to both, so it would come
// back "local" and its live range would be computed from a subset of its uses.
// Moving the members into the escape set on the way out is what keeps the clamp
// conservative rather than merely cheap.
void PointsToAnalysis::escapeAll(const PointsToSet &objs) {
  for (mlir::Value obj : objs)
    memPointsTo[unknown()].insert(obj);
}

void PointsToAnalysis::clampPointsToSet(PointsToSet &set) {
  if (set.size() > MaxPointsToSetSize) {
    set.clear();
    set.insert(unknown());
  }
}

// The clamp used to be applied in solve() at pop time and nowhere else, which
// made it useless: nothing recorded that a set had been collapsed, so the very
// next handler unioned every pointee straight back in and the set oscillated
// between clamped and full until MaxSolverIterations ran out. A slot with one
// pointee too many therefore cost all 10000 iterations, ended with the
// oversized set anyway, and bailed out -- the budget that exists to contain the
// cost was what guaranteed the analysis paid it in full and then threw the
// result away.
//
// Applying the clamp here, at the one place a set can grow, and recording it,
// is what makes it stick: a clamped set is saturated, so further unions into it
// are no-ops that report "unchanged" and the slot stops being re-queued.
//
// Returns true when the set changed. Reaching the clamp counts as a change --
// the collapse to `unknown` has to reach whatever reads the set once, before
// the set goes quiet for good.
bool PointsToAnalysis::unionInto(llvm::DenseMap<mlir::Value, PointsToSet> &map,
                                 llvm::DenseSet<mlir::Value> &clamped,
                                 mlir::Value key, const PointsToSet &src) {
  if (clamped.contains(key))
    return false;

  bool changed = map[key].set_union(src);

  // Neither set keyed on unknown() is ever clamped. memPointsTo[unknown()] is
  // the escape set, and escaped() answers by looking an object up in it, so
  // collapsing it to `unknown` would report every escaping object as local --
  // it is the one set that has to be allowed to grow. valPointsTo[unknown()] is
  // the constant {unknown}, where clamping would be a no-op anyway.
  if (key == unknown())
    return changed;

  if (map[key].size() <= MaxPointsToSetSize)
    return changed;

  // Snapshot before collapsing: the members have to survive into the escape
  // set, and escapeAll() writes to memPointsTo, which can rehash and invalidate
  // any reference into it (see the NOTE below).
  PointsToSet dropped = map[key];
  clampPointsToSet(map[key]);
  clamped.insert(key);
  ++NumPTAPointsToSetClamped;
  escapeAll(dropped);
  return true;
}

// NOTE: The handlers below must not hold a reference into `valPointsTo` or
// `memPointsTo` across an `operator[]` on the same DenseMap: inserting a new
// key can rehash and relocate every entry, invalidating the held reference (a
// heap-use-after-free). We therefore iterate over *copies* of the pointee sets
// and materialize each `set_union` argument into a local before the union, so
// no live map reference spans a potential insertion. This is
// behavior-preserving.
void PointsToAnalysis::handleStore(mlir::Value ptr, mlir::Value val) {
  PointsToSet ptrObjs = valPointsTo[ptr];
  PointsToSet valObjs = valPointsTo[val];
  for (const auto &obj : ptrObjs)
    if (unionIntoMem(obj, valObjs))
      workset.insert(obj);
}

void PointsToAnalysis::handleLoad(mlir::Value val, mlir::Value ptr) {
  PointsToSet ptrObjs = valPointsTo[ptr];
  for (const auto &obj : ptrObjs) {
    PointsToSet objMem = memPointsTo[obj];
    if (unionIntoVal(val, objMem))
      workset.insert(val);
  }
}

void PointsToAnalysis::handleMove(mlir::Value dst, mlir::Value ptr) {
  // FIXME(cir): In a flow-insensitive analysis, a move looks like a copy.
  // When this becomes flow-sensitive, the moved object will point to nothing
  // following a move.
  PointsToSet dstObjs = valPointsTo[dst];
  PointsToSet ptrObjs = valPointsTo[ptr];
  for (const auto &dstObj : dstObjs)
    for (const auto &obj : ptrObjs) {
      PointsToSet objMem = memPointsTo[obj];
      if (unionIntoMem(dstObj, objMem))
        workset.insert(dstObj);
    }
}

void PointsToAnalysis::handleCopy(mlir::Value dst, mlir::Value ptr) {
  PointsToSet dstObjs = valPointsTo[dst];
  PointsToSet ptrObjs = valPointsTo[ptr];
  for (const auto &dstObj : dstObjs)
    for (const auto &obj : ptrObjs) {
      PointsToSet objMem = memPointsTo[obj];
      if (unionIntoMem(dstObj, objMem))
        workset.insert(dstObj);
    }
}

void PointsToAnalysis::handleDataFlow(mlir::Value res, mlir::Value ptr) {
  // Snapshot: accessing valPointsTo[ptr] may rehash the map and invalidate
  // any reference to valPointsTo[res] (or vice versa).
  auto ptrSet = valPointsTo[ptr];
  if (unionIntoVal(res, ptrSet))
    workset.insert(res);
}

cir::FuncOp PointsToAnalysis::lookupDirectCallee(cir::CallOp call) {
  if (sharedSymTable)
    return call.getDirectCallee(*sharedSymTable);
  if (!symTable)
    return {};
  return call.getDirectCallee(*symTable);
}

// Whether a call of `func` runs the body this module holds. It may not when
// the function has no body here, when its linkage lets the linker pick other
// code (weak, linkonce, common), or when another library may preempt it at
// load time: an external definition that is neither dso_local nor hidden or
// protected (as under -fsemantic-interposition, or on a target without local
// aliases), and, under -fsemantic-interposition, any such definition with a
// linkage the linker keeps one copy of (linkonce_odr, weak_odr), as LLVM's
// GlobalValue::isInterposable() has it.
static bool runsBodyHere(cir::FuncOp func) {
  if (func.isDeclaration() || func.getBody().empty() ||
      func->hasAttr("cir.ifunc"))
    return false;
  cir::GlobalLinkageKind linkage = func.getLinkage();
  if (cir::isInterposableLinkage(linkage))
    return false;
  if (linkage == cir::GlobalLinkageKind::InternalLinkage ||
      linkage == cir::GlobalLinkageKind::PrivateLinkage || func.isPrivate())
    return true;
  if (func.getDsoLocal() ||
      func.getGlobalVisibilityAttr().getValue() != cir::VisibilityKind::Default)
    return true;
  if (linkage == cir::GlobalLinkageKind::ExternalLinkage)
    return false;
  auto module = func->getParentOfType<mlir::ModuleOp>();
  return !(module && module->hasAttr("cir.semantic_interposition"));
}

// The library role CIRGen records on a constructor or assignment of a class
// that keeps no address of the object or of its arguments
// (CIRGenRefcountedMember.cpp).
static bool hasNonCapturingLibraryRole(cir::FuncOp func) {
  return func->hasAttr("cir.keeps_no_address");
}

// Whether `func` keeps the address its parameter `paramIdx` points to, or the
// address of a part of that object: stores it, returns it, or passes it to a
// function that keeps it. Reading the object and writing its members do not
// keep it; returning it hands it back to the caller, which follows it. A
// function whose body a call may not run (runsBodyHere) keeps it. A special
// member with a library role keeps nothing, whether or not its body is here.
PointsToAnalysis::Capture PointsToAnalysis::paramCaptured(cir::FuncOp func,
                                                          unsigned paramIdx,
                                                          unsigned depth) {
  if (!func || paramIdx >= func.getNumArguments())
    return Capture::Kept;
  // A library role holds whether or not the body is here.
  if (func.getCxxSpecialMemberAttr() && hasNonCapturingLibraryRole(func))
    return Capture::None;
  if (!runsBodyHere(func))
    return Capture::Kept;
  if (depth > 6)
    return Capture::Kept;
  auto key = std::make_pair(func.getOperation(), paramIdx);
  if (auto it = paramCapturedCache.find(key); it != paramCapturedCache.end())
    return it->second;
  // Recursion keeps it.
  paramCapturedCache[key] = Capture::Kept;
  Capture result = valueCaptured(func, func.getArgument(paramIdx), depth);
  paramCapturedCache[key] = result;
  return result;
}

// What `func` does with the address `root` holds: a parameter, or a local
// slot whose address is the object's.
PointsToAnalysis::Capture PointsToAnalysis::valueCaptured(cir::FuncOp func,
                                                          mlir::Value root,
                                                          unsigned depth) {
  auto lookup = [&](mlir::Operation *call) -> cir::FuncOp {
    if (sharedSymTable)
      return cir::getCalleeFunc(call, *sharedSymTable);
    if (symTable)
      return cir::getCalleeFunc(call, *symTable);
    return {};
  };

  // The values that are the object's address or a part's: the root, loads of
  // the slot a parameter is spilled to, and casts, bases and members of those.
  llvm::SmallVector<mlir::Value, 8> worklist{root};
  llvm::SmallPtrSet<mlir::Value, 16> seen{root};
  bool captured = false;
  bool returned = false;
  auto add = [&](mlir::Value v) {
    if (seen.insert(v).second)
      worklist.push_back(v);
  };
  while (!worklist.empty() && !captured) {
    mlir::Value v = worklist.pop_back_val();
    for (mlir::OpOperand &use : v.getUses()) {
      mlir::Operation *user = use.getOwner();
      // A cir.obj.init or cir.obj.destroy only names the object; the calls in
      // its body are the uses.
      if (cir::isObjectOpOperand(use) ||
          mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp,
                    cir::GetElementOp>(user) ||
          (mlir::isa<cir::PtrStrideOp>(user) && use.getOperandNumber() == 0)) {
        add(user->getResult(0));
        continue;
      }
      if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        // Reading the object or a member reads a value; reading the slot the
        // parameter was spilled to gives the address again.
        if (load.getAddr() == v && v.getDefiningOp<cir::AllocaOp>() &&
            mlir::isa<cir::PointerType>(load.getType()))
          add(load.getResult());
        continue;
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == v)
          continue;
        // The address stored into a local slot of this function, such as the
        // parameter's own spill slot or the return value's: follow the slot.
        auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>();
        if (store.getValue() == v && slot &&
            slot->getParentOfType<cir::FuncOp>() == func) {
          add(slot.getResult());
          continue;
        }
        captured = true;
        break;
      }
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
        if (copy.getSrc() == v)
          continue;
        if (copy.getDst() == v)
          continue;
        captured = true;
        break;
      }
      if (mlir::isa<cir::CallOp, cir::TryCallOp>(user)) {
        auto call = mlir::dyn_cast<cir::CallOp>(user);
        if (!call || call.isIndirect()) {
          captured = true;
          break;
        }
        Capture c =
            paramCaptured(lookup(user), use.getOperandNumber(), depth + 1);
        if (c == Capture::Kept) {
          captured = true;
          break;
        }
        // A callee that returns the address, such as an accessor returning a
        // reference to a member, hands it back: follow the result here.
        if (c == Capture::Returned)
          for (mlir::Value result : user->getResults())
            add(result);
        continue;
      }
      if (mlir::isa<cir::ReturnOp>(user)) {
        returned = true;
        continue;
      }
      captured = true;
      break;
    }
  }
  return captured   ? Capture::Kept
         : returned ? Capture::Returned
                    : Capture::None;
}

// Whether the object `func` returns by value may have its address kept by
// `func` or by code it calls. In C++ the caller's slot is that object: copy
// elision constructs it there, and a named return value may live there. So the
// object returned is followed from the local slot it is loaded from, or into
// the callee that returns it in turn. A record built without a slot keeps no
// address. A body not in the module may keep it, unless the record has a
// library role and the callee returns it from a library function.
PointsToAnalysis::Capture PointsToAnalysis::returnSlotCaptured(cir::FuncOp func,
                                                               unsigned depth) {
  if (!func || depth > 6)
    return Capture::Kept;
  // C has no copy elision: the returned value is copied out, and a pointer to
  // the callee's local dies with it.
  if (auto module = func->getParentOfType<mlir::ModuleOp>())
    if (auto lang = module->getAttrOfType<cir::SourceLanguageAttr>(
            cir::CIRDialect::getSourceLanguageAttrName());
        lang && !lang.isCXX())
      return Capture::None;
  auto record = mlir::dyn_cast_or_null<cir::RecordType>(
      func.getFunctionType().getReturnType());
  // A callee whose body a call may not run keeps it, unless it is the
  // library's own factory of a class with a library role.
  if (!runsBodyHere(func))
    return record && func->hasAttr("cir.library_function") &&
                   recordHasLibraryRole(record)
               ? Capture::None
               : Capture::Kept;
  if (auto it = returnSlotCapturedCache.find(func.getOperation());
      it != returnSlotCapturedCache.end())
    return it->second;
  returnSlotCapturedCache[func.getOperation()] = Capture::Kept;
  auto lookup = [&](mlir::Operation *call) -> cir::FuncOp {
    if (sharedSymTable)
      return cir::getCalleeFunc(call, *sharedSymTable);
    if (symTable)
      return cir::getCalleeFunc(call, *symTable);
    return {};
  };
  Capture result = Capture::None;
  func.walk([&](cir::ReturnOp ret) {
    for (mlir::Value v : ret.getOperands()) {
      if (result == Capture::Kept)
        return;
      mlir::Operation *def = v.getDefiningOp();
      if (auto load = mlir::dyn_cast_or_null<cir::LoadOp>(def)) {
        if (auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>()) {
          if (valueCaptured(func, slot.getResult(), depth + 1) == Capture::Kept)
            result = Capture::Kept;
          // Another call's record result stored into the slot was built
          // there too: what that callee keeps of it, this one keeps.
          for (mlir::Operation *user : slot->getUsers()) {
            auto store = mlir::dyn_cast<cir::StoreOp>(user);
            if (!store || store.getAddr() != slot.getResult() ||
                !mlir::isa<cir::RecordType>(store.getValue().getType()))
              continue;
            mlir::Operation *producer = store.getValue().getDefiningOp();
            if (!mlir::isa_and_nonnull<cir::CallOp, cir::TryCallOp>(producer))
              continue;
            if (returnSlotCaptured(lookup(producer), depth + 1) ==
                Capture::Kept)
              result = Capture::Kept;
          }
          continue;
        }
        result = Capture::Kept;
        continue;
      }
      if (mlir::isa_and_nonnull<cir::CallOp>(def)) {
        auto call = mlir::cast<cir::CallOp>(def);
        if (call.isIndirect() ||
            returnSlotCaptured(lookup(def), depth + 1) == Capture::Kept)
          result = Capture::Kept;
        continue;
      }
      if (mlir::isa_and_nonnull<cir::ConstantOp>(def))
        continue;
      result = Capture::Kept;
    }
  });
  returnSlotCapturedCache[func.getOperation()] = result;
  return result;
}

// Whether `record` has a library role: one of its constructors or
// assignments in the module carries the role.
bool PointsToAnalysis::recordHasLibraryRole(cir::RecordType record) {
  if (!roleRecordsComputed) {
    roleRecordsComputed = true;
    mlir::Operation *module = nullptr;
    if (sharedSymTable)
      module = sharedSymTable->getOp();
    else if (symTable)
      module = symTable->getOp();
    if (module)
      module->walk([&](cir::FuncOp f) {
        if (!hasNonCapturingLibraryRole(f))
          return;
        auto sm = f.getCxxSpecialMemberAttr();
        if (auto ctor = mlir::dyn_cast_or_null<cir::CXXCtorAttr>(sm))
          roleRecords.insert(ctor.getType());
        else if (auto assign = mlir::dyn_cast_or_null<cir::CXXAssignAttr>(sm))
          roleRecords.insert(assign.getType());
      });
  }
  return roleRecords.contains(record);
}

// Whether the copy or move special member `func` keeps a pointer it reads
// from its source (parameter 1), such as a pointer the source holds to
// itself, somewhere other than in the object it builds. Member-wise copies
// into that object are what the analysis models for the call; any other
// store, a call that keeps it, or returning it keeps it.
bool PointsToAnalysis::heldPointersKept(cir::FuncOp func, unsigned depth) {
  if (!func || func.getNumArguments() < 2 || depth > 6)
    return true;
  if (hasNonCapturingLibraryRole(func))
    return false;
  if (!runsBodyHere(func))
    return true;
  if (auto it = heldPointersKeptCache.find(func.getOperation());
      it != heldPointersKeptCache.end())
    return it->second;
  heldPointersKeptCache[func.getOperation()] = true;
  auto lookup = [&](mlir::Operation *call) -> cir::FuncOp {
    if (sharedSymTable)
      return cir::getCalleeFunc(call, *sharedSymTable);
    if (symTable)
      return cir::getCalleeFunc(call, *symTable);
    return {};
  };
  // The addresses of the object being built and of the source, through
  // their spill slots, casts, bases and members.
  auto addressesOf = [&](mlir::Value param) {
    llvm::SmallPtrSet<mlir::Value, 16> addrs{param};
    llvm::SmallVector<mlir::Value, 8> wl{param};
    while (!wl.empty()) {
      mlir::Value v = wl.pop_back_val();
      for (mlir::OpOperand &use : v.getUses()) {
        mlir::Operation *user = use.getOwner();
        mlir::Value next;
        if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp,
                      cir::GetElementOp>(user) ||
            (mlir::isa<cir::PtrStrideOp>(user) && use.getOperandNumber() == 0))
          next = user->getResult(0);
        else if (auto store = mlir::dyn_cast<cir::StoreOp>(user);
                 store && store.getValue() == v && v == param)
          if (auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>())
            for (mlir::Operation *slotUser : slot->getUsers())
              if (auto load = mlir::dyn_cast<cir::LoadOp>(slotUser))
                if (addrs.insert(load.getResult()).second)
                  wl.push_back(load.getResult());
        if (next && addrs.insert(next).second)
          wl.push_back(next);
      }
    }
    return addrs;
  };
  llvm::SmallPtrSet<mlir::Value, 16> dest = addressesOf(func.getArgument(0));
  llvm::SmallPtrSet<mlir::Value, 16> src = addressesOf(func.getArgument(1));
  // The pointers loaded from the source, and what derives from them.
  llvm::SmallVector<mlir::Value, 8> worklist;
  llvm::SmallPtrSet<mlir::Value, 16> held;
  auto add = [&](mlir::Value v) {
    if (held.insert(v).second)
      worklist.push_back(v);
  };
  for (mlir::Value a : src)
    for (mlir::Operation *user : a.getUsers())
      if (auto load = mlir::dyn_cast<cir::LoadOp>(user))
        if (load.getAddr() == a && !src.contains(load.getResult()) &&
            mlir::isa<cir::PointerType>(load.getType()))
          add(load.getResult());
  bool kept = false;
  while (!worklist.empty() && !kept) {
    mlir::Value v = worklist.pop_back_val();
    for (mlir::OpOperand &use : v.getUses()) {
      mlir::Operation *user = use.getOwner();
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::CmpOp>(user))
        continue;
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp,
                    cir::GetElementOp, cir::PtrStrideOp>(user)) {
        add(user->getResult(0));
        continue;
      }
      if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (mlir::isa<cir::PointerType>(load.getType()))
          add(load.getResult());
        continue;
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == v)
          continue;
        // Into the object being built: the member-wise copy.
        if (dest.contains(store.getAddr()))
          continue;
        // Into a local slot: follow what is read back from it.
        if (auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && slot->getParentOfType<cir::FuncOp>() == func) {
          for (mlir::Operation *slotUser : slot->getUsers())
            if (auto load = mlir::dyn_cast<cir::LoadOp>(slotUser))
              add(load.getResult());
          continue;
        }
        kept = true;
        break;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (call.isIndirect()) {
          kept = true;
          break;
        }
        cir::FuncOp callee = lookup(user);
        // A copy or move of a member, from the source into the object.
        if (callee && callee.getCxxSpecialMemberAttr() &&
            call.getArgOperands().size() >= 2 &&
            dest.contains(call.getArgOperands()[0]) &&
            use.getOperandNumber() == 1 && !heldPointersKept(callee, depth + 1))
          continue;
        Capture c = paramCaptured(callee, use.getOperandNumber(), depth + 1);
        if (c == Capture::Kept) {
          kept = true;
          break;
        }
        if (c == Capture::Returned)
          for (mlir::Value result : user->getResults())
            add(result);
        continue;
      }
      kept = true;
      break;
    }
  }
  heldPointersKeptCache[func.getOperation()] = kept;
  return kept;
}

bool PointsToAnalysis::handleSpecialCall(cir::CallOp call) {
  auto calleeFunc = lookupDirectCallee(call);
  if (!calleeFunc)
    return false;

  auto cxxSpecialMember = calleeFunc.getCxxSpecialMemberAttr();
  if (!cxxSpecialMember)
    return false;

  // A constructor or assignment that keeps the address of the object it
  // builds or of an argument, such as the source of a copy or move, is an
  // ordinary call: what it keeps escapes. A default constructor, including
  // one whose parameters all have defaults, is checked the same way.
  // An assignment returns its object; the call's result then points to it.
  if (!mlir::isa<cir::CXXDtorAttr>(cxxSpecialMember)) {
    bool isAssign = mlir::isa<cir::CXXAssignAttr>(cxxSpecialMember);
    for (unsigned i = 0, e = call.getArgOperands().size(); i < e; ++i) {
      if (!mlir::isa<cir::PointerType>(call.getArgOperands()[i].getType()))
        continue;
      Capture c = paramCaptured(calleeFunc, i, 0);
      if (c == Capture::None || (c == Capture::Returned && isAssign && i == 0))
        continue;
      capturingSpecialCalls.push_back(call);
      return false;
    }
    if (isAssign)
      for (mlir::Value result : call.getResults())
        handleDataFlow(result, call.getArgOperands()[0]);
  }
  // A copy or move that keeps a pointer it reads from its source anywhere
  // but in the object it builds is an ordinary call too: the member-wise
  // model below would miss where that pointer goes.
  bool copiesOrMoves = false;
  if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecialMember))
    copiesOrMoves = ctor.getCtorKind() == cir::CtorKind::Copy ||
                    ctor.getCtorKind() == cir::CtorKind::Move;
  else
    copiesOrMoves = mlir::isa<cir::CXXAssignAttr>(cxxSpecialMember);
  if (copiesOrMoves && heldPointersKept(calleeFunc, 0)) {
    capturingSpecialCalls.push_back(call);
    return false;
  }

  if (auto cxxCtor = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecialMember)) {
    switch (cxxCtor.getCtorKind()) {
    case cir::CtorKind::Move:
      handleMove(call.getOperand(0), call.getOperand(1));
      return true;
    case cir::CtorKind::Copy:
      handleCopy(call.getOperand(0), call.getOperand(1));
      return true;
    case cir::CtorKind::Default:
      return true;
    case cir::CtorKind::Custom:
      return false;
    }
  }

  if (auto cxxAssign = mlir::dyn_cast<cir::CXXAssignAttr>(cxxSpecialMember)) {
    switch (cxxAssign.getAssignKind()) {
    case cir::AssignKind::Move:
      handleMove(call.getOperand(0), call.getOperand(1));
      return true;
    case cir::AssignKind::Copy:
      handleCopy(call.getOperand(0), call.getOperand(1));
      return true;
    }
  }

  if (dtorThisNoEscape && mlir::isa<cir::CXXDtorAttr>(cxxSpecialMember))
    return handleDestructor(call);

  return false;
}

bool PointsToAnalysis::handleDestructor(cir::CallOp call) {
  if (call.getNumOperands() != 1 ||
      call.getSideEffect() == cir::SideEffect::Const)
    return false;
  mlir::Value thisPtr = call.getOperand(0);
  PointsToSet thisObjs = valPointsTo[thisPtr];
  // `this` may be anything: nothing to be precise about.
  if (thisObjs.contains(unknown()))
    return false;

  for (mlir::Value obj : thisObjs) {
    // The generic call closure (see handleCall), minus the store of `this`
    // itself to unknown memory: the object, what it points to, and the escape
    // set may all point to anything any of them points to. Putting unknown()
    // in the closure is what makes the object's pointees escape; the object
    // escapes only if one of them already points back at it.
    llvm::SetVector<mlir::Value> closure;
    closure.insert(obj);
    closure.insert(unknown());
    for (mlir::Value pointee : memPointsTo[obj])
      closure.insert(pointee);

    PointsToSet reachable;
    reachable.insert(unknown());
    for (mlir::Value member : closure) {
      auto it = memPointsTo.find(member);
      if (it != memPointsTo.end())
        reachable.set_union(it->second);
    }
    for (mlir::Value member : closure)
      if (unionIntoMem(member, reachable))
        workset.insert(member);
  }
  return true;
}

void PointsToAnalysis::handleCall(cir::CallOp call) {

  // Special handling for copy/move.
  if (handleSpecialCall(call))
    return;

  // Check the call side effects.
  bool mayRead, mayWrite;
  switch (call.getSideEffect()) {
  case cir::SideEffect::All:
    // The callee can have any side effects.
    mayRead = true;
    mayWrite = true;
    break;
  case cir::SideEffect::Pure:
    // The callee may read data from memory, but it cannot write data to memory.
    mayRead = true;
    mayWrite = false;
    break;
  case cir::SideEffect::Const:
    // The callee may not read or write data from memory.
    return;
  }

  // Assume that any arg passed in may be stored to unknown, or have
  // unknown stored to it.
  auto argOperands = call.getArgOperands();
  for (auto [argIdx, arg] : llvm::enumerate(argOperands)) {

    // The pointer may have an unknown address stored to it.
    if (mayWrite)
      handleStore(arg, unknown()); // *arg = unknown

    // The pointer may be stored to an unknown address.
    // FIXME(cir): If this function is argmemonly, then don't do this!
    bool mayWriteInaccessibleMem = mayWrite;
    if (mayWriteInaccessibleMem &&
        !(argNotCaptured && argNotCaptured(call.getOperation(), argIdx)))
      handleStore(unknown(), arg); // *unknown = arg

    // The pointer or its pointees may be returned from the call.
    for (auto result : call.getResults()) {
      handleDataFlow(result, arg); // return arg
      if (mayRead)
        handleLoad(result, arg); // return *arg
    }
  }

  // If the function may write, then saturate the transitive closure of the
  // points-to graph rooted at the arguments.
  if (mayWrite) {
    // SetVector maintains insertion order, so we can iterate across it
    // front-to-back, pushing new unique items to the back as we go, while not
    // enqueuing items that have already been seen.
    llvm::SetVector<mlir::Value> closure(call.getArgOperands().begin(),
                                         call.getArgOperands().end());
    for (size_t index = 0; index < closure.size(); ++index) {
      mlir::Value arg = closure[index];

      // `unknown()` is the summary node and memPointsTo[unknown()] is the
      // escape set -- the one set unionInto() never clamps, so that escaped()
      // stays answerable. It stays IN the closure.
      //
      // An earlier version skipped it here, so that this call site would scale
      // with the call's own arguments instead of with the escape set (a
      // whole-app run feeds that set 143,935 clamps). That is an
      // under-approximation of may-point-to: the closure is how members learn
      // about each other, so dropping the summary node drops real pointees and
      // leaves each member holding a bare `{unknown}`. A bare `{unknown}` is
      // the BENIGN case to a consumer -- "points at something we do not model",
      // a parameter say -- which is exactly why the loss is silent.
      // LiveObjectAnalysis::isLastUse is the concrete hazard: its only
      // conservative guard is valSetClamped(), after which it scans the
      // points-to set for a live pointee, and `unknown` is never in a live-out
      // set. A set whose real members were discarded scans clean and reports a
      // LAST USE. MoveOpt and DeadMovedFromDtor act on last-use, so that is a
      // miscompile, not a lost optimization.
      //
      // The cost that skip was chasing is real, but it was never here: it came
      // from copying memPointsTo[*objJt] per (member x member) in the
      // saturation below. De-duplicating that -- kept -- is what
      // buys the speedup. Measured on the TU that motivated it,
      // folly/result/rich_error_base.cpp: 1006s before the skip, 18s
      // with the skip, 28s with the skip removed and the de-duplication kept.
      for (auto obj : valPointsTo[arg])
        closure.insert(obj);

      if (mayRead)
        for (mlir::Value obj : memPointsTo[arg])
          closure.insert(obj);
    }

    // Any object in the closure may have their memory point to any other.
    //
    // This was a doubly-nested loop over the closure that copied
    // `memPointsTo[*objJt]` on every inner iteration -- O(closure^2) set
    // copies. The inner loop computes, for each `obj`, the union of memPointsTo
    // over ALL closure members, and that union does not depend on `obj`: every
    // iteration of the outer loop was recomputing the same thing. Worse, the
    // closure reaches `unknown()` (handleStore(unknown(), arg) above puts it
    // there), and memPointsTo[unknown()] is the escape set, which is
    // deliberately never clamped -- so each of those copies is O(escaped
    // objects) and the whole call goes cubic in practice.
    //
    // Measured: folly/result/rich_error_base.cpp compiled in 6s with CIR and
    // no CIR optimization passes, and did not finish in 28 MINUTES with any
    // single points-to consumer enabled; a debugger attach put it in exactly
    // this loop.
    //
    // Compute the union once, then apply it. Same fixpoint, O(closure) sets
    // touched instead of O(closure^2).
    PointsToSet reachable;
    for (mlir::Value obj : closure) {
      auto it = memPointsTo.find(obj);
      if (it != memPointsTo.end())
        reachable.set_union(it->second);
    }
    for (mlir::Value obj : closure)
      if (unionIntoMem(obj, reachable))
        workset.insert(obj);
  }
}

void PointsToAnalysis::handleTryCall(cir::TryCallOp tryCall) {
  // Treat TryCallOp the same as CallOp for points-to purposes.
  // TryCallOp has the same call semantics but with exception handling.

  bool mayRead, mayWrite;
  switch (tryCall.getSideEffect()) {
  case cir::SideEffect::All:
    mayRead = true;
    mayWrite = true;
    break;
  case cir::SideEffect::Pure:
    mayRead = true;
    mayWrite = false;
    break;
  case cir::SideEffect::Const:
    return;
  }

  auto argOperands = tryCall.getArgOperands();
  for (auto [argIdx, arg] : llvm::enumerate(argOperands)) {
    if (mayWrite)
      handleStore(arg, unknown());

    bool mayWriteInaccessibleMem = mayWrite;
    if (mayWriteInaccessibleMem &&
        !(argNotCaptured && argNotCaptured(tryCall.getOperation(), argIdx)))
      handleStore(unknown(), arg);

    for (auto result : tryCall.getResults()) {
      handleDataFlow(result, arg);
      if (mayRead)
        handleLoad(result, arg);
    }
  }

  if (mayWrite) {
    llvm::SetVector<mlir::Value> closure(tryCall.getArgOperands().begin(),
                                         tryCall.getArgOperands().end());
    for (size_t index = 0; index < closure.size(); ++index) {
      mlir::Value arg = closure[index];

      // `unknown()` is the summary node and memPointsTo[unknown()] is the
      // escape set -- the one set unionInto() never clamps, so that escaped()
      // stays answerable. It stays IN the closure.
      //
      // An earlier version skipped it here, so that this call site would scale
      // with the call's own arguments instead of with the escape set (a
      // whole-app run feeds that set 143,935 clamps). That is an
      // under-approximation of may-point-to: the closure is how members learn
      // about each other, so dropping the summary node drops real pointees and
      // leaves each member holding a bare `{unknown}`. A bare `{unknown}` is
      // the BENIGN case to a consumer -- "points at something we do not model",
      // a parameter say -- which is exactly why the loss is silent.
      // LiveObjectAnalysis::isLastUse is the concrete hazard: its only
      // conservative guard is valSetClamped(), after which it scans the
      // points-to set for a live pointee, and `unknown` is never in a live-out
      // set. A set whose real members were discarded scans clean and reports a
      // LAST USE. MoveOpt and DeadMovedFromDtor act on last-use, so that is a
      // miscompile, not a lost optimization.
      //
      // The cost that skip was chasing is real, but it was never here: it came
      // from copying memPointsTo[*objJt] per (member x member) in the
      // saturation below. De-duplicating that -- kept -- is what
      // buys the speedup. Measured on the TU that motivated it,
      // folly/result/rich_error_base.cpp: 1006s before the skip, 18s
      // with the skip, 28s with the skip removed and the de-duplication kept.
      for (auto obj : valPointsTo[arg])
        closure.insert(obj);

      if (mayRead)
        for (mlir::Value obj : memPointsTo[arg])
          closure.insert(obj);
    }

    // Same single-union form as handleCall -- see the comment there. This copy
    // was missed by the first pass at that fix, so try_call kept the quadratic
    // behaviour; the two paths are identical and must stay in step.
    PointsToSet reachable;
    for (mlir::Value obj : closure) {
      auto it = memPointsTo.find(obj);
      if (it != memPointsTo.end())
        reachable.set_union(it->second);
    }
    for (mlir::Value obj : closure)
      if (unionIntoMem(obj, reachable))
        workset.insert(obj);
  }
}

void PointsToAnalysis::handleUse(mlir::OpOperand &use) {
  // Unpack the use.
  mlir::Value ptr = use.get();
  mlir::Operation *user = use.getOwner();

  // Check for dataflow and memory effects for general operations.
  bool mayReadPtr = mlir::hasEffect<mlir::MemoryEffects::Read>(user, ptr);
  bool mayWritePtr = mlir::hasEffect<mlir::MemoryEffects::Write>(user, ptr);

  // Operations with results may propagate the pointer to their result(s)
  for (auto result : user->getResults()) {
    handleDataFlow(result, ptr);

    // Read effects may propagate pointees to result(s)
    if (mayReadPtr)
      handleLoad(result, ptr);
  }

  // Write effects may store pointers to other addresses.
  for (mlir::Value arg : user->getOperands()) {
    bool mayReadArg = mlir::hasEffect<mlir::MemoryEffects::Read>(user);
    bool mayWriteArg = mlir::hasEffect<mlir::MemoryEffects::Write>(user);

    // We may write the pointer to the argument.
    if (mayWriteArg) {
      handleStore(arg, ptr);

      // If the pointer is also read, its pointees may be stored.
      if (mayReadPtr)
        handleCopy(arg, ptr);
    }

    // We may write the argument to the pointer.
    if (mayWritePtr) {
      handleStore(ptr, arg);

      // If the arg is also read, its pointees may be stored.
      if (mayReadArg)
        handleCopy(ptr, arg);
    }
  }
}

void PointsToAnalysis::solve() {
  uint64_t iterations = 0;

  // Scale the budget to the problem. One iteration is one workset pop and the
  // workset starts with one entry per pointer-ish value in the module, so a
  // fixed cap is a cap on MODULE SIZE wearing the costume of a cap on solver
  // work: a big TU trips it before every value has been visited once, and the
  // failure is then reported as "the solver was too slow".
  //
  // This became the binding constraint the moment the complexity budget was
  // scoped correctly: on one app the complexity bail-out fell 95% and
  // solver-iteration bail-outs rose 760%, because the analysis finally ran on
  // modules it used to surrender wholesale.
  const unsigned seeds = workset.size();
  NumPTASolverWorksetSeeds += seeds;
  const uint64_t budget = std::min<uint64_t>(
      MaxSolverWorkAbsolute,
      std::max<uint64_t>(MinSolverWork, uint64_t(SolverWorkPerValue) * seeds));

  // Iterate until we've exhausted the workset. `iterations` counts WORK UNITS
  // (uses visited), charged in the use loop below -- see the header for why
  // counting pops bounded nothing.
  while (!workset.empty()) {
    if (iterations > budget) {
      bailedOut = true;
      return;
    }

    // Pop an item off the workset.
    mlir::Value ptr = workset.back();
    workset.pop_back();

    if (!ptr)
      continue;

    // MaxPointsToSetSize is enforced in unionInto(), at the one place a set can
    // grow. Clamping here instead was the bug: a set collapsed at pop time was
    // refilled by the handlers below before the next pop.

    for (mlir::OpOperand &use : ptr.getUses()) {
      // A cir.obj.init or cir.obj.destroy only names the object; the calls
      // in its body are the uses. Not a work unit either, so the budget is
      // the same with and without -cir-object-ops.
      if (cir::isObjectOpOperand(use))
        continue;
      // One work unit per use visited. This is the quantity that actually
      // scales with solve cost; a pop of a value with 10,000 uses is not the
      // same event as a pop of a value with one.
      ++iterations;
      mlir::Operation *user = use.getOwner();

      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        handleStore(store.getAddr(), store.getValue());
        // A record returned by value is built in the slot it initializes
        // (copy elision), so what the callee keeps of the object it returns,
        // it keeps of that slot.
        if (mlir::isa<cir::RecordType>(store.getValue().getType()))
          if (mlir::Operation *def = store.getValue().getDefiningOp();
              mlir::isa_and_nonnull<cir::CallOp, cir::TryCallOp>(def)) {
            cir::FuncOp callee;
            if (sharedSymTable)
              callee = cir::getCalleeFunc(def, *sharedSymTable);
            else if (symTable)
              callee = cir::getCalleeFunc(def, *symTable);
            if (returnSlotCaptured(callee, 0) == Capture::Kept)
              handleStore(unknown(), store.getAddr());
          }
        // Code this analysis does not see may read a volatile or atomic
        // location and may write it: the value escapes, and the location
        // may hold anything.
        if (store.getIsVolatile() || store.getMemOrder()) {
          handleStore(unknown(), store.getValue());
          handleStore(store.getAddr(), unknown());
        }
        continue;
      }

      if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        handleLoad(load.getResult(), load.getAddr());
        // A volatile or atomic load may read what code this analysis does
        // not see stored there.
        if (load.getIsVolatile() || load.getMemOrder()) {
          PointsToSet anything;
          anything.insert(unknown());
          if (unionIntoVal(load.getResult(), anything))
            workset.insert(load.getResult());
        }
        continue;
      }

      // An atomic operation reads and writes its location for other threads
      // too: what it returns may be anything, the pointers it stores escape,
      // and the location may hold anything after it.
      if (user->getName().getStringRef().starts_with("cir.atomic.")) {
        for (mlir::Value result : user->getResults()) {
          PointsToSet anything;
          anything.insert(unknown());
          if (unionIntoVal(result, anything))
            workset.insert(result);
        }
        for (mlir::Value operand : user->getOperands()) {
          handleStore(unknown(), operand);
          handleStore(operand, unknown());
        }
        continue;
      }

      if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
        handleCopy(copy.getDst(), copy.getSrc());
        continue;
      }

      if (modelMemset && mlir::isa<cir::MemSetOp>(user))
        continue;

      if (mlir::isa<cir::PtrStrideOp, cir::GetElementOp, cir::GetMemberOp,
                    cir::BaseClassAddrOp>(user)) {
        handleDataFlow(user->getResult(0), ptr);
        continue;
      }

      if (auto yield = mlir::dyn_cast<cir::YieldOp>(user)) {
        // Propagate to the parent result.
        auto *yieldTo = yield->getParentRegion()->getParentOp();
        unsigned operandIdx = use.getOperandNumber();
        // The parent op may have fewer results than the yield has operands
        // (e.g., ScopeOp, LoopOp, IfOp without results). In that case, be
        // conservative: treat the yielded pointer as escaping.
        if (operandIdx >= yieldTo->getNumResults()) {
          handleStore(unknown(), ptr);
          continue;
        }
        auto out = yieldTo->getResult(operandIdx);
        handleDataFlow(out, ptr);
        continue;
      }

      if (mlir::isa<cir::TernaryOp>(user)) {
        // Do nothing.
        continue;
      }

      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        handleCall(call);
        continue;
      }

      if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
        handleTryCall(tryCall);
        continue;
      }

      handleUse(use);
    }
  }
}

static void insertSorted(std::vector<std::string> &vec, std::string &&val) {
  vec.insert(std::lower_bound(vec.begin(), vec.end(), val), val);
}

static void dump(PointsToAnalysis &pta, mlir::InFlightDiagnostic &&diag,
                 mlir::Value ptr) {
  // Sort the points-to set so it will be easier to read and test.
  std::vector<std::string> pointsTo;
  for (auto obj : pta.valPointsTo[ptr]) {
    if (obj == pta.unknown()) {
      insertSorted(pointsTo, ":unknown:");
      continue;
    }

    if (auto *op = obj.getDefiningOp()) {
      if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op))
        insertSorted(pointsTo, alloca.getName().str());
      continue;
    }

    insertSorted(pointsTo, ":external:");
  }

  // Emit the sorted points-to set to the diagnostic.
  diag << "{ ";
  bool first = true;
  for (const auto &name : pointsTo) {
    if (first)
      first = false;
    else
      diag << ", ";
    diag << name;
  }
  diag << " }";
}

static void dump(PointsToAnalysis &pta, cir::FuncOp func) {
  func->walk([&](mlir::Operation *op) {
    if (auto load = mlir::dyn_cast<cir::LoadOp>(op))
      dump(pta, op->emitRemark("load "), load.getAddr());
    else if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
      dump(pta, op->emitRemark("store "), store.getAddr());
  });
}

void PointsToDiagnosticPass::runOnOperation() {
  PointsToAnalysis &pta = getAnalysis<PointsToAnalysis>();
  getOperation()->walk([&](cir::FuncOp func) { dump(pta, func); });
}

std::unique_ptr<mlir::Pass> mlir::createPointsToDiagnosticPass() {
  return std::make_unique<PointsToDiagnosticPass>();
}

void reportSpecialMemberCaptures(const PointsToAnalysis &pta,
                                 llvm::StringRef passName,
                                 llvm::DenseSet<mlir::Operation *> *reported) {
  // A constructor or assignment whose object or argument the analysis takes
  // to escape, by the class it belongs to, so the cost of each is visible.
  for (cir::CallOp call : pta.capturingSpecialCalls) {
    if (reported && !reported->insert(call).second)
      continue;
    auto sm =
        mlir::cast<cir::FuncOp>(mlir::SymbolTable::lookupNearestSymbolFrom(
                                    call, call.getCalleeAttr()))
            .getCxxSpecialMemberAttr();
    mlir::Type record;
    if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(sm))
      record = ctor.getType();
    else if (auto assign = mlir::dyn_cast<cir::CXXAssignAttr>(sm))
      record = assign.getType();
    std::string recordName = "an unnamed class";
    if (auto rec = mlir::dyn_cast_or_null<cir::RecordType>(record))
      if (rec.getName())
        recordName = rec.getName().str();
    cir::emitOptimizationRemarkMissed(
        call, passName, cir::OptRejectReason::PtaSpecialMemberKeepsSource,
        "a constructor or assignment of '" + recordName +
            "' may keep the address of its object or of an argument (its "
            "body keeps it, or is not here and the class has no library "
            "role), so that object is taken to escape");
  }
}

void reportPointsToBailOut(const PointsToAnalysis &pta, mlir::Operation *op,
                           llvm::StringRef passName) {
  if (!pta.didBailOut())
    return;

  // Attached to what the analysis covered, not to a site: the bail-out is a
  // property of the whole analysis, and there is no one operation it is
  // about. That is the module, or -- for a consumer building the analysis per
  // function under PerFunction -- the function.
  if (mlir::isa<cir::FuncOp>(op)) {
    cir::emitOptimizationRemarkMissed(
        op, passName, cir::OptRejectReason::PtaBudgetExceeded,
        "the points-to analysis exceeded its budget on this function and fell "
        "back to treating every object in it as escaped; the per-site rejects "
        "this pass reports for this function describe the analysis giving up, "
        "not the code");
    return;
  }
  cir::emitOptimizationRemarkMissed(
      op, passName, cir::OptRejectReason::PtaBudgetExceeded,
      "the points-to analysis exceeded its budget on this module and fell "
      "back to treating every object as escaped; the per-site rejects this "
      "pass reports for this translation unit describe the analysis giving "
      "up, not the code");
}

void cir::collectPointsToAnalysisAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-points-to-analysis";
  // An analysis transforms nothing, so `applied` stays 0 and the buckets below
  // do not partition a candidate population the way a pass's rejects do. They
  // are a health report: nonzero means some consumer of this TU was answering
  // from a degraded analysis.
  agg.applied = 0;
  cir::addOptReject(agg, NumPTABailOutFunctionOperations,
                    cir::OptRejectReason::PtaBudgetExceeded);
  cir::addOptReject(agg, NumPTABailOutSolverIterations,
                    cir::OptRejectReason::PtaBudgetExceeded);
  cir::addOptReject(agg, NumPTABailOutFunctionSolverWork,
                    cir::OptRejectReason::PtaBudgetExceeded);
  cir::addOptReject(agg, NumPTAPointsToSetClamped,
                    cir::OptRejectReason::PtaBudgetExceeded);
  out.push_back(std::move(agg));
}
