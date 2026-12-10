//===- RefcountOpt.h - eliminate redundant refcount pairs -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_REFCOUNTOPT_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_REFCOUNTOPT_H

#include "LiveObjectAnalysis.h"
#include "PassDetail.h"
#include "clang/AST/ASTContext.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringRef.h"

#include <optional>

#define DEBUG_TYPE "cir-refcount-opt"
// The statistics are defined in RefcountOpt.cpp; RefcountOptAggregates.cpp
// defines the aggregate phase's own.

namespace mlir {
#define GEN_PASS_DEF_REFCOUNTOPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

using namespace cir;
using namespace mlir;

// The refcounted types the pass recognizes, the read-only accessors and the
// sink containers are decided in CIRGen (CIRGenRefcountedMember.cpp) and
// reach the pass as the `cir.refcounted_member` attribute on each callee.

struct RefcountOptPass : public mlir::impl::RefcountOptBase<RefcountOptPass> {
protected:
  clang::ASTContext *astCtx = nullptr;
  mlir::ModuleOp theModule;
  mlir::SymbolTable *symTable = nullptr;

  //--- Cross-function analysis cache ---
  // Per-function summary: which parameters are "guaranteed" (only read through
  // and destroyed, never stored/escaped/returned).
  //
  // sinkParams is a relaxation of guaranteedParams: a parameter is a "sink
  // param" if its uses are all either guaranteed-style (reads, transparent
  // casts, dtor, transitive guaranteed/sink calls) OR move-into-known-sink
  // declarations such as `std::vector::push_back(T&&)`,
  // `std::vector::emplace_back(...)`, container `insert(T&&)` rvalue
  // overloads, etc. A sink param TAKES OWNERSHIP of the value passed in.
  // Eliminating a copy whose only intervening use is a sink-param call is
  // safe ONLY when the source object is provably dead after that call —
  // otherwise the move-from inside the sink chain would leave the caller
  // with a moved-from object that gets observed (the unsafe pando loop
  // pattern: `for (auto& staleField : *this) { builder.add(staleField); }`).
  struct FunctionSummary {
    llvm::SmallVector<bool> guaranteedParams;
    llvm::SmallVector<bool> sinkParams;
    bool analyzed = false;
  };
  llvm::DenseMap<cir::FuncOp, FunctionSummary> summaryCache;
  // Track functions currently being analyzed to prevent infinite recursion
  // in the transitive guaranteed parameter check.
  llvm::DenseSet<cir::FuncOp> analyzingFuncs;
  // Whether a function may run an owner observer (use_count, owner_before,
  // weak_ptr construction, shared_from_this, ...), directly or through a
  // callee defined in the module.
  // Indexed by `unseenObserves`.
  llvm::DenseMap<cir::FuncOp, bool> observesOwnersCache[2];
  bool mayObserveOwners(cir::FuncOp func, bool unseenObserves = false);
  bool callMayObserveOwners(mlir::Operation *call);
  // Whether a function only changes a count by one; see countChangeOnly().
  struct CountChange {
    bool proven = false;
    // The count it updates is in its first argument's object.
    bool updatesSelf = false;
    // The fields it and its callees update, as record type and member index.
    llvm::SmallVector<std::pair<mlir::Type, unsigned>, 2> fields;
  };
  llvm::DenseMap<std::pair<mlir::Operation *, unsigned>, CountChange>
      countChangeCache;
  // The fields the proven count updates write, as record type and member
  // index.
  llvm::DenseSet<std::pair<mlir::Type, unsigned>> countFields;
  CountChange countChangeOnly(cir::FuncOp func, bool decrement, unsigned depth);
  // With a missed remark when not proven.
  bool countChangesProven(cir::CallOp copyCall,
                          llvm::ArrayRef<cir::CallOp> dtorCalls);
  bool countChangesProvenQuiet(cir::CallOp copyCall,
                               llvm::ArrayRef<cir::CallOp> dtorCalls);
  // Whether `op` addresses one of countFields.
  bool readsCountField(mlir::Operation *op);
  // The records whose count field can be read other than through their
  // proven count updates; see computeCountExposure().
  llvm::DenseSet<mlir::Type> exposedCountRecords;
  void computeCountExposure(mlir::Operation *root);
  // Whether `func` calls a function that can return twice (setjmp, ...).
  llvm::DenseMap<mlir::Operation *, bool> returnsTwiceCache;
  bool functionCallsReturnsTwice(cir::FuncOp func);
  // Set by sourceModifiedBetween() when a call in the window may observe the
  // owners of an object; the reject remark then says so.
  bool windowMayObserveOwners = false;
  void emitWindowRejectRemark(cir::CallOp copyCall);
  // Operations sourceModifiedBetween() does not count in the window: while
  // borrowThroughMoves() checks a copy, the moves between the handles the
  // copy's reference travels through and those handles' destructors. They
  // only touch those local handles, and none releases.
  llvm::SmallPtrSet<mlir::Operation *, 8> windowExempt;

public:
  RefcountOptPass() = default;

  //--- Detection, from each callee's cir.refcounted_member attribute --------

  // Detection: is this call a copy constructor for any registered refcounted
  // smart pointer type?
  bool isRefcountedCopy(cir::CallOp call);

  // Detection: is this call a move constructor for any registered refcounted
  // smart pointer type? (CXXCtorAttr with CtorKind::Move on a refcounted
  // record.) Pando's ubiquitous "consume by value" sink pattern
  // (`void f(T x) { ...; sink(std::move(x)); }`) materializes its
  // pass-by-value parameter via a move ctor whose source is the parameter's
  // local alloca; recognizing the move ctor as a "transferred" use lets the
  // analysis see through that pattern.
  bool isRefcountedMove(cir::CallOp call);

  // Detection: is this call a destructor for any registered refcounted smart
  // pointer type?
  bool isRefcountedDtor(cir::CallOp call);

  // Detection: is this call a member that moves the reference out of its
  // object into the handle it returns (role `move_out`, e.g.
  // `std::move(ref).assert_nonnull()`)?
  bool isRefcountedMoveOut(cir::CallOp call);

  // Find the destructor call for the given copy destination alloca,
  // looking through base_class_addr and bitcast casts.
  cir::CallOp findMatchingDtor(mlir::Value dstAlloca);

  // Find ALL destructor calls for the given copy destination alloca
  // (handles exception paths with multiple dtors).
  llvm::SmallVector<cir::CallOp, 2> findAllMatchingDtors(mlir::Value dstAlloca);

  // Phase 2: is this CallOp use a const read-only accessor on a recognized
  // refcounted smart pointer (operator*, operator->, get)?
  bool isSmartPtrReadAccessor(cir::CallOp call);
  bool isSmartPtrReadAccessor(cir::TryCallOp call);

  // Helper: check if a call-like op (CallOp or TryCallOp) is a read accessor.
  template <typename CallLikeOp>
  bool isSmartPtrReadAccessorImpl(CallLikeOp call);

  // Check if an operation is a transparent pointer cast
  // (base_class_addr or bitcast).
  bool isTransparentPtrCast(mlir::Operation *op);

  // True when `ptr` strips through transparent casts to a standalone
  // cir.alloca. A subobject root (cir.get_member, loaded pointer, ...) means
  // the enclosing object can read/write/destroy the member through uses this
  // pass never sees, so no copy/dtor pair on it is analyzable here.
  bool copyDestIsStandaloneAlloca(mlir::Value ptr);

  // Cross-function: check if a call-like op use is to a callee whose
  // corresponding parameter is "guaranteed-safe" (only read through,
  // never stored/escaped). If so, passing a refcounted copy is safe.
  template <typename CallLikeOp>
  bool isGuaranteedCallUse(CallLikeOp call, unsigned operandIdx);

  // Cross-function: check if a call-like op use is to a callee whose
  // corresponding parameter is a "sink param" — one that consumes the
  // value (guaranteed uses + transitive moves into known stdlib container
  // sinks like vector::push_back(T&&)). Unlike `isGuaranteedCallUse`,
  // accepting a sink call use at the elimination site REQUIRES that the
  // source be provably dead after the call (verified separately).
  template <typename CallLikeOp>
  bool isSinkCallUse(CallLikeOp call, unsigned operandIdx);

  // Mangled-name pattern check: is this callee a "consume by-value sink"
  // declaration (e.g. `vector::push_back(T&&)`, `vector::emplace_back(T&&...)`,
  // container `insert(T&&)`)? `operandIdx` is the operand of `call` that we
  // care about (must be the rvalue/value parameter, not the implicit `this`).
  // Returns true ONLY for OVERLOADS that take ownership of their parameter.
  // Specifically excludes: `push_back(const T&)` (copy-into-vector), const-ref
  // `insert` overloads, etc.
  template <typename CallLikeOp>
  bool isConsumeByValueSinkDecl(CallLikeOp call, unsigned operandIdx);

  // Widening detectors. Both are measurement-only:
  // they bump a counter and, under `emitMissedRemarks`, emit an ANALYSIS
  // remark carrying the payload the counter cannot (the callee's mangled name
  // / the record name). Neither influences any decision, and neither goes
  // through `emitMissedRemark` — a sink the whitelist declines is not itself a
  // reject (the caller still emits the real reject remark for the site), so
  // routing these through the missed funnel would double-count the reject
  // total against the per-site stream.

  // Record why the consume-by-value whitelist declined `call`. Always returns
  // false so it can be written as `return recordSinkMiss(...)` at each of the
  // whitelist's bail-outs.
  template <typename CallLikeOp>
  bool recordSinkMiss(CallLikeOp call, cir::OptRejectReason reason,
                      llvm::StringRef calleeName);

  // Type half, STATISTICS ONLY: `call` is a copy ctor that CIRGen marked as a
  // copyable owning pointer-like class missing from the registry (census
  // `unregistered_pointer_like`); count it and name it.
  void detectUnrecognizedRefcountedType(cir::CallOp call);

  // Type half: the counter index (RefcountFamily - 1) of the family whose
  // owner copy ctor this call is, or -1. `isRefcountedCopy` is this predicate's
  // boolean form; the index is what lets the caller bump the right per-type
  // candidate counter.
  int matchRefcountedTypeEntry(cir::CallOp call);

  // Sink half, defined-callee side: classify a callee the `sinkParams` summary
  // has an opinion about, and record it. `accepted` says which way the summary
  // went, so a known container entry point is counted whether it was taken or
  // declined — a bucket that only fills on failure cannot distinguish "never
  // occurs" from "always succeeds".
  template <typename CallLikeOp>
  void recordDefinedSinkUse(CallLikeOp call, cir::FuncOp calleeFunc,
                            bool accepted);

  // Source-liveness helper: returns true if every PTA pointee of `srcPtr`
  // is dead in the live-out set of `op`. Returns false (conservative) if
  // any pointee is `unknown` (untracked), or if any pointee is still live
  // after `op`. Used to gate the consume-by-value sink elimination path.
  bool isSourceDeadAfter(mlir::Value srcPtr, mlir::Operation *op,
                         PointsToAnalysis &pta,
                         LiveObjectAnalysis &liveObjects);

  // True when `aliases` (an alloca and its transparent casts) reach nothing
  // but the smart pointer's own special members, read accessors, loads,
  // stores into it and lifetime markers: no other code can name the object.
  bool isPrivateSlot(const llvm::SmallPtrSetImpl<mlir::Value> &aliases);

  // May a call to `func` write memory its caller can see? False only for a
  // defined function whose body stores to its own locals at most and calls
  // only read accessors and other such functions.
  bool calleeMayWriteMemory(cir::FuncOp func, unsigned depth = 0);
  llvm::DenseMap<mlir::Operation *, bool> mayWriteMemoryCache;

  // The parameter a defined function returns unchanged, if it returns one:
  // `downgrade(const Ref<T> &r) { return r; }`, std::move.
  std::optional<unsigned> returnedArgument(cir::FuncOp func,
                                           unsigned depth = 0);

  // Makes a refcounted copy whose source is what such a call returns copy
  // the call's argument instead, and erases the call once nothing else uses
  // it and its callee writes no memory, so the source is the object itself.
  void forwardReturnedArguments(mlir::Operation *op);

  // Check if the source may be modified between the copy ctor and the dtor:
  // stored to, passed to a call other than as `this` of a read accessor or
  // the source of a copy, or, when it is not a private slot, possibly
  // reached by any call. If so, redirecting reads from the copy to the
  // source would be incorrect.
  bool sourceModifiedBetween(cir::CallOp copyCall, cir::CallOp dtorCall,
                             mlir::Value srcPtr);

  // Does the storage of `obj` still exist when `dtorCall` runs?
  //
  // This is NOT the question LiveObjectAnalysis answers. That analysis is a
  // use-liveness dataflow -- GEN at reads, KILL at the definition -- so
  // "live at the dtor" means "read again after the dtor", and the last read
  // of a copy's source is normally the copy itself. Gating on liveness alone
  // therefore rejects the single most common shape in real code, `f(x)` where
  // `x` is not touched again, and only lets a copy through when the source
  // happens to be a reference parameter (whose pointee is `unknown`, and so
  // skipped). What the elimination actually requires is that the source is
  // not DESTROYED before the copy's destructor -- if it were, its reference
  // would be released early and the callee could be left holding a freed
  // pointee. That is a lifetime question, and CIR answers it structurally.
  //
  // Conservative by construction: only an alloca has a lifetime we can read
  // off the region tree, so anything else answers false.
  bool sourceOutlivesDtor(mlir::Value obj, cir::CallOp dtorCall);

  // Is the source destroyed BEFORE the copy is?
  //
  // Region containment describes the destructor C++ inserts at scope exit. It
  // says nothing about one run early -- an explicit `x.~T()` on a hand-managed
  // slot, say. Neither does liveness: the storage of such a slot is escaped,
  // so LiveObjectAnalysis reports it live long after the object in it is gone.
  // Liveness of storage is not validity of the object, so this has to be asked
  // separately, and unconditionally.
  bool sourceDestroyedBefore(mlir::Value srcPtr, cir::CallOp copyCall,
                             cir::CallOp dtorCall, PointsToAnalysis &pta);

  // Refcounted destructor calls per function, built once on first query.
  // The match below is on points-to objects rather than on SSA aliases,
  // because the destructor of a hand-managed slot reads the slot through its
  // own `cir.load` -- a different SSA value from the one the copy read, and
  // so invisible to a cast-following alias walk.
  llvm::DenseMap<mlir::Operation *, llvm::SmallVector<cir::CallOp, 8>>
      dtorCallsPerFunc;
  llvm::ArrayRef<cir::CallOp> getDtorCallsIn(cir::FuncOp func);

  // Every erasure this pass performs goes through here.
  //
  // dtorCallsPerFunc holds cir::CallOp handles to operations that are still in
  // the IR when they are cached. Erase one behind the cache's back and the next
  // query hands out a freed operation, which reads back as an assertion deep in
  // MLIR (getOperandStorage, isBeforeInBlock) far from the erasure that caused
  // it. Two such bugs were fixed by clearing the cache at the erase site, and
  // then a third appeared at an erase site nobody thought to update -- so the
  // invalidation belongs on the erasure itself, not on the caller remembering.
  void eraseOpAndInvalidate(mlir::Operation *op) {
    dtorCallsPerFunc.clear();
    op->erase();
  }

  // Is `srcPtr` the incoming value of a function parameter?
  //
  // The liveness gates skip a pointee of `unknown` on the grounds that
  // "parameters are always alive". That is true of a parameter and false of
  // everything else `unknown` covers -- an opaque call result, a global, a
  // slot whose lifetime the program manages by hand. Conflating the two lets
  // a copy be redirected onto storage that has already been destroyed. This
  // asks the structural question instead of reading it off `unknown`.
  bool sourceIsFunctionParameter(mlir::Value srcPtr);

  // Safety: is it safe to eliminate this copy/dtor pair?
  // Looks through transparent pointer casts to classify all transitive uses.
  bool isSafeToEliminate(cir::CallOp copyCall, cir::CallOp dtorCall,
                         PointsToAnalysis &pta,
                         LiveObjectAnalysis &liveObjects);
  bool isSafeToEliminate(cir::CallOp copyCall,
                         llvm::ArrayRef<cir::CallOp> dtorCalls,
                         PointsToAnalysis &pta,
                         LiveObjectAnalysis &liveObjects);

  // The source checks of a copy whose reads go to its source: the source is
  // neither modified nor destroyed from the copy to any of `dtorCalls`, and is
  // still alive at each. A failed check is reported as the copy's reject.
  bool sourceOutlivesCopy(cir::CallOp copyCall,
                          llvm::ArrayRef<cir::CallOp> dtorCalls,
                          PointsToAnalysis &pta,
                          LiveObjectAnalysis &liveObjects);

  // Transformation: erase the pair and fixup uses.
  void eliminatePair(cir::CallOp copyCall, cir::CallOp dtorCall);
  void eliminatePair(cir::CallOp copyCall,
                     llvm::ArrayRef<cir::CallOp> dtorCalls);

  // A copy whose reference is moved out -- by a move constructor or a
  // `move_out` member -- into other local handles that, like the copy, are
  // then only read: the copy borrows its source instead. It becomes a bitwise
  // copy, and the destructors of the copy and of every handle the reference
  // moved to are erased. The moves stay; they move a borrowed pointer.
  // Returns whether it did. A copy it declines stays: the pair checks would
  // redirect the move to the source, which the move would then empty.
  bool borrowThroughMoves(cir::CallOp copyCall, PointsToAnalysis &pta,
                          LiveObjectAnalysis &liveObjects);

  //--- Cross-function analysis and transformation ---

  // Check if a function parameter at paramIdx is "guaranteed-safe":
  // only used via read accessors and destroyed, never stored/escaped/returned.
  // When `sinkMode` is true, additionally accept sink-style call uses
  // (transitive guaranteed/sink + known consume-by-value sink declarations
  // like `vector::push_back(T&&)`). The result of the sink-mode call is
  // used to populate `FunctionSummary::sinkParams`. A SAFE elimination at
  // a caller using a sink-param call MUST be additionally gated by
  // source-liveness — `sinkParams` alone does not authorize elimination.
  bool isGuaranteedParameter(cir::FuncOp func, unsigned paramIdx,
                             bool sinkMode = false);

  // Get or compute the summary for a function.
  const FunctionSummary &getOrComputeSummary(cir::FuncOp func);

  //--- Phase 2: Multi-caller function cloning ---

  // Module-level cloning pass: for functions with guaranteed-safe parameters
  // that have a mix of optimizable and non-optimizable callers, clone the
  // function into a "guaranteed" variant (with the destructor removed for
  // the guaranteed parameter), redirect optimizable call sites to the clone,
  // and eliminate the copy+dtr at each redirected call site.
  void runModuleLevelCloning(PointsToAnalysis &pta,
                             LiveObjectAnalysis &liveObjects);

  // Maximum number of CIR operations in a function to be eligible for cloning.
  static constexpr unsigned MaxCloneSize = 500;

  // Emit a "rejected" remark on `op` when missed-remarks are enabled. The
  // text is prefixed with "refcount-opt: rejected: " to make it easy to grep
  // out in build logs and to keep it distinct from the existing positive
  // remark texts (which have specific test expectations).
  /// Record one rejection: bump the aggregate + per-reason counters, emit the
  /// [CIR-PASS-MISSED:...] per-site remark (always), and the legacy loc-only
  /// remark (only under -fclangir-emit-pass-remarks). `detail` is appended to
  /// the per-site message as " at <detail>" — used for the blocking-use
  /// description, which is the one thing the per-site record cannot re-derive.
  void emitMissedRemark(mlir::Operation *op, llvm::StringRef reason,
                        cir::OptRejectReason rejectReason,
                        llvm::TrackingStatistic *reasonCounter = nullptr,
                        llvm::StringRef detail = {});

  void runOnOperation() override final;
  void setASTContext(clang::ASTContext *astCtx);
  void setEnableXfuncClone(bool v) { enableXfuncClone = v; }
  void setEmitMissedRemarks(bool v) { emitMissedRemarks = v; }
  void setEvaluateOnly(bool v) { evaluateOnly = v; }
  void setAggregates(bool v) { aggregates = v; }

  // The aggregate phase (RefcountOptAggregates.cpp): borrow shared_ptr members
  // of local aggregates on the paths that discard the aggregate. Runs after the
  // pairs, when the `aggregates` option is set.
  void runAggregatePhase();

protected:
  // Evaluate-only (-fclangir-opt-evaluate-only): when
  // true the pass performs its full detection/classification (PointsToAnalysis,
  // LiveObjectAnalysis, every ALWAYS_ENABLED_STATISTIC counter, and the
  // applied/missed remarks) but SKIPS the IR-mutating steps (the refcount
  // inc/dec pair elimination and any cross-function clone materialization +
  // call-site redirection). Off by default ⇒ byte-identical to the transform.
  bool evaluateOnly = false;
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_REFCOUNTOPT_H
