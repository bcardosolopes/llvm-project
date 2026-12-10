//===- PointsToAnalysis.h - Points-to analysis for CIR -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_POINTSTOANALYSIS_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_POINTSTOANALYSIS_H

#include "mlir/IR/Operation.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Value.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/StringRef.h"
#include <optional>

using namespace cir;

// Points-to analysis class
struct PointsToAnalysis {
public:
  using PointsToSet = typename llvm::SmallSetVector<mlir::Value, 8>;

  // Configurable limits to prevent unbounded analysis on complex code.
  // The solver budget is measured in WORK UNITS -- one unit per use visited --
  // not in workset pops.
  //
  // Two things had to be fixed here and they pull in opposite directions.
  //
  // (1) A fixed cap is the wrong SHAPE. The workset is seeded with one entry
  // per
  //     alloca / global / function argument / allocation result, so the work is
  //     proportional to the module; a constant cap trips on large TUs before
  //     every value has been visited once and reports "solver too slow" for
  //     what is really "module too big". So the budget scales with the seed
  //     count.
  //
  // (2) A pop is NOT unit cost. Each pop iterates `ptr.getUses()` and
  // dispatches
  //     a handler per use, so bounding POPS bounds nothing: scaling the pop cap
  //     to 20x seeds produced app TUs that compiled for over an HOUR
  //     (against a 27-minute whole-app build with the old cap). Counting uses
  //     instead makes the budget mean the same thing whatever the graph shape.
  //
  // The numbers are calibrated against that measurement, not chosen in the
  // abstract: the old 10,000-pop cap corresponds to roughly 100k work units at
  // observed use counts, so that is the floor, and the absolute ceiling is 4x
  // it.
  // The compiled-in defaults. These stay `static constexpr` because OptKnobs'
  // registry table needs them as constant expressions -- and because a reader
  // asking "what does this cost out of the box?" should find one answer, not a
  // runtime value.
  static constexpr unsigned DefaultMinSolverWork = 100000;
  static constexpr unsigned DefaultSolverWorkPerValue = 32;
  static constexpr unsigned DefaultMaxSolverWorkAbsolute = 400000;
  static constexpr unsigned DefaultMaxPointsToSetSize = 100;
  // Per-FUNCTION operation budget. The analysis is anchored at module scope, so
  // this must be measured against the worst single function, not the module
  // total -- see exceedsComplexityLimit().
  static constexpr unsigned DefaultMaxFunctionOperations = 5000;
  // Whole-module short circuit. Bounds total work on a pathological TU before
  // the constraint graph is built, which the per-function budget alone does
  // not: N moderate functions can each be under budget while N is large.
  static constexpr unsigned DefaultMaxModuleOperations = 200000;
  // Solve each function as its own problem instead of the whole module as one
  // (0 = off). See runPerFunction().
  static constexpr unsigned DefaultPerFunction = 0;

  // The EFFECTIVE budgets for this instance, seeded from the defaults above and
  // overridden by `cir.opt_knobs` on the module (see OptKnobs.h). They keep the
  // original names on purpose: every use site reads exactly as it did when
  // these were constants, so the diff is confined to this declaration and the
  // one place that assigns them.
  //
  // Deliberately NOT static. A cap that is global mutable state cannot be
  // varied per compilation and cannot be tested without leaking between cases.
  unsigned MinSolverWork = DefaultMinSolverWork;
  unsigned SolverWorkPerValue = DefaultSolverWorkPerValue;
  unsigned MaxSolverWorkAbsolute = DefaultMaxSolverWorkAbsolute;
  unsigned MaxPointsToSetSize = DefaultMaxPointsToSetSize;
  unsigned MaxFunctionOperations = DefaultMaxFunctionOperations;
  unsigned MaxModuleOperations = DefaultMaxModuleOperations;
  unsigned PerFunction = DefaultPerFunction;

protected:
  // Working set for solver.
  llvm::SetVector<mlir::Value> workset;

  // Base operation.
  mlir::Operation *op;

  // Cached symbol table for O(1) lookups. Held by value: it used to be a
  // pointer into a local of runOnOperation(), which left it dangling the moment
  // that function returned -- and dangling in every copy of the analysis, since
  // copying the pointer does not copy what it pointed at.
  std::optional<mlir::SymbolTable> symTable;

  // A table the caller owns and keeps alive, used instead of building one.
  // Building it walks every symbol of the module, so an analysis constructed
  // per function must not: on a whole-library module that one walk per
  // function made a 37-second pass take over 18 minutes.
  mlir::SymbolTable *sharedSymTable = nullptr;

  // Whether the analysis bailed out conservatively for the WHOLE module.
  bool bailedOut = false;

  // Functions the per-function budget rejected, when the rest of the module was
  // still analyzed. Giving up is per function because the budget is: one
  // oversized function used to set `bailedOut` and cost every other function in
  // the TU its analysis. Objects inside these are never initialized, so
  // escaped() must answer conservatively for them -- see escaped().
  //
  // Empty whenever `bailedOut` is set: the two are alternatives, not layers.
  llvm::DenseSet<mlir::Operation *> bailedFunctions;

  // Under PerFunction, whether the unit of operations outside every function
  // gave up. Its values were never merged, so escaped() and hasEvidenceFor()
  // answer conservatively for any value with no enclosing function.
  bool residualBailedOut = false;

  // Keys whose points-to set outgrew MaxPointsToSetSize and was collapsed to
  // `unknown`. A clamped set is saturated: further unions into it are no-ops,
  // which is what stops the slot from being re-queued forever.
  llvm::DenseSet<mlir::Value> valClamped;
  llvm::DenseSet<mlir::Value> memClamped;

public:
  // Opt-in modelling precision; see -cir-pta-model-memset and
  // -cir-pta-dtor-this-no-escape in PointsToAnalysis.cpp. Each field is ORed
  // with its command-line option.
  struct Precision {
    bool modelMemset = false;
    bool dtorThisNoEscape = false;
  };

  // MLIR Analysis interface.
  PointsToAnalysis(mlir::Operation *op);
  // A consumer that needs more precision than the command line asks for
  // (dead-moved-from-dtor's escape gate) builds its own instance.
  // `moduleSymbols` may be null; when set it must outlive the analysis.
  PointsToAnalysis(mlir::Operation *op, mlir::SymbolTable *moduleSymbols,
                   Precision precision);
  // As above, and `argNotCaptured(call, i)` true says the callee of `call`
  // keeps no copy of its argument `i`: the address does not escape through
  // that call, though what the object points to still may, and the callee may
  // still write to the object. Consulted only while the analysis runs, inside
  // this constructor. dead-moved-from-dtor's interprocedural escape gate
  // passes the callees its summaries prove only move from a parameter.
  PointsToAnalysis(
      mlir::Operation *op, mlir::SymbolTable *moduleSymbols,
      Precision precision,
      llvm::function_ref<bool(mlir::Operation *, unsigned)> argNotCaptured);
  // Analyze `op` -- typically one function -- resolving callees through
  // `moduleSymbols`, which must outlive the analysis.
  PointsToAnalysis(mlir::Operation *op, mlir::SymbolTable &moduleSymbols);
  void runOnOperation();

  // Whether `cir.opt_knobs` on the module enclosing `op` asks for the
  // PerFunction strategy. A consumer that only queries one function at a time
  // can then build the analysis per function and drop it before the next,
  // keeping one function's state alive instead of the whole module's.
  static bool solvesPerFunction(mlir::Operation *op);

  // Overwrite the effective budgets from `cir.opt_knobs` on the enclosing
  // module. Must run BEFORE runOnOperation(): the first thing that consults a
  // budget is the complexity pre-check, which runOnOperation() performs
  // immediately.
  void applyKnobs();

  // Non-copyable. The analysis is owned by the AnalysisManager and every
  // consumer takes it by reference; a copy duplicates the whole solver state
  // (two DenseMaps of points-to sets plus the symbol table) for nothing, and
  // `auto x = getAnalysis<PointsToAnalysis>()` makes that copy silently. Making
  // it a compile error is what keeps the by-value form from coming back.
  PointsToAnalysis(const PointsToAnalysis &) = delete;
  PointsToAnalysis &operator=(const PointsToAnalysis &) = delete;

  // Track the slot(s) pointed to by a given value.
  llvm::DenseMap<mlir::Value, PointsToSet> valPointsTo;

  // Track the slot(s) pointed to by a given slot.
  llvm::DenseMap<mlir::Value, PointsToSet> memPointsTo;

  // Unknown pointer is represented by the NULL value.
  mlir::Value unknown();

  // Queries if the given object escaped.
  bool escaped(mlir::Value obj);

  // Whether the analysis exceeded limits and conservatively bailed out.
  bool didBailOut() const { return bailedOut; }

  // Did the analysis actually reason about `val`?
  //
  // This has to be asked, and it was not. When the analysis surrenders -- for
  // the module, or for one function over MaxFunctionOperations -- the values
  // it gave up on are simply absent from valPointsTo, and `valPointsTo[val]`
  // hands the consumer an EMPTY set. Every consumer reads an empty set as
  // "points at nothing", which is the most permissive answer there is:
  // MoveOpt's unknown-pointee, self-assignment and escape gates all pass
  // vacuously, and LiveObjectAnalysis::isLastUse finds no live pointee and
  // reports a last use. So a surrendered function had every copy in it turned
  // into a move, on no evidence at all. "I gave up" must not read as "nothing
  // points anywhere".
  bool hasEvidenceFor(mlir::Value val);

  // Whether the points-to set of `val`, respectively the set of objects the
  // memory of slot `obj` points to, was clamped.
  //
  // A consumer cannot tell this from the set itself, and the difference
  // matters: an honest `{unknown}` says "this points somewhere we do not
  // model" -- a function parameter, say -- while a clamped `{unknown}` says
  // "this pointed at more objects than we were willing to name, and we threw
  // the names away". Passes that read `unknown` as a benign special case
  // (RefcountOpt treats it as a parameter, and so as always live) have to
  // reject the second one instead.
  bool valSetClamped(mlir::Value val) const { return valClamped.contains(val); }
  bool memSetClamped(mlir::Value obj) const { return memClamped.contains(obj); }

  // Resolve the direct callee of `call` through the cached symbol table.
  // Returns a null FuncOp for an indirect call, for an unresolvable symbol, or
  // when no symbol table could be built. Because the table is held by value,
  // this keeps working in a copy of the analysis and after the scope that
  // built the analysis is gone.
  cir::FuncOp lookupDirectCallee(cir::CallOp call);

  // The copy and move calls whose source the analysis takes to escape
  // because the special member may keep its address.
  llvm::SmallVector<cir::CallOp> capturingSpecialCalls;

protected:
  // Data flow initialization.
  void initialize(mlir::Operation *op);

  // The PerFunction strategy: one solve per function, results merged.
  void runPerFunction();

  // Mark all tracked objects as escaped (conservative bail-out).
  void markAllEscaped();

  // Mark the given objects as escaped.
  void escapeAll(const PointsToSet &objs);

  // Clamp a points-to set if it exceeds MaxPointsToSetSize.
  void clampPointsToSet(PointsToSet &set);

  // Union `src` into `map[key]`, clamping and recording the result if it
  // outgrows the budget. Returns whether the set changed, i.e. whether the
  // caller should re-queue `key`.
  bool unionInto(llvm::DenseMap<mlir::Value, PointsToSet> &map,
                 llvm::DenseSet<mlir::Value> &clamped, mlir::Value key,
                 const PointsToSet &src);
  bool unionIntoVal(mlir::Value val, const PointsToSet &src) {
    return unionInto(valPointsTo, valClamped, val, src);
  }
  bool unionIntoMem(mlir::Value obj, const PointsToSet &src) {
    return unionInto(memPointsTo, memClamped, obj, src);
  }

  // Check if a function exceeds the operation complexity limit. Populates
  // `bailedFunctions` with the individually-oversized functions and returns
  // true only when the WHOLE module must be surrendered.
  bool exceedsComplexityLimit(mlir::Operation *op);

  // True when `op` sits inside a function `bailedFunctions` rejected.
  bool inBailedFunction(mlir::Operation *op) const;

  // Data flow solver.
  void handleStore(mlir::Value ptr, mlir::Value val);
  void handleLoad(mlir::Value val, mlir::Value ptr);
  void handleMove(mlir::Value dst, mlir::Value ptr);
  void handleCopy(mlir::Value dst, mlir::Value ptr);
  void handleDataFlow(mlir::Value res, mlir::Value ptr);
  bool handleSpecialCall(cir::CallOp call);
  // What a function does with the address its parameter points to.
  enum class Capture { None, Returned, Kept };
  llvm::DenseMap<std::pair<mlir::Operation *, unsigned>, Capture>
      paramCapturedCache;
  Capture paramCaptured(cir::FuncOp func, unsigned paramIdx, unsigned depth);
  Capture valueCaptured(cir::FuncOp func, mlir::Value root, unsigned depth);
  llvm::DenseMap<mlir::Operation *, bool> heldPointersKeptCache;
  bool heldPointersKept(cir::FuncOp func, unsigned depth);
  llvm::DenseMap<mlir::Operation *, Capture> returnSlotCapturedCache;
  Capture returnSlotCaptured(cir::FuncOp func, unsigned depth);
  bool roleRecordsComputed = false;
  llvm::DenseSet<mlir::Type> roleRecords;
  bool recordHasLibraryRole(cir::RecordType record);
  bool handleDestructor(cir::CallOp call);
  bool modelMemset = false;
  bool dtorThisNoEscape = false;
  llvm::function_ref<bool(mlir::Operation *, unsigned)> argNotCaptured;
  void handleCall(cir::CallOp call);
  void handleTryCall(cir::TryCallOp tryCall);
  void handleUse(mlir::OpOperand &use);
  void solve();
};

// The points-to analysis that answers for the code around an operation: the
// module's, or -- under PerFunction, for a consumer that builds it lazily --
// the enclosing function's.
using PointsToAnalysisFor =
    llvm::function_ref<PointsToAnalysis &(mlir::Operation *)>;

// Report, once per pass run, that the points-to analysis gave up on this
// module. No-op when it did not.
//
// A bail-out is silent otherwise: the analysis answers "everything escapes" and
// each consumer turns that into its own per-site reject reason, so a bailed-out
// translation unit shows up as a blocker histogram that looks like a property
// of the code and is really a property of the budget. This puts one missed
// remark on the module saying so, under the calling pass's name, so a
// -Rpass-missed reader and the aggregate harvest can tell the two apart.
//
// It is deliberately NOT a per-site reject: the consuming pass keeps running.
// Several of them (dead-moved-from-dtor's use enumeration, vector-reserve's
// syntactic alloca walk) are only partly points-to-driven and still fire
// correctly on a bailed-out module, so skipping them would trade a reporting
// gap for lost optimizations. For the same reason this bumps no per-pass reject
// counter, and the per-pass "applied + Σ rejects == candidates" tallies are
// unaffected; the three PointsToAnalysis budget counters carry the aggregate
// signal instead.
// Emits a missed remark under `passName` at every copy or move call whose
// source `pta` takes to escape because the special member may keep its
// address, naming the class. `reported` skips calls already reported by
// another analysis the pass built.
void reportSpecialMemberCaptures(
    const PointsToAnalysis &pta, llvm::StringRef passName,
    llvm::DenseSet<mlir::Operation *> *reported = nullptr);

void reportPointsToBailOut(const PointsToAnalysis &pta, mlir::Operation *op,
                           llvm::StringRef passName);

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_POINTSTOANALYSIS_H
