//===- FunctionDevirt.h - devirtualize std::function/function_ref *- C++
//-*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_FUNCTIONDEVIRT_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_FUNCTIONDEVIRT_H

#include "PassDetail.h"
#include "StdHelpers.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/Twine.h"

namespace mlir {
#define GEN_PASS_DEF_FUNCTIONDEVIRT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

using namespace cir;
using namespace mlir;

struct FunctionDevirtPass
    : public mlir::impl::FunctionDevirtBase<FunctionDevirtPass> {
protected:
  clang::ASTContext *astCtx = nullptr;
  mlir::ModuleOp theModule;
  mlir::SymbolTable *symTable = nullptr;

  //--- IPA: per-function summary cache ---
  // Tracks which parameters are "invoke-only" (only used via operator() and
  // destructor calls on the std::function parameter, never stored/returned/
  // passed to another function).
  struct IPAFuncSummary {
    // For each parameter index, true if the parameter is a std::function
    // that is only invoked (and destructed), never stored/returned/escaped.
    llvm::SmallVector<bool> devirtualizableParams;
    bool analyzed = false;
  };
  // Keyed on (function, family) -- see getOrComputeIPASummary. The int is -1
  // for std::function and the ExtraCallableFamily value otherwise.
  using IPASummaryKey = std::pair<cir::FuncOp, int>;
  llvm::DenseMap<IPASummaryKey, IPAFuncSummary> ipaSummaryCache;
  // Track functions currently being analyzed to prevent infinite recursion.
  llvm::DenseSet<IPASummaryKey> ipaAnalyzingFuncs;

  //--- IPA: clone-budget bookkeeping ---
  // Counts of clones created so far, keyed by the *original* callee symbol
  // name (so multiple specializations of the same callee share one budget).
  llvm::StringMap<unsigned> clonesPerFunction;
  // Total number of clones created across the module.
  unsigned totalClonesCreated = 0;

  //--- Evaluate-only (-fclangir-opt-evaluate-only) state ---
  // When true, the pass runs all detection/classification (matcher, callee
  // resolution, param analysis, per-reason rejection counters + missed remarks)
  // and records every *applied* firing (NumDevirtIntra/NumIPADevirt + applied
  // remark), but performs NO IR mutation (no intra call rewrite, no IPA clone
  // materialization / call-site redirection).
  bool evaluateOnly = false;

  // Evaluate-only mirror of the IPA clone cache + clone-budget bookkeeping.
  // Simulated (never materialized) so wouldSpecialize() reproduces
  // cloneAndSpecialize's fire/no-fire decision exactly without cloning.
  llvm::StringSet<> evalWouldCloneNames;
  llvm::StringMap<unsigned> evalClonesPerFunction;
  unsigned evalTotalClones = 0;

public:
  FunctionDevirtPass() = default;

  // --- std::function detection ---
  bool isStdFunctionAlloca(cir::AllocaOp alloca);
  bool isStdFunctionConvertingCtor(cir::CallOp call);
  bool isStdFunctionMemberCall(cir::CallOp call);
  bool isStdFunctionMemberCall(cir::TryCallOp call);
  bool isStdFunctionInvocation(cir::CallOp call);
  bool isStdFunctionInvocation(cir::TryCallOp call);

  // --- llvm::function_ref detection ---
  bool isFunctionRefAlloca(cir::AllocaOp alloca);
  bool isFunctionRefConvertingCtor(cir::CallOp call);
  bool isFunctionRefMemberCall(cir::CallOp call);
  bool isFunctionRefMemberCall(cir::TryCallOp call);
  bool isFunctionRefInvocation(cir::CallOp call);
  bool isFunctionRefInvocation(cir::TryCallOp call);

  // folly::Function and std::move_only_function own their payload (the
  // inline-buffer gate applies); folly::FunctionRef is non-owning (no payload,
  // like llvm::function_ref).
  enum class ExtraCallableFamily {
    FollyFunction,
    FollyFunctionRef,
    MoveOnlyFunction,
  };

  // Where an IPA-devirtualizable parameter's payload lives. An unset family
  // means std::function -- the original IPA path, whose payload sits at the
  // start of the object. A widened owning family carries the byte offset of
  // its inline buffer instead, because that is where its converting ctor
  // placement-new'd the payload.
  struct CallablePlacement {
    std::optional<ExtraCallableFamily> family;
    cir::FuncOp callableOp;
    bool freeFunction = false;
    std::optional<unsigned> bufferOffset;
  };

  // --- Callable extraction ---
  // Every operator() the converting ctor's payload declares, as emitted
  // functions. A caller that can see the dispatch site picks by signature;
  // getCallableOperator is for the callers that cannot, and declines when the
  // payload has an overload set rather than guessing one.
  void collectCallableOperators(cir::CallOp ctorCall,
                                llvm::SmallVectorImpl<cir::FuncOp> &out);
  cir::FuncOp getCallableOperator(cir::CallOp ctorCall);
  bool isStatelessLambda(cir::CallOp ctorCall);

  // Why a converting ctor's payload is (not) provably resident in the
  // callable's small-buffer storage. The gate is deliberately narrow --
  // trivially copyable AND trivially destructible AND fits -- because a past
  // miscompile came from accepting a payload layout that did not actually fit
  // the buffer. Widening coverage means teaching new layouts, never relaxing
  // this.
  enum class SBOResidency {
    Yes,
    NotTriviallyCopyable,
    NotTriviallyDestructible,
    UnknownOrTooLarge,
  };
  // Classify only. This deliberately does NOT bump a counter or emit a remark:
  // the caller owns the reject so each rejected site produces exactly one
  // counter bump and exactly one missed remark. (Before, this
  // helper reported the two triviality verdicts itself *and* the callers
  // reported the reject again, double-counting those sites in both layers.)
  SBOResidency classifySBOResidency(cir::CallOp ctorCall);

  // --- Safety (syntactic analysis) ---
  bool hasEscaped(cir::AllocaOp fnAlloca);
  bool hasExactlyOneConvertingCtor(cir::AllocaOp fnAlloca,
                                   cir::CallOp &outCtorCall);

  // --- function_ref safety ---
  bool hasEscapedFunctionRef(cir::AllocaOp fnAlloca);
  bool hasExactlyOneConvertingCtorFunctionRef(cir::AllocaOp fnAlloca,
                                              cir::CallOp &outCtorCall);

  // --- absl::AnyInvocable detection ---
  bool isAnyInvocableAlloca(cir::AllocaOp alloca);
  bool isAnyInvocableConvertingCtor(cir::CallOp call);
  bool isAnyInvocableMemberCall(cir::CallOp call);
  bool isAnyInvocableMemberCall(cir::TryCallOp call);
  bool isAnyInvocableInvocation(cir::CallOp call);
  bool isAnyInvocableInvocation(cir::TryCallOp call);

  // --- absl::AnyInvocable safety ---
  bool hasEscapedAnyInvocable(cir::AllocaOp fnAlloca);
  bool hasExactlyOneConvertingCtorAnyInvocable(cir::AllocaOp fnAlloca,
                                               cir::CallOp &outCtorCall);

  // --- Transformation ---
  void transform(cir::CallOp invokeCall, cir::AllocaOp fnAlloca,
                 cir::FuncOp callableOp);
  void transform(cir::TryCallOp invokeCall, cir::AllocaOp fnAlloca,
                 cir::FuncOp callableOp);

  // --- function_ref transformation ---
  void transformFunctionRef(cir::CallOp invokeCall, cir::AllocaOp fnAlloca,
                            cir::CallOp ctorCall, cir::FuncOp callableOp);
  void transformFunctionRef(cir::TryCallOp invokeCall, cir::AllocaOp fnAlloca,
                            cir::CallOp ctorCall, cir::FuncOp callableOp);

  // --- absl::AnyInvocable transformation ---
  void transformAnyInvocable(cir::CallOp invokeCall, cir::AllocaOp fnAlloca,
                             cir::FuncOp callableOp);
  void transformAnyInvocable(cir::TryCallOp invokeCall, cir::AllocaOp fnAlloca,
                             cir::FuncOp callableOp);

  // --- IPA: interprocedural devirtualization ---
  // Check if a std::function parameter at paramIdx is "devirtualizable":
  // only invoked via operator() and destructed, never stored/returned/escaped.
  bool isDevirtualizableParameter(cir::FuncOp func, unsigned paramIdx,
                                  std::optional<ExtraCallableFamily> family);

  // Is `op` a member call / an operator() call on the callable family in
  // question? An unset family means std::function.
  bool isCallableMemberCall(mlir::Operation *op,
                            std::optional<ExtraCallableFamily> family);
  bool isCallableInvocation(mlir::Operation *op,
                            std::optional<ExtraCallableFamily> family);

  // Get or compute the IPA summary for a function, for one callable family.
  // Devirtualizability is a property of (function, family): the same parameter
  // is invoke-only or not depending on whose member calls count as inert.
  const IPAFuncSummary &
  getOrComputeIPASummary(cir::FuncOp func,
                         std::optional<ExtraCallableFamily> family);

  // One IPA candidate: a call whose argument is a callable built from a known
  // payload, handed to a callee that only invokes it.
  struct IPADevirtTarget {
    mlir::Operation *callSite; // The call to the callee (CallOp or TryCallOp)
    cir::FuncOp callee;
    unsigned paramIdx;           // Which parameter holds the callable
    cir::CallOp ctorCall;        // The converting constructor call
    CallablePlacement placement; // What the payload is and where it lives
  };

  // THE payload gate, shared by the intra rewrite and by IPA: is this object's
  // payload provably where the library put it, and can this pass address it?
  // Charges `reject` and returns false when not. Everything that widens
  // coverage goes through here, so no caller can accidentally hold a weaker
  // proof than another.
  bool proveFamilyPlacement(
      ExtraCallableFamily family, cir::AllocaOp alloca, cir::CallOp ctorCall,
      CallablePlacement &out,
      llvm::function_ref<void(llvm::TrackingStatistic *, cir::OptRejectReason,
                              const llvm::Twine &)>
          reject);

  // One IPA candidate on a widened owning family.
  void analyzeFamilyIPASite(mlir::Operation *callSite, cir::FuncOp callee,
                            unsigned paramIdx, cir::AllocaOp fnAlloca,
                            ExtraCallableFamily family,
                            llvm::SmallVectorImpl<IPADevirtTarget> &ipaTargets);

  // Clone a callee with a devirtualizable std::function parameter replaced
  // by direct calls to the known callable. Returns the cloned FuncOp.
  cir::FuncOp cloneAndSpecialize(cir::FuncOp callee, unsigned paramIdx,
                                 CallablePlacement &placement,
                                 cir::CallOp callerCtorCall);

  // Run the interprocedural devirtualization phase.
  void runIPAPhase();

  // Evaluate-only helper: record an *applied* intra devirtualization (bump
  // NumDevirtIntra + emit the applied remark on the original invoke op) without
  // mutating IR. Mirrors the counter/remark emitted at the end of transform().
  void recordIntraDevirtApplied(mlir::Operation *invokeOp,
                                llvm::StringRef message);

  // Evaluate-only mirror of cloneAndSpecialize's fire/no-fire decision: applies
  // the clone-cache lookup + per-function/per-module clone-budget caps (with
  // their reject counters + missed remarks) WITHOUT materializing a clone.
  // Returns true iff a real run would have created-or-reused a specialization.
  bool wouldSpecialize(cir::FuncOp callee, unsigned paramIdx,
                       CallablePlacement &placement,
                       cir::CallOp callerCtorCall);

  //===--------------------------------------------------------------------===//
  // The callable families beyond std::function.
  //
  // One funnel per family, charged per invocation site, and a transform for
  // the sites that clear it. Each family gets its OWN payload gate: a past
  // miscompile came from accepting a payload layout that did not fit the small
  // buffer, so teaching a layout means proving where that layout puts the
  // payload, never loosening another family's proof.
  //===--------------------------------------------------------------------===//

  // An object of one of those families whose dispatch this pass can rewrite:
  // it has exactly one converting ctor, does not escape, its payload's
  // operator() resolved, and the payload is provably where the library puts it.
  struct ExtraCallableTarget {
    // One dispatch site, paired with the operator() overload THAT site calls:
    // a functor payload can declare several, and only the site's argument
    // types say which.
    struct Site {
      mlir::Operation *invoke;
      cir::FuncOp callableOp;
    };

    ExtraCallableFamily family;
    cir::AllocaOp alloca;
    cir::CallOp ctorCall;
    // A plain function-pointer payload: the callable is the target function
    // itself and the direct call takes no `this`.
    bool freeFunction;
    // Byte offset of the inline buffer inside the object, for the owning
    // families. Unset for the non-owning family, which points at the referent.
    std::optional<unsigned> bufferOffset;
    // The invocation sites that also cleared per-site placement.
    llvm::SmallVector<Site> invokes;
  };

  // Single choke point for the reject paths of the callable families: bumps
  // `counter` and emits exactly ONE missed remark for it, so the aggregate and
  // per-site layers cannot drift apart. If you add a reject path, route it
  // through this helper; do NOT hand-roll a second
  // cir::emitOptimizationRemarkMissed call beside it (that double-counts).
  void emitMissedRemark(mlir::Operation *op, llvm::TrackingStatistic *counter,
                        cir::OptRejectReason reason, const llvm::Twine &detail);

  // Walk `root` and charge every recognized invocation site of an
  // ExtraCallableFamily to exactly one funnel bucket, collecting the sites that
  // clear the whole funnel into `targets`. Pure analysis: no IR mutation, so
  // the counters are identical with and without -fclangir-opt-evaluate-only.
  void analyzeExtraCallableFamilies(
      mlir::Operation *root,
      llvm::SmallVectorImpl<ExtraCallableTarget> &targets);
  void analyzeExtraCallableFamily(
      ExtraCallableFamily family, cir::AllocaOp alloca,
      llvm::SmallVectorImpl<ExtraCallableTarget> &targets);

  // The `this` a direct call to the payload's operator() needs: the inline
  // buffer inside the object (owning families) or the referent the converting
  // ctor was handed (non-owning). Null when the callable needs no `this`, and
  // null if the referent cannot be made to dominate `invokeOp`.
  mlir::Value buildPayloadThis(cir::CIRBaseBuilderTy &builder,
                               mlir::Operation *invokeOp,
                               ExtraCallableTarget &target,
                               cir::FuncOp callableOp);

  void transformExtraCallable(cir::CallOp invokeCall,
                              ExtraCallableTarget &target,
                              cir::FuncOp callableOp);
  void transformExtraCallable(cir::TryCallOp invokeCall,
                              ExtraCallableTarget &target,
                              cir::FuncOp callableOp);

  // Walk `root` and measure unifex's type-erased dispatch: one bucket per
  // `vtable_entry<CPO, Sig>::get()` site (static vs dynamic vtable), plus an
  // analysis-only count of the constexpr `create()` construction sites.
  void measureUnifexVtableDispatch(mlir::Operation *root);

  void runOnOperation() override final;
  void setASTContext(clang::ASTContext *astCtx);
  void setEnableIPA(bool enable) { enableIPA = enable; }
  void setMaxClonesPerFunction(unsigned cap) { maxClonesPerFunction = cap; }
  void setMaxClonesPerModule(unsigned cap) { maxClonesPerModule = cap; }
  void setEmitMissedRemarks(bool enable) { emitMissedRemarks = enable; }
  void setEvaluateOnly(bool value) { evaluateOnly = value; }
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_FUNCTIONDEVIRT_H
