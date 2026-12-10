//===- CIRPassRemarks.h - CIR optimization pass remarks ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file provides utilities for CIR optimization passes to emit remarks
// that integrate with clang's -Rpass= filtering infrastructure.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_CIR_DIALECT_TRANSFORMS_CIRPASSREMARKS_H
#define LLVM_CLANG_CIR_DIALECT_TRANSFORMS_CIRPASSREMARKS_H

#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/SymbolTable.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include <cstdint>
#include <string>

namespace cir {

//===----------------------------------------------------------------------===//
// The enclosing-function key.
//
// A per-site record carries file:line:col; the -fstd-lib-stats API census
// carries the caller's MANGLED NAME and no location. With no field in common
// the two datasets can only be joined at library granularity — which is where
// a whole-app join had to stop. The name is right there at
// emit time (every remark helper below already receives the op), so we attach
// it as diagnostic METADATA: metadata is never printed, so the -Rpass stream
// text and every existing FileCheck line are unchanged, and CIRGenAction's
// =embed collector picks it up as the record's `func` field.
//===----------------------------------------------------------------------===//

/// The mangled name of the nearest enclosing symbol — normally the `cir.func`
/// the site sits in. Empty when the op has no symbol ancestor (e.g. a remark on
/// a module-level op). Walks `sym_name` rather than casting to `cir::FuncOp` so
/// this header keeps its lightweight, dialect-free include set.
inline llvm::StringRef enclosingSymbolName(mlir::Operation *op) {
  for (mlir::Operation *cur = op; cur; cur = cur->getParentOp())
    if (auto sym = cur->getAttrOfType<mlir::StringAttr>(
            mlir::SymbolTable::getSymbolAttrName()))
      return sym.getValue();
  return {};
}

/// Attach the enclosing symbol name to `diag` as diagnostic metadata.
///
/// CIR pass remarks use metadata[0], and only that, for the enclosing function.
/// NOTE: DiagnosticArgument stores a StringRef by *reference*; this one points
/// into a StringAttr, whose storage is interned in the MLIRContext and so
/// outlives the diagnostic. Do not pass a temporary here.
inline void attachEnclosingSymbol(mlir::InFlightDiagnostic &diag,
                                  mlir::Operation *op) {
  llvm::StringRef name = enclosingSymbolName(op);
  if (name.empty())
    return;
  if (mlir::Diagnostic *underlying = diag.getUnderlyingDiagnostic())
    underlying->getMetadata().push_back(mlir::DiagnosticArgument(name));
}

/// A remark at `op`'s location, without the op itself.
///
/// Operation::emitRemark attaches a "see current operation" note holding the
/// op printed in generic form whenever the context's printOpOnDiagnostic is on,
/// which is MLIR's default. Clang turns it off for the whole compile, but
/// cir-opt and cir-link do not, and a pass reports some remarks on the module:
/// the points-to bail-out did, and on a library merged at link time printing
/// the module for it took longer than the pass and ran a 32 GB process out of
/// memory. A remark never needs the op, so none of the helpers below print it.
inline mlir::InFlightDiagnostic emitRemarkAt(mlir::Operation *op,
                                             const llvm::Twine &message) {
  return mlir::emitRemark(op->getLoc(), message);
}

/// Emit an optimization remark for a CIR pass.
///
/// The passName should match the pass name used in -Rpass= command line flags
/// (e.g., "cir-refcount-opt", "cir-make-shared-stack-promo").
///
/// This emits the remark with a special format that CIRGenAction's diagnostic
/// handler can recognize and route through clang's -Rpass filtering.
///
/// Example usage:
///   emitOptimizationRemark(op, "cir-refcount-opt",
///                          "eliminated redundant refcount pair");
inline mlir::InFlightDiagnostic
emitOptimizationRemark(mlir::Operation *op, llvm::StringRef passName,
                       const llvm::Twine &message) {
  // Format: [CIR-PASS:<pass-name>] <message>
  // This prefix allows the diagnostic handler to extract the pass name
  // and apply -Rpass filtering.
  std::string formattedMsg = ("[CIR-PASS:" + passName + "] " + message).str();
  mlir::InFlightDiagnostic diag = emitRemarkAt(op, formattedMsg);
  attachEnclosingSymbol(diag, op);
  return diag;
}

/// Emit an optimization analysis remark (similar to -Rpass-analysis).
inline mlir::InFlightDiagnostic
emitOptimizationRemarkAnalysis(mlir::Operation *op, llvm::StringRef passName,
                               const llvm::Twine &message) {
  std::string formattedMsg =
      ("[CIR-PASS-ANALYSIS:" + passName + "] " + message).str();
  mlir::InFlightDiagnostic diag = emitRemarkAt(op, formattedMsg);
  attachEnclosingSymbol(diag, op);
  return diag;
}

/// Emit a missed optimization remark (similar to -Rpass-missed).
inline mlir::InFlightDiagnostic
emitOptimizationRemarkMissed(mlir::Operation *op, llvm::StringRef passName,
                             const llvm::Twine &message) {
  std::string formattedMsg =
      ("[CIR-PASS-MISSED:" + passName + "] " + message).str();
  mlir::InFlightDiagnostic diag = emitRemarkAt(op, formattedMsg);
  attachEnclosingSymbol(diag, op);
  return diag;
}

//===----------------------------------------------------------------------===//
// Reject-reason taxonomy.
//
// Every place a CIR optimization pass declines to fire has a *reason*. We
// classify each reason into one of two buckets so the missed-remark stream is
// directly actionable (see the `-Rpass-missed=cir-*` output):
//
//   * Fundamental  — the rejection enforces correctness/safety. Lifting the
//                    gate would be unsound; the optimization can NEVER fire at
//                    this site. (escape, use-after-move, source-not-live,
//                    unknown/unsafe layout, degenerate shape, …)
//   * Addressable  — the rejection is a CURRENT pass/implementation limitation.
//                    A better analysis, a broader matcher/use-visitor, a raised
//                    cap, etc. could legitimately capture this site. These are
//                    the drill targets for growing an optimization.
//
// This enum + `optRejectCategory()` switch below are the SINGLE SOURCE OF TRUTH
// for the fundamental/addressable classification across all five CIR
// optimization passes; each reject site names its `OptRejectReason` and the
// category is derived here (never duplicated at the call site). The category is
// surfaced in the missed remark text as a trailing ` [fundamental]` / `
// [addressable]` marker (loc-only, no IR) via the
// `emitOptimizationRemarkMissed` overload below.
//===----------------------------------------------------------------------===//
enum class OptRejectCategory { Fundamental, Addressable };

enum class OptRejectReason {
  // -- cir-refcount-opt ------------------------------------------------------
  // Intervening-use sub-reasons (split from the coarse
  // RcInterveningUse bucket so the sub-histogram shows how much of the #1
  // refcount blocker is a genuine escape (fundamental) vs a read/liveness use a
  // better analysis could whitelist (addressable, cf. the consume-by-value
  // sink whitelist)):
  //   * BenignRead        — the copy is only read (loaded, no call consumer);
  //                         the read does not extend the object's liveness.
  //   * LivenessExtending — the copy feeds a call / is reassigned; a smarter
  //                         analysis could prove/whitelist it safe.
  //   * Escape            — the copy's address is captured into other storage
  //                         or returned; unliftable per-TU.
  RcInterveningBenignRead,
  RcInterveningLivenessExtending,
  RcInterveningEscape,
  RcInterveningLoadUse,
  RcSourceModified,
  RcSourceNotLive,
  // The copy destination is a subobject (struct member, lambda capture) rather
  // than a standalone alloca. The pass's use-walks only see SSA uses of the
  // member pointer, so reads/writes/destruction routed through the enclosing
  // object (parent move/copy ctor, parent dtor, any call taking the parent)
  // are invisible, and the "matching dtor" found may be a merely conditional
  // EH-cleanup dtor. Addressable: modeling enclosing-object uses would lift it.
  RcCopyDestSubobject,
  RcParamMovedNonAlloca,
  RcParamMoveSinkOnly,
  RcParamDestroyedByCallee,
  // The function holding the copy may observe the owners of an object (an
  // owner observer is reachable from it), so no copy in it is removed.
  RcOwnersObserved,
  // The copy's increment or the destructor's decrement may do more than
  // change the count (a body that logs, or one the pass cannot read).
  RcCountChangeUnproven,
  // The function calls a function that can return twice (setjmp, vfork):
  // code after the call can run again.
  RcReturnsTwice,
  // The object's count field can be read other than through its proven
  // count updates: its address taken elsewhere, a pointer to data member,
  // or a byte copy of the object.
  RcCountExposed,
  RcParamUnrecognizedCallUse,
  RcParamUnrecognizedTryCallUse,
  RcParamLoadedEscapes,
  // ParamLoadedEscapes decl-vs-visible split. When a
  // loaded param value reaches a callee we cannot prove non-escaping, WHY it is
  // unprovable sets the liftable ceiling: a DECLARATION-only callee is a
  // genuine
  // cross-TU escape (unliftable per-TU; becomes addressable only under
  // LTO/IPA),
  // whereas a VISIBLE-body callee that is still not provably
  // non-escaping is a per-TU analysis limitation (addressable). These partition
  // RcParamLoadedEscapes (Σ == the parent counter); they are counter-only
  // splits
  // and do NOT emit their own per-site remark (the parent remark still fires).
  RcParamLoadedEscapesDeclCallee,
  RcParamLoadedEscapesVisibleCallee,
  // The two populations that used to be folded into VisibleCallee and are not
  // addressable per-TU, so counting them there overstated the ceiling. On SPEC
  // CPU 2026's gem5, VisibleCallee was the single largest genuine refcount-opt
  // blocker (418 sites), which is exactly the number a per-TU improvement would
  // have been sized against -- and part of it was never per-TU-liftable.
  //
  // IndirectCallee: the blocking use IS a call, but getDirectCallee() resolved
  // to nothing (indirect call, or an unresolvable symbol). There is no body to
  // analyze, so this is not a per-TU analysis limitation; it needs devirt or
  // IPA, like DeclCallee.
  //
  // NonCallUse: the blocking use is not a call at all -- a store, a return, or
  // a use the pass does not model. A loaded parameter value that is stored or
  // returned genuinely escapes; no amount of callee analysis recovers it.
  RcParamLoadedEscapesIndirectCallee,
  RcParamLoadedEscapesNonCallUse,
  RcParamStoredNonAlloca,
  RcParamUnrecognizedStore,
  RcParamReturned,
  RcParamUnrecognizedUse,

  // Widening detectors. Like the DMDT Dimension-B
  // PTA cross-cut, these are NOT a partition of the reject total and never
  // emit their own missed remark: they are a cross-cut recording, over sites
  // that already rejected under one of the reasons above (or were never
  // considered at all, for the type half), WHICH widening would capture them.
  // Do not sum them with the reasons above.
  //
  // Sink half — a declaration-only callee took a refcounted value in an
  // argument position and the hand-curated consume-by-value whitelist did not
  // recognize it. Sub-classified because only some of these are widenable:
  //   * NonStdCallee     — the mangled name is not `_ZNSt…`, so the whitelist
  //                        structurally cannot match it (folly / absl / c10 /
  //                        boost containers). Addressable, and the reason this
  //                        detector exists.
  //   * StdContainer     — `_ZNSt…` but the owning class is not whitelisted
  //                        (e.g. the associative containers). Addressable.
  //   * StdMethod        — owning class matched, method did not (e.g.
  //                        `insert`). Addressable.
  //   * OperandPosition  — the value is not argument 1, so the whitelist
  //                        declines before looking at the name at all (e.g.
  //                        `insert(it, T&&)`). Addressable.
  //   * ParamByReference — the parameter really is `const T&`: the callee
  //                        COPIES rather than consuming. Not a sink at all, so
  //                        this is the control arm that keeps the addressable
  //                        buckets honest. Fundamental.
  RcSinkUnrecognizedNonStdCallee,
  RcSinkUnrecognizedStdContainer,
  RcSinkUnrecognizedStdMethod,
  RcSinkUnrecognizedOperandPosition,
  RcSinkParamByReference,
  // Type half — a copy constructor of a COPYABLE OWNING POINTER-LIKE record
  // (has `operator->`/`operator*`, a user-declared destructor, and a copy
  // constructor) whose name is absent from RefcountedTypeRegistry. Such a
  // record is almost certainly refcounted — a copyable owning pointer that is
  // not refcounted would have to deep-copy — so each one is a candidate
  // registry entry. The site is invisible to every counter above: an
  // unrecognized type never becomes a candidate, so it produces no reject
  // record at all. Addressable. The payload is the RECORD NAME on the
  // accompanying analysis remark; the count alone only says how big the
  // unrecognized pile is, not what is in it.
  RcTypeUnrecognizedRefcountCandidate,
  // Type half, recognized side — one candidate counter per
  // RefcountedTypeRegistry
  // entry, so every recognized type's frequency is visible and not just the
  // unrecognized pile's. Without these, a type that IS matched contributes
  // nothing observable: `c10::intrusive_ptr` is recognized (it matches the
  // boost-intended `intrusive_ptr` entry, since no matcher checks the
  // namespace), and so produced no number at all. All five entries share this
  // one reason value because `addOptDetector` stores the COUNTER NAME as the
  // reason string and uses the enum only to pick a category.
  RcTypeCandidateRecognized,

  // Sink half, defined-callee side. The buckets above can only ever see
  // DECLARATION-only callees: `isSinkCallUse` consults the mangled-name
  // whitelist only when `calleeFunc.isDeclaration()`, and routes everything
  // else through the computed `sinkParams` summary. Every real owning container
  // — std::vector, folly::fbvector, folly::small_vector, F14 — is a header-only
  // class template, so its methods have BODIES and take the summary path. They
  // are therefore invisible to the whitelist detectors, and their absence there
  // means "never observed", not "does not occur".
  //
  //   * ContainerRecognized  — a known container consume entry point that the
  //                            summary DID accept. The positive control: proves
  //                            the classifier sees these calls at all.
  //   * ContainerDeclined    — a known container consume entry point the
  //   summary
  //                            declined. This is the folly/F14 population
  //                            the detectors set out to size. Addressable.
  //   * NonContainerDeclined — any other defined callee the summary declined;
  //                            sizes the remainder so ContainerDeclined can be
  //                            read as a share rather than a bare count.
  //   * SourceLive           — the callee WAS recognized as a sink, and the
  //                            source-liveness gate declined instead. Separates
  //                            "we don't know this sink" from "we know it and
  //                            something else blocked it" — the two have
  //                            completely different fixes. Fundamental.
  RcSinkContainerRecognized,
  RcSinkContainerDeclined,
  RcSinkNonContainerDeclined,
  RcSinkSourceLive,
  // Aggregate phase (`aggregates`, RefcountOptAggregates.cpp): why a local
  // aggregate's shared_ptr members could not borrow their source.
  //   * NotInlinable        — a call taking the aggregate cannot be inlined, so
  //                           its uses stay hidden. Addressable.
  //   * UnmodeledUse        — the aggregate or a member is used by an op or
  //                           call the phase does not model. Addressable.
  //   * MemberConstruction  — a member is not built by exactly one copy, or
  //                           its by-value argument chain has an unknown shape.
  //                           Addressable.
  //   * MemberState         — a member's state differs between the paths that
  //                           reach a destructor, a branch merge or a scope
  //                           exit. Addressable (path duplication).
  //   * ControlFlow         — the aggregate lives across a loop, a try with
  //                           handlers or an unreached path. Addressable.
  //   * SourceInAggregate   — the copy's source is part of the aggregate
  //                           itself, so nothing else keeps it. Fundamental.
  //   * NoMember            — the aggregate has no shared_ptr member in use.
  //                           Fundamental.
  //   * NoBenefit           — every path that reaches a member destructor
  //                           needs the owned copy first, so borrowing saves
  //                           nothing. Fundamental.
  RcAggNotInlinable,
  RcAggUnmodeledUse,
  RcAggMemberConstruction,
  RcAggMemberState,
  RcAggControlFlow,
  RcAggSourceInAggregate,
  RcAggNoMember,
  RcAggNoBenefit,
  // A copy whose reference moves on to other local handles (move constructor,
  // `move_out` member) borrows its source only if every holder only reads it:
  //   * MoveOutHolderUse      — a holder has a use the borrow does not model
  //                             (a non-guaranteed callee, a store, a move into
  //                             something other than a local). Addressable.
  //   * MoveOutHolderEscapes  — no destructor runs on a holder: its reference
  //                             leaves the function (returned, say).
  //                             Fundamental.
  RcMoveOutHolderUse,
  RcMoveOutHolderEscapes,

  // -- cir-move-opt (copy -> move) -------------------------------------------
  MoCopyExtraCallArgs,
  MoCopyNoMoveFunc,
  MoCopyMoveFuncAmbiguous,
  MoCopyNoexceptDivergence,
  MoCopyConstSource,
  MoCopySelfAssign,
  MoCopiedMayBeUnknown,
  MoCopiedMayEscape,
  MoCopiedAliveAfterUse,
  // The points-to analysis produced no evidence about the copied pointer --
  // it surrendered on this function, or on the whole module, or never
  // reasoned about the value. Distinct from MoCopiedMayBeUnknown, which is a
  // real answer ("may point anywhere"); this is the absence of one.
  MoCopiedPtaNoEvidence,
  // The copy and the move special member are not proven to behave the same:
  // the move could skip a side effect of the copy or build a different
  // destination.
  MoCopyMoveNotEquivalent,

  // -- cir-dead-moved-from-dtor ----------------------------------------------
  // Move-source-not-rooted-at-alloca sub-reasons (split
  // from the coarse DmdtSourceNotAlloca bucket — the #1 blocker overall).
  // findAllocaRoot already walks value-preserving cast / get_member /
  // base_class_addr chains to an alloca, so this reject fires ONLY when the
  // chain terminates at a non-alloca. We classify by that terminal so the
  // sub-histogram separates the cheaply-liftable fraction from the unsound one:
  //   * ViaCallResult   — terminal is a call result (e.g. std::move/forward or
  //                       an accessor returning a reference); walking through
  //                       such identity/accessor calls could recover the
  //                       alloca. Addressable.
  //   * ViaLoad         — terminal is a loaded pointer (a reference/indirection
  //                       variable). Tracing the stored-to object needs
  //                       points-to but is plausible. Addressable.
  //   * SubobjectOfNonLocal — the chain passes through a get_member (a class
  //                       subobject with ITS OWN dtor) rooted at a non-local
  //                       base. Eliding here is unsound. Fundamental.
  //   * NonLocalArg     — terminal is a block argument / function parameter;
  //                       the object lives in another frame (per-TU).
  //                       Fundamental
  //                       (could become addressable under LTO/IPA).
  //   * ChaseLimit      — the walk hit the hop cap; raising it may recover the
  //                       root. Addressable.
  //   * UnknownOp       — terminal is some other op we do not model.
  //   Fundamental
  //                       (conservative default).
  DmdtMoveCallShape,
  DmdtSourceViaCallResult,
  DmdtSourceViaLoad,
  // ViaLoad sub-histogram: the DmdtSourceViaLoad
  // bucket
  // (the #1 DMDT blocker) split along TWO orthogonal dimensions. Behavior-
  // neutral: no transform / no gate change; the parent DmdtSourceViaLoad still
  // fires, so Sum(shape) == Sum(pta) == parent.
  //   Dimension A -- static shape of the loaded reference/pointer slot:
  //     * RefLocal    -- loaded slot is a `!cir.ptr` local alloca with a SINGLE
  //                      binding store rooted at a LOCAL alloca. The per-TU
  //                      liftable sweet spot (Option A: PTA-consult / Option B:
  //                      reference marker). Addressable.
  //     * RefParam    -- loaded slot is a function-argument spill / the
  //                      reference traces to a FuncOp parameter (caller-
  //                      provided). Per-TU dead-end; addressable only under
  //                      LTO/IPA, so Fundamental here (mirrors
  //                      DmdtSourceNonLocalArg).
  //     * Member      -- get_member into a non-local, multiple stores, or the
  //                      binding roots at a call/global/unknown (aliased).
  //                      Fundamental.
  //     * UnknownSlot -- slot shape not recognized (walk gave up). Fundamental.
  DmdtSourceViaLoadRefLocal,
  DmdtSourceViaLoadRefParam,
  DmdtSourceViaLoadMember,
  DmdtSourceViaLoadUnknownSlot,
  //   Dimension B -- READ-ONLY Andersen PTA resolvability of the loaded pointer
  //   (a cross-cut over the same sites; never emitted as a remark reason, only
  //   used to derive the aggregate category):
  //     * PtaSingletonLocal -- PTA resolves to exactly one non-escaped local
  //                      alloca (Option A would fire). Addressable.
  //     * PtaUnresolvable   -- multiple / escaped / unknown(top). Fundamental.
  DmdtViaLoadPtaSingletonLocal,
  DmdtViaLoadPtaUnresolvable,
  // Not rejections: destructors this pass ERASED, intra-procedurally and via
  // the interprocedural guarantee. They tally a different unit from `applied`
  // (which counts candidates), so they are emitted as detectors and excluded
  // from the reject totals. Before they existed the IPA half of the pass did
  // not appear in the aggregate at all.
  DmdtRemovedDtors,
  DmdtRemovedDtorsIPA,
  DmdtSourceSubobjectOfNonLocal,
  DmdtSourceNonLocalArg,
  DmdtSourceChaseLimit,
  DmdtSourceUnknownOp,
  DmdtMoveNotInFunc,
  DmdtNonCallUse,
  DmdtDerivedUseAfterMove,
  DmdtUseAfterMove,
  DmdtNoMatchingDtor,
  DmdtNotDominated,
  DmdtCleanupRegion,
  DmdtCleanupPromotion,
  DmdtCtorAfterMove,
  // The source's address may have escaped (points-to analysis) before the
  // move, so code after the move could write a live value back into it
  // through the escaped pointer. Only under -cir-dmdt-reject-escaped.
  DmdtSourceEscaped,
  // Moved-from-state soundness. Eliding the destructor of a
  // moved-from object is only valid if destroying that object in its
  // moved-from state has no observable effect. These two say we could not
  // establish that:
  //   * MoveCtorNotVisible — the move constructor has no body in this TU, so
  //     the moved-from state is unknowable. Fundamental per-TU (LTO or an
  //     annotation could recover it, a better local analysis cannot).
  //   * MovedFromDtorNotProvenNoOp — both bodies are visible but the proof did
  //     not go through: either the move ctor does not clear the members the
  //     destructor acts on, or the destructor has side effects that are not
  //     guarded by a null test on a cleared member. Addressable — a stronger
  //     proof (loops, SSO discriminators, member-wise recursion) reaches more.
  DmdtMoveCtorNotVisible,
  DmdtMovedFromDtorNotProvenNoOp,

  // -- cir-function-devirt ---------------------------------------------------
  FdNotSBOResidentCopyable,
  FdNotSBOResidentDestructible,
  // NonThisOperand sub-reasons (split the coarse
  // Fd{Alloca,Param}NonThisOperand buckets by WHY the use is unhandled, so the
  // sub-histogram distinguishes the two Phase-2 targets):
  //   * ArgNonZeroOperand — the std::function value is passed as a non-this
  //                         (argument, operand > 0) operand of a call; handling
  //                         more argument positions could capture it.
  //   * UnknownThisCall   — the value is operand 0 (the this position) of a
  //                         call we do not recognize as a std::function member
  //                         call; recognizing more member-call shapes helps.
  // Both are addressable (current-analysis limitations).
  FdAllocaArgNonZeroOperand,
  FdAllocaUnknownThisCall,
  FdLoadConsumed,
  FdCastNonMemberCall,
  FdUnhandledAllocaUse,
  FdCalleeDeclaration,
  FdCalleeEmptyBody,
  FdParamIndexOutOfRange,
  FdParamArgNonZeroOperand,
  FdParamUnknownThisCall,
  FdParamStoredNonAlloca,
  FdParamUnrelatedStore,
  FdParamReturned,
  FdParamUnhandledUse,
  FdPerFunctionCloneCap,
  FdPerModuleCloneCap,
  FdIpaNoConvertingCtor,
  FdNotExactlyOneCtor,
  FdNotInSBO,
  FdCalleeUnresolved,
  FdParamNotDevirtualizable,
  // Additional type-erased callable families. These
  // are DETECTOR-only reasons: the pass recognizes the invocation site but has
  // not been taught the payload layout, so it never transforms one. Every
  // reason below is charged ONCE PER INVOCATION SITE (not per alloca), so for
  // each family Σ(its reasons) == the family's recognized invocation-site
  // count, and the `*PayloadSBOResident` bucket is directly comparable to
  // NumDevirtIntra: it is the would-fire ceiling for that family.
  //   * NoSingleCtor      — no unique converting ctor (or an assign/swap
  //                         rebinds the callable).
  //   * Escaped           — the callable object's address leaves the analysis;
  //                         the family-level union of the std::function
  //                         Fd{Alloca…} use-visitor buckets, and addressable
  //                         for the same reason (a broader use visitor).
  //   * CalleeUnresolved  — payload's operator() not resolvable to a FuncOp.
  //   * PayloadNotSBO     — payload fails the EXISTING safety gate (trivially
  //                         copyable + trivially destructible + fits the inline
  //                         buffer) or is more aligned than that buffer, which
  //                         sends folly::Function's DispatchOf to the heap
  //                         however well the payload fits. Fundamental:
  //                         relaxing this gate is what caused the earlier
  //                         miscompile.
  //   * PayloadSBOResident— everything resolved and the payload satisfies the
  //                         gate; only the layout-specific rewrite is missing.
  FdFollyFunctionNoSingleCtor,
  FdFollyFunctionEscaped,
  FdFollyFunctionCalleeUnresolved,
  FdFollyFunctionPayloadNotSBO,
  FdFollyFunctionPayloadSBOResident,
  FdFollyFunctionRefNoSingleCtor,
  FdFollyFunctionRefEscaped,
  FdFollyFunctionRefCalleeUnresolved,
  FdFollyFunctionRefTransformable,
  FdMoveOnlyFunctionNoSingleCtor,
  FdMoveOnlyFunctionEscaped,
  FdMoveOnlyFunctionCalleeUnresolved,
  FdMoveOnlyFunctionPayloadNotSBO,
  FdMoveOnlyFunctionPayloadSBOResident,
  // unifex sender vtable dispatch. The dispatch site
  // is `unifex::detail::vtable_entry<CPO, Sig>::get()` plus the indirect call
  // through its result; `create()` is a constexpr *construction* site and is
  // reported as an analysis remark, never as a reject.
  //   * Static  — the vtable the entry is read from is traceable to a constant
  //               global / a locally-constructed holder, so the target could be
  //               resolved (addressable, the ceiling).
  //   * Param   — the vtable arrives as a function parameter. unifex reaches an
  //               entry through two accessor wrappers
  //               (`vtable<CPOs...>::get<CPO>()` then `vtable_entry::get()`),
  //               and in both the object IS the `this` parameter, so this is
  //               the shape essentially every real site has. Nothing about the
  //               layout is unknown; the vtable is one or two frames up, which
  //               makes this addressable by a caller-side (IPA) walk or by
  //               inlining the accessors first — NOT by teaching a payload
  //               layout.
  //   * Dynamic — anything else (opaque member load, rebound slot);
  //               unresolvable per-TU.
  FdUnifexVtableEntryStatic,
  FdUnifexVtableEntryParam,
  FdUnifexVtableEntryDynamic,
  // Previously-silent reject paths on the two families the pass ALREADY
  // transforms (llvm::function_ref, absl::AnyInvocable). Before these counters,
  // these
  // sites were dropped with no counter and no remark, so their "0 fires"
  // reading was unmeasured rather than measured.
  FdLlvmFunctionRefNoSingleCtor,
  FdLlvmFunctionRefEscaped,
  FdLlvmFunctionRefCalleeUnresolved,
  FdAnyInvocableNoSingleCtor,
  FdAnyInvocableEscaped,
  FdAnyInvocableCalleeUnresolved,
  FdAnyInvocableNotInSBO,
  // IPA redirect refused because the invoke's operands do not match the
  // specialized callee's signature (generic-lambda `operator()` instantiated
  // with a different parameter mode). Addressable: handling the mismatch --
  // or declining to specialize that instantiation earlier -- would recover it.
  FdIPAArgTypeMismatch,

  // -- cir-vector-reserve-opt ------------------------------------------------
  VrInitialSizeUnknown,
  VrPushExceedsReserve,
  VrCapacityInvalidated,
  // reserve(N) auto-insert pre-step:
  VrAutoReserveNotEmptyAtEntry,
  // push-shape rejects (split from the retired combined
  // VrAutoReserveConditionalOrMultiPush counter):
  VrAutoReservePushAcrossMultipleLoops,
  VrAutoReserveMultiplePushPerIter,
  VrAutoReserveNotOncePerIteration,
  VrAutoReserveNestedLoop,
  VrAutoReserveOtherReallocatingOp,
  VrAutoReserveReserveNotInstantiated,
  VrAutoReserveSizeNotInstantiated,
  // trip-count rejects (split from the over-broad
  // VrAutoReserveTripCountUnresolved bucket):
  VrAutoReserveTripCountUnresolved,
  VrAutoReserveSelfGrowth,
  VrAutoReserveNonCanonicalIV,
  VrAutoReserveBelowMinTrip,
  VrAutoReserveCountMaterializeFailed,
  // conditional-push upper-bound reserve (broadening #2):
  VrAutoReserveUpperBoundConstCap,
  VrAutoReserveUpperBoundInvariantN,
  // container widening beyond std::vector:
  VrContainerHashNotSequence,
  VrContainerShapeUnsupported,
  VrGrowthCalleeUnrecognized,

  // -- cir-make-shared-stack-promo -------------------------------------------
  MsInsideMakeSharedBody,
  MsResultEscapes,
  MsNoAlloca,
  MsNotLocalAlloca,
  MsSharedPtrEscapes,
  MsEnableSharedFromThis,
  MsMultipleResultUsers,
  MsUnknownManagedType,
  MsUnknownSize,
  MsTooLarge,
  MsUnknownLayout,
  // The transform writes the stack object's bytes; it cannot run a
  // constructor, so it takes only types whose construction is that write.
  MsConstructionNotModeled,
  // The promoted object would grow the stack where it can grow without
  // bound or where nothing removes it: a recursive function, or -O0.
  MsStackGrowth,

  // -- shared: PointsToAnalysis budget ---------------------------------------
  // Not a per-site reject bucket, and the only reason shared by more than one
  // pass. Every pass that consumes PointsToAnalysis reports it once per run
  // when the analysis exceeded one of its budgets and fell back to "everything
  // escapes"; the three PointsToAnalysis budget counters also take their
  // category from it. Addressable: MaxFunctionOperations, MaxSolverIterations
  // and MaxPointsToSetSize are tunable caps, and a solver that converged
  // faster (or a summary-based one) would not need them.
  PtaBudgetExceeded,
  // A constructor or assignment may keep the address of its object or of an
  // argument, such as a copy's source: its body stores or passes it, or the
  // body is not in the module and the class has no library role.
  // Addressable: whole-app sees every body.
  PtaSpecialMemberKeepsSource,

  // -- shared: LiveObjectAnalysis budget -------------------------------------
  // Same shape as PtaBudgetExceeded above, for the liveness analysis both
  // cir-move-opt and cir-refcount-opt consume. Counted per rejected function
  // per analysis construction: two consumers, so one oversized function in a
  // TU both passes run on counts 2. Addressable: MaxFunctionOperations and
  // MaxLiveSetSize are caps a more scalable liveness formulation (sparse,
  // per-region, or summary-based) would not need.
  LiveObjectBudgetExceeded,

  // -- cir-sccp --------------------------------------------------------------
  // Not a reject: the one reason every cir-sccp detector shares (branches and
  // switches decided, blocks erased), which addOptDetector needs for a
  // category. The counter name is what tells them apart.
  SccpFolded,
};

/// The single reason -> category table. Keep this switch exhaustive
/// (-Wswitch enforces it) so adding a reason forces a classification decision.
inline OptRejectCategory optRejectCategory(OptRejectReason reason) {
  switch (reason) {
  // cir-refcount-opt
  case OptRejectReason::RcInterveningBenignRead:
  case OptRejectReason::RcInterveningLivenessExtending:
  case OptRejectReason::RcInterveningLoadUse:
  case OptRejectReason::RcParamMoveSinkOnly:
  case OptRejectReason::RcSinkUnrecognizedNonStdCallee:
  case OptRejectReason::RcSinkUnrecognizedStdContainer:
  case OptRejectReason::RcSinkUnrecognizedStdMethod:
  case OptRejectReason::RcSinkUnrecognizedOperandPosition:
  case OptRejectReason::RcTypeUnrecognizedRefcountCandidate:
  case OptRejectReason::RcTypeCandidateRecognized:
  case OptRejectReason::RcSinkContainerRecognized:
  case OptRejectReason::RcSinkContainerDeclined:
  case OptRejectReason::RcSinkNonContainerDeclined:
  case OptRejectReason::RcParamUnrecognizedCallUse:
  case OptRejectReason::RcParamUnrecognizedTryCallUse:
  case OptRejectReason::RcParamLoadedEscapes:
  case OptRejectReason::RcParamLoadedEscapesVisibleCallee:
  case OptRejectReason::RcParamUnrecognizedStore:
  case OptRejectReason::RcParamUnrecognizedUse:
  case OptRejectReason::RcCopyDestSubobject:
  case OptRejectReason::RcAggNotInlinable:
  case OptRejectReason::RcAggUnmodeledUse:
  case OptRejectReason::RcAggMemberConstruction:
  case OptRejectReason::RcAggMemberState:
  case OptRejectReason::RcAggControlFlow:
  case OptRejectReason::RcMoveOutHolderUse:
    return OptRejectCategory::Addressable;
  case OptRejectReason::RcInterveningEscape:
  case OptRejectReason::RcSourceModified:
  case OptRejectReason::RcSourceNotLive:
  case OptRejectReason::RcParamMovedNonAlloca:
  case OptRejectReason::RcSinkParamByReference:
  case OptRejectReason::RcSinkSourceLive:
  case OptRejectReason::RcParamLoadedEscapesDeclCallee:
  case OptRejectReason::RcParamLoadedEscapesIndirectCallee:
  case OptRejectReason::RcParamLoadedEscapesNonCallUse:
  case OptRejectReason::RcParamStoredNonAlloca:
  case OptRejectReason::RcParamReturned:
  case OptRejectReason::RcParamDestroyedByCallee:
  case OptRejectReason::RcOwnersObserved:
  case OptRejectReason::RcCountChangeUnproven:
  case OptRejectReason::RcReturnsTwice:
  case OptRejectReason::RcCountExposed:
  case OptRejectReason::RcAggSourceInAggregate:
  case OptRejectReason::RcAggNoMember:
  case OptRejectReason::RcAggNoBenefit:
  case OptRejectReason::RcMoveOutHolderEscapes:
    return OptRejectCategory::Fundamental;

  // cir-move-opt (copy -> move)
  case OptRejectReason::MoCopyNoMoveFunc:
  // Addressable: the structor variant on #cir.cxx_ctor already separates C1
  // from C2; what is left is two move functions of the same signature AND the
  // same variant, which needs a finer identity than the attribute carries.
  case OptRejectReason::MoCopyMoveFuncAmbiguous:
  // Addressable: locating the copied-from operand from the callee's special
  // member kind, rather than assuming operand 1, would cover base-object
  // constructors too.
  case OptRejectReason::MoCopyExtraCallArgs:
  // Addressable: an alias analysis strong enough to prove the destination
  // distinct from the source would lift this.
  case OptRejectReason::MoCopySelfAssign:
  // Addressable by construction: the analysis gave up against a budget, so a
  // larger budget (or a cheaper analysis) lifts it. This is the counter to
  // watch when tuning PointsToAnalysis limits.
  case OptRejectReason::MoCopiedPtaNoEvidence:
  // Addressable: a proof that sees through more special members, or more
  // library types whose copy and move the standard specifies, lifts it.
  case OptRejectReason::MoCopyMoveNotEquivalent:
    return OptRejectCategory::Addressable;
  // A const source can never be moved from, and a noexcept copy can never be
  // swapped for a throwing move: no analysis lifts either.
  case OptRejectReason::MoCopyConstSource:
  case OptRejectReason::MoCopyNoexceptDivergence:
  case OptRejectReason::MoCopiedMayBeUnknown:
  case OptRejectReason::MoCopiedMayEscape:
  case OptRejectReason::MoCopiedAliveAfterUse:
    return OptRejectCategory::Fundamental;

  // cir-dead-moved-from-dtor
  case OptRejectReason::DmdtMoveCallShape:
  case OptRejectReason::DmdtSourceViaCallResult:
  case OptRejectReason::DmdtSourceViaLoad:
  // Detector-only: not a rejection, so the category is inert. Addressable
  // keeps it out of the "ceiling" reading if anyone ever sums it by mistake.
  case OptRejectReason::DmdtRemovedDtors:
  case OptRejectReason::DmdtRemovedDtorsIPA:
  case OptRejectReason::DmdtSourceViaLoadRefLocal:
  case OptRejectReason::DmdtViaLoadPtaSingletonLocal:
  case OptRejectReason::DmdtSourceChaseLimit:
  case OptRejectReason::DmdtNonCallUse:
  case OptRejectReason::DmdtNoMatchingDtor:
  case OptRejectReason::DmdtNotDominated:
  case OptRejectReason::DmdtCleanupRegion:
  case OptRejectReason::DmdtMovedFromDtorNotProvenNoOp:
    return OptRejectCategory::Addressable;
  case OptRejectReason::DmdtMoveCtorNotVisible:
    return OptRejectCategory::Fundamental;
  case OptRejectReason::DmdtSourceViaLoadRefParam:
  case OptRejectReason::DmdtSourceViaLoadMember:
  case OptRejectReason::DmdtSourceViaLoadUnknownSlot:
  case OptRejectReason::DmdtViaLoadPtaUnresolvable:
  case OptRejectReason::DmdtSourceSubobjectOfNonLocal:
  case OptRejectReason::DmdtSourceNonLocalArg:
  case OptRejectReason::DmdtSourceUnknownOp:
  case OptRejectReason::DmdtMoveNotInFunc:
  case OptRejectReason::DmdtDerivedUseAfterMove:
  case OptRejectReason::DmdtUseAfterMove:
  case OptRejectReason::DmdtCleanupPromotion:
  case OptRejectReason::DmdtCtorAfterMove:
  case OptRejectReason::DmdtSourceEscaped:
    return OptRejectCategory::Fundamental;

  // cir-function-devirt
  case OptRejectReason::FdAllocaArgNonZeroOperand:
  case OptRejectReason::FdAllocaUnknownThisCall:
  case OptRejectReason::FdLoadConsumed:
  case OptRejectReason::FdCastNonMemberCall:
  case OptRejectReason::FdUnhandledAllocaUse:
  case OptRejectReason::FdParamArgNonZeroOperand:
  case OptRejectReason::FdParamUnknownThisCall:
  case OptRejectReason::FdParamUnrelatedStore:
  case OptRejectReason::FdParamUnhandledUse:
  case OptRejectReason::FdPerFunctionCloneCap:
  case OptRejectReason::FdPerModuleCloneCap:
  case OptRejectReason::FdIpaNoConvertingCtor:
  case OptRejectReason::FdCalleeUnresolved:
  case OptRejectReason::FdParamNotDevirtualizable:
  // Every detector reason for a not-yet-taught callable
  // family is addressable — teaching the pass that payload layout (Phase 2)
  // lifts it. The ONE exception is PayloadNotSBO, which is the existing
  // trivially-copyable/trivially-destructible safety gate and stays
  // fundamental (see below).
  case OptRejectReason::FdFollyFunctionNoSingleCtor:
  case OptRejectReason::FdFollyFunctionEscaped:
  case OptRejectReason::FdFollyFunctionCalleeUnresolved:
  case OptRejectReason::FdFollyFunctionPayloadSBOResident:
  case OptRejectReason::FdFollyFunctionRefNoSingleCtor:
  case OptRejectReason::FdFollyFunctionRefEscaped:
  case OptRejectReason::FdFollyFunctionRefCalleeUnresolved:
  case OptRejectReason::FdFollyFunctionRefTransformable:
  case OptRejectReason::FdMoveOnlyFunctionNoSingleCtor:
  case OptRejectReason::FdMoveOnlyFunctionEscaped:
  case OptRejectReason::FdMoveOnlyFunctionCalleeUnresolved:
  case OptRejectReason::FdMoveOnlyFunctionPayloadSBOResident:
  case OptRejectReason::FdUnifexVtableEntryStatic:
  case OptRejectReason::FdUnifexVtableEntryParam:
  case OptRejectReason::FdLlvmFunctionRefNoSingleCtor:
  case OptRejectReason::FdLlvmFunctionRefEscaped:
  case OptRejectReason::FdLlvmFunctionRefCalleeUnresolved:
  case OptRejectReason::FdAnyInvocableNoSingleCtor:
  case OptRejectReason::FdAnyInvocableEscaped:
  case OptRejectReason::FdAnyInvocableCalleeUnresolved:
  case OptRejectReason::FdIPAArgTypeMismatch:
    return OptRejectCategory::Addressable;
  case OptRejectReason::FdNotSBOResidentCopyable:
  case OptRejectReason::FdNotSBOResidentDestructible:
  case OptRejectReason::FdCalleeDeclaration:
  case OptRejectReason::FdCalleeEmptyBody:
  case OptRejectReason::FdParamIndexOutOfRange:
  case OptRejectReason::FdParamStoredNonAlloca:
  case OptRejectReason::FdParamReturned:
  case OptRejectReason::FdNotExactlyOneCtor:
  case OptRejectReason::FdNotInSBO:
  // The payload safety gate. A payload that is not trivially
  // copyable + trivially destructible, does not fit the inline buffer, or is
  // more aligned than it, is NOT SBO-resident: the callable object does not own
  // its payload inline and the devirtualized call would be wrong. Widening
  // coverage means teaching each new layout, never relaxing this gate.
  case OptRejectReason::FdFollyFunctionPayloadNotSBO:
  case OptRejectReason::FdMoveOnlyFunctionPayloadNotSBO:
  case OptRejectReason::FdAnyInvocableNotInSBO:
  // The vtable pointer's origin is opaque in this function (a load of an
  // indirect_vtable_holder member, a rebound slot); no per-TU analysis recovers
  // the erased type. Becomes addressable only under IPA/LTO.
  case OptRejectReason::FdUnifexVtableEntryDynamic:
    return OptRejectCategory::Fundamental;

  // cir-vector-reserve-opt
  case OptRejectReason::VrInitialSizeUnknown:
    return OptRejectCategory::Addressable;
  case OptRejectReason::VrPushExceedsReserve:
  case OptRejectReason::VrCapacityInvalidated:
    return OptRejectCategory::Fundamental;

  // cir-vector-reserve-opt reserve(N) auto-insert.
  // Addressable = liftable with a better analysis.
  //
  // Two over-broad buckets were split so the categories are exact:
  //   * The trip-count-unresolved bucket used to absorb self-growth /
  //     non-canonical-IV (both fundamental) alongside the genuinely opaque
  //     bound (addressable). Now VrAutoReserveTripCountUnresolved is ONLY the
  //     opaque bound (addressable); VrAutoReserveSelfGrowth and
  //     VrAutoReserveNonCanonicalIV are split out as fundamental.
  //   * The conditional-or-multi-push bucket lumped three shapes as
  //     fundamental. Now push-spread-across-multiple-loops and >1-push-per-
  //     iteration are addressable (a smarter analysis could reserve Σ / k·N),
  //     while not-once-per-iteration (nested loop, switch, user try/catch,
  //     push outside the loop body) stays fundamental.
  //
  // VrAutoReserveUpperBoundConstCap is a tunable heuristic bound (raise the
  // cap, or prove the push density), hence addressable; the invariant-N case
  // is fundamental — an unbounded runtime N with a conditional push cannot be
  // upper-bound reserved without risking unbounded over-reservation.
  case OptRejectReason::VrAutoReserveReserveNotInstantiated:
  case OptRejectReason::VrAutoReserveSizeNotInstantiated:
  case OptRejectReason::VrAutoReserveTripCountUnresolved:
  case OptRejectReason::VrAutoReservePushAcrossMultipleLoops:
  case OptRejectReason::VrAutoReserveMultiplePushPerIter:
  case OptRejectReason::VrAutoReserveBelowMinTrip:
  case OptRejectReason::VrAutoReserveCountMaterializeFailed:
  case OptRejectReason::VrAutoReserveUpperBoundConstCap:
  // Container widening. Both are current-implementation
  // limits, not properties of the source:
  //   * ShapeUnsupported — the container is a recognized sequence container
  //     and the push is provably within the reserved count, but its
  //     push_back/emplace_back body is not a capacity-check `if` we can
  //     rewrite (e.g. libc++'s `std::__if_likely_else` lambda form, which is
  //     two calls rather than a cir.if at the point this pass runs).
  //   * GrowthCalleeUnrecognized — a capacity-check `if` was found but its
  //     slow-path callee is not on the known-growth list, so no clone can be
  //     built. Adding the symbol lifts it.
  case OptRejectReason::VrContainerShapeUnsupported:
  case OptRejectReason::VrGrowthCalleeUnrecognized:
    return OptRejectCategory::Addressable;
  // A hash container's reserve() prevents a REHASH, not a vector regrow, and
  // its insert/emplace must hash and probe regardless — there is no dead
  // capacity branch to elide. That is a different transform, not a wider
  // bound, so it is fundamental to THIS pass.
  case OptRejectReason::VrContainerHashNotSequence:
    return OptRejectCategory::Fundamental;
  case OptRejectReason::VrAutoReserveUpperBoundInvariantN:
  case OptRejectReason::VrAutoReserveNotEmptyAtEntry:
  case OptRejectReason::VrAutoReserveNotOncePerIteration:
  case OptRejectReason::VrAutoReserveSelfGrowth:
  case OptRejectReason::VrAutoReserveNonCanonicalIV:
  case OptRejectReason::VrAutoReserveNestedLoop:
  case OptRejectReason::VrAutoReserveOtherReallocatingOp:
    return OptRejectCategory::Fundamental;

  // cir-make-shared-stack-promo
  case OptRejectReason::MsMultipleResultUsers:
  case OptRejectReason::MsUnknownManagedType:
  case OptRejectReason::MsUnknownSize:
  case OptRejectReason::MsTooLarge:
  case OptRejectReason::MsConstructionNotModeled:
  case OptRejectReason::MsStackGrowth:
    return OptRejectCategory::Addressable;
  case OptRejectReason::MsInsideMakeSharedBody:
  case OptRejectReason::MsResultEscapes:
  case OptRejectReason::MsNoAlloca:
  case OptRejectReason::MsNotLocalAlloca:
  case OptRejectReason::MsSharedPtrEscapes:
  case OptRejectReason::MsEnableSharedFromThis:
  case OptRejectReason::MsUnknownLayout:
    return OptRejectCategory::Fundamental;

  // PointsToAnalysis budget (shared)
  case OptRejectReason::PtaBudgetExceeded:
  case OptRejectReason::PtaSpecialMemberKeepsSource:
    return OptRejectCategory::Addressable;
  // LiveObjectAnalysis budget (shared)
  case OptRejectReason::LiveObjectBudgetExceeded:
    return OptRejectCategory::Addressable;
  // cir-sccp detectors
  case OptRejectReason::SccpFolded:
    return OptRejectCategory::Fundamental;
  }
  return OptRejectCategory::Fundamental;
}

/// The trailing marker appended to a missed remark for a given category.
inline llvm::StringRef optRejectCategoryMarker(OptRejectCategory category) {
  switch (category) {
  case OptRejectCategory::Fundamental:
    return " [fundamental]";
  case OptRejectCategory::Addressable:
    return " [addressable]";
  }
  return "";
}

/// The bare category name ("fundamental"|"addressable") — used as the JSON
/// value in the serialized aggregate snapshot (no brackets/spaces).
inline llvm::StringRef optRejectCategoryName(OptRejectCategory category) {
  switch (category) {
  case OptRejectCategory::Fundamental:
    return "fundamental";
  case OptRejectCategory::Addressable:
    return "addressable";
  }
  return "fundamental";
}

inline llvm::StringRef optRejectReasonMarker(OptRejectReason reason) {
  return optRejectCategoryMarker(optRejectCategory(reason));
}

/// Emit a missed optimization remark tagged with its fundamental/addressable
/// category. The category marker is appended to the message so it is visible in
/// the `-Rpass-missed` stream and filterable by post-processing.
inline mlir::InFlightDiagnostic
emitOptimizationRemarkMissed(mlir::Operation *op, llvm::StringRef passName,
                             OptRejectReason reason,
                             const llvm::Twine &message) {
  return emitOptimizationRemarkMissed(op, passName,
                                      message + optRejectReasonMarker(reason));
}

//===----------------------------------------------------------------------===//
// Per-TU aggregate opportunity snapshot.
//
// `-fclangir-opt-evaluate-only` serializes a per-TU snapshot of the CIR
// optimization ALWAYS_ENABLED_STATISTIC counters (applied + per-reason rejects,
// each tagged fundamental|addressable) into the `.cir_opportunity` object-file
// section — the AGGREGATE layer, independent of the per-site `=embed` layer but
// riding the same section/writer.
//
// Counter-collection mechanism: each pass CONTRIBUTES its own aggregate by
// reading the file-static TrackingStatistic counters defined in its own .cpp.
// This is strictly more robust than enumerating llvm::GetStatistics(): those
// register lazily (only counters that fired appear) and expose name+value only,
// whereas the per-pass contributor sees every counter (even at 0) and maps it,
// typed and colocated with the reject site, to its OptRejectReason so the
// category is derived from the single-source `optRejectCategory()` table above.
// Each TU is its own cc1 process, so the counter values at TU end are
// exactly this TU's counts.
//===----------------------------------------------------------------------===//

/// One per-reason rejection bucket in a pass aggregate.
struct OptRejectCount {
  /// Stable blocker identifier: the ALWAYS_ENABLED_STATISTIC counter name.
  std::string reason;
  /// fundamental|addressable, derived from optRejectCategory().
  OptRejectCategory category;
  /// This TU's count for the counter.
  uint64_t count = 0;
};

/// A single CIR optimization pass's per-TU aggregate snapshot.
struct OptPassAggregate {
  std::string pass;     // e.g. "cir-refcount-opt"
  uint64_t applied = 0; // Sum of the pass's applied counters
  llvm::SmallVector<OptRejectCount, 16> rejects;
  // Detector counters, kept OUT of `rejects` on purpose. `rejects` is a strict
  // partition of the pass's per-site missed records — the two layers are gated
  // against each other (Inputs/check-opt-record-func-key.py), after a
  // regression where one layer reported 58,841 rejects and the other 8,761 on
  // the same build. A detector counts something that is not a reject (a
  // cross-cut over sites that already rejected, or sites that never became
  // candidates) and emits no per-site record, so adding one to `rejects` would
  // break that equality. It gets its own array instead.
  llvm::SmallVector<OptRejectCount, 8> detectors;
};

/// Append one reject bucket to `agg` from a counter + its reason (category is
/// derived here so the reason->category mapping is never duplicated).
inline void addOptReject(OptPassAggregate &agg,
                         const llvm::TrackingStatistic &counter,
                         OptRejectReason reason) {
  agg.rejects.push_back(
      {counter.getName(), optRejectCategory(reason), counter.getValue()});
}

/// Record a detector counter — something the pass measured that is NOT a
/// rejection, so it must not enter the `rejects` partition. See the comment on
/// OptPassAggregate::detectors.
inline void addOptDetector(OptPassAggregate &agg,
                           const llvm::TrackingStatistic &counter,
                           OptRejectReason reason) {
  agg.detectors.push_back(
      {counter.getName(), optRejectCategory(reason), counter.getValue()});
}

// Per-pass contributors. Each is defined in its pass's .cpp (where the static
// counters live) and appends one or more OptPassAggregate entries.
void collectMoveOptAggregate(llvm::SmallVectorImpl<OptPassAggregate> &out);
void collectDeadMovedFromDtorAggregate(
    llvm::SmallVectorImpl<OptPassAggregate> &out);
void collectVectorReserveOptAggregate(
    llvm::SmallVectorImpl<OptPassAggregate> &out);
void collectMakeSharedStackPromoAggregate(
    llvm::SmallVectorImpl<OptPassAggregate> &out);
void collectFunctionDevirtAggregate(
    llvm::SmallVectorImpl<OptPassAggregate> &out);
void collectRefcountOptAggregate(llvm::SmallVectorImpl<OptPassAggregate> &out);
// PointsToAnalysis is an analysis, not a pass: it contributes an aggregate with
// no `applied` and three buckets, one per budget it can exceed. They are health
// counters for the shared analysis rather than per-site rejects of a transform,
// which is why they are reported under their own "pass" name instead of being
// folded into the five consumers' tallies.
void collectPointsToAnalysisAggregate(
    llvm::SmallVectorImpl<OptPassAggregate> &out);
// LiveObjectAnalysis is likewise an analysis, not a pass: one aggregate with
// no `applied` and a single bucket counting per-function budget surrenders.
// Two consumers (cir-move-opt, cir-refcount-opt), so one oversized function
// counts 2 on a TU both passes run on. No per-site remark accompanies a
// surrender -- same rule as PointsToAnalysis, whose per-function surrenders
// are counted but not remarked.
void collectLiveObjectAnalysisAggregate(
    llvm::SmallVectorImpl<OptPassAggregate> &out);
void collectSCCPAggregate(llvm::SmallVectorImpl<OptPassAggregate> &out);

class OptKnobs;

/// The aggregate counter document a -fclangir-emit-pass-remarks=embed or
/// -fclangir-opt-evaluate-only compile writes into .cir_opportunity, from the
/// counters every CIR optimization pass has accumulated in this process.
/// `stage`, when given, names where the passes ran: cir-link writes "link" for
/// the passes it runs on a merged library, which lld counts as a library rather
/// than a translation unit.
std::string buildOptAggregateReport(const OptKnobs &knobs, bool evaluateOnly,
                                    llvm::StringRef stage = {});

/// Gather the per-TU aggregate snapshot from every CIR optimization pass.
inline void collectOptAggregates(llvm::SmallVectorImpl<OptPassAggregate> &out) {
  collectMoveOptAggregate(out);
  collectDeadMovedFromDtorAggregate(out);
  collectVectorReserveOptAggregate(out);
  collectMakeSharedStackPromoAggregate(out);
  collectFunctionDevirtAggregate(out);
  collectRefcountOptAggregate(out);
  collectPointsToAnalysisAggregate(out);
  collectLiveObjectAnalysisAggregate(out);
  collectSCCPAggregate(out);
}

} // namespace cir

#endif // LLVM_CLANG_CIR_DIALECT_TRANSFORMS_CIRPASSREMARKS_H
