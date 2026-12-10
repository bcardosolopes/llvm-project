//===- RefcountOpt.cpp - eliminate redundant refcount pairs
//----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "RefcountOpt.h"
// NOTE: all of these are ALWAYS_ENABLED_STATISTIC (not plain
// STATISTIC) so they keep counting on the shipping/release (NDEBUG) toolchain,
// where plain STATISTIC compiles down to a no-op. The opportunity-analysis
// pipeline serializes these aggregate counters, so they must survive there.
ALWAYS_ENABLED_STATISTIC(NumPairsEliminated,
                         "Number of refcount pairs eliminated");
ALWAYS_ENABLED_STATISTIC(NumCrossFunctionPairsEliminated,
                         "Number of cross-function refcount pairs eliminated");
ALWAYS_ENABLED_STATISTIC(
    NumFunctionsCloned,
    "Number of functions cloned for cross-function refcount elimination");
ALWAYS_ENABLED_STATISTIC(
    NumClonedCallSitesRedirected,
    "Number of call sites redirected to cloned guaranteed variants");
ALWAYS_ENABLED_STATISTIC(
    NumMoveOutBorrows,
    "Number of copies moved out to another handle that borrow their source "
    "(retain and releases eliminated)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedMoveOutHolderUse,
    "cir-refcount-opt: rejected — a handle the copy's reference moves to has a "
    "use the borrow does not model");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedMoveOutHolderEscapes,
    "cir-refcount-opt: rejected — no destructor runs on a handle the copy's "
    "reference moves to (its reference leaves the function)");
ALWAYS_ENABLED_STATISTIC(
    NumSinkPairsEliminated,
    "Number of refcount pairs eliminated via consume-by-value sink + "
    "source-liveness check (Builder::add → push_back pattern)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejections,
    "Total refcount-opt rejection-remark events (aggregated across all "
    "safety-check categories; equals the sum of the per-reason counters "
    "below; see -Rpass-missed=cir-refcount-opt for per-site reasons)");
// Per-reason rejection counters. Every emitMissedRemark call
// site bumps exactly one of these in addition to the coarse aggregate above, so
// the per-reason buckets partition the rejection events.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedInterveningLoadUse,
    "cir-refcount-opt: rejected — loaded copy value passed to a "
    "non-guaranteed callee");
// Intervening-use sub-reasons (split the coarse
// NumRefcountOptRejectedInterveningUse bucket by benign-read / liveness-
// extending / escape so the sub-histogram shows the liftable ceiling). Σ of
// these == the old single counter.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedInterveningBenignRead,
    "cir-refcount-opt: rejected — copy alloca has an intervening benign read "
    "(loaded, no call consumer; does not extend liveness)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedInterveningLivenessExt,
    "cir-refcount-opt: rejected — copy alloca has an intervening "
    "liveness-extending use (feeds a call / is reassigned)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedInterveningEscape,
    "cir-refcount-opt: rejected — copy alloca escapes via an intervening use "
    "(address captured into other storage / returned)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedSourceModified,
    "cir-refcount-opt: rejected — source alloca modified between copy and "
    "dtor");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedSourceNotLive,
    "cir-refcount-opt: rejected — source object not live at dtor");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedCopyDestSubobject,
    "cir-refcount-opt: rejected — copy destination is a subobject "
    "(member/capture) whose enclosing object has uses invisible to the "
    "analysis");
// Cross-function parameter (ParamAnalysis) sub-reasons (split the
// single NumRefcountOptRejectedParamAnalysis bucket into one
// counter per Rc*Param OptRejectReason so the sub-histogram distinguishes true
// escapes (fundamental) from unrecognized uses a broader analysis could
// whitelist (addressable)). Σ of these == the old single counter.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamMovedNonAlloca,
    "cir-refcount-opt: rejected — param moved into a non-alloca destination "
    "(escape)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamMoveSinkOnly,
    "cir-refcount-opt: rejected — param consumed via move ctor (sink-only, "
    "needs caller source-liveness gate)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedCountExposed,
    "cir-refcount-opt: rejected — the object's count can be read other than "
    "through its count updates");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedReturnsTwice,
    "cir-refcount-opt: rejected — the function calls a function that can "
    "return twice (setjmp, vfork, ...)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedCountChangeUnproven,
    "cir-refcount-opt: rejected — the copy's increment or the destructor's "
    "decrement is not proven to only change the count");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedOwnersObserved,
    "cir-refcount-opt: rejected — the function may observe the owners of an "
    "object (use_count, HasOneRef, weak_ptr, ...), so its copies stay");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamDestroyedByCallee,
    "cir-refcount-opt: rejected — callee destroys its by-value refcounted "
    "parameter (consumes a reference the caller-side copy provides)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamUnrecognizedCallUse,
    "cir-refcount-opt: rejected — param has an unrecognized call use");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamUnrecognizedTryCallUse,
    "cir-refcount-opt: rejected — param has an unrecognized try-call use");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamLoadedEscapes,
    "cir-refcount-opt: rejected — loaded param value passed to a "
    "non-guaranteed callee");
// ParamLoadedEscapes decl-vs-visible ceiling split:
// counter-only partition of NumRefcountOptRejectedParamLoadedEscapes (Σ of
// these two == the parent) so the sub-histogram shows how much of the #1
// ParamAnalysis blocker is a genuine cross-TU escape (declaration-only callee —
// addressable only under LTO/IPA) vs a visible-body callee a smarter
// per-TU analysis could still recover.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamLoadedEscapesDeclCallee,
    "cir-refcount-opt: rejected — loaded param value reaches a "
    "DECLARATION-only callee (cross-TU; addressable only under LTO/IPA)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamLoadedEscapesVisibleCallee,
    "cir-refcount-opt: rejected — loaded param value reaches a visible-body "
    "callee not provably non-escaping (per-TU addressable)");
// The two populations that used to be folded into VisibleCallee. Neither is
// per-TU liftable, so counting them there overstated the addressable ceiling
// of the pass's single largest genuine blocker.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamLoadedEscapesIndirectCallee,
    "cir-refcount-opt: rejected — loaded param value reaches a call with no "
    "resolvable direct callee (indirect; needs devirt, not per-TU)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamLoadedEscapesNonCallUse,
    "cir-refcount-opt: rejected — loaded param value is stored, returned or "
    "used in a way the pass does not model (a genuine escape)");
// Positive/applied-side signal: a loaded refcounted
// value whose only non-call uses are benign, non-escaping reads (compare /
// pointer-to-bool test) no longer blocks elimination. Counts load sites
// accepted via that whitelist (diagnostic; pair-elimination shows in
// NumPairsEliminated / NumCrossFunctionPairsEliminated).
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptBenignLoadedValueAccepted,
    "cir-refcount-opt: accepted — loaded refcounted value used only by "
    "non-escaping benign reads (compare / bool test)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamStoredNonAlloca,
    "cir-refcount-opt: rejected — param value stored to a non-alloca address "
    "(escape)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamUnrecognizedStore,
    "cir-refcount-opt: rejected — param used in an unrecognized store "
    "position");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamReturned,
    "cir-refcount-opt: rejected — param returned from function (escape)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptRejectedParamUnrecognizedUse,
    "cir-refcount-opt: rejected — param has an unrecognized use");

// Widening detectors. Measurement only: these never
// gate a decision and never emit a missed remark, so turning them on cannot
// change what the pass fires on. They are a CROSS-CUT over the reject buckets
// above (and, for the type half, over sites that never became candidates) —
// see the OptRejectReason comments in CIRPassRemarks.h. Do not sum them with
// the per-reason counters above.
//
// Sink half: why the hand-curated consume-by-value whitelist declined a
// declaration-only callee. Only the first four are widenable; ByReference is
// the control arm (the callee genuinely copies).
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkUnrecognizedNonStdCallee,
    "cir-refcount-opt: sink candidate — callee is not std-mangled, so the "
    "consume-by-value whitelist cannot match it (folly / absl / c10 / boost)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkUnrecognizedStdContainer,
    "cir-refcount-opt: sink candidate — std callee whose owning class is not "
    "on the whitelist");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkUnrecognizedStdMethod,
    "cir-refcount-opt: sink candidate — whitelisted std container, but the "
    "method is not a recognized consume-by-value entry point");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkUnrecognizedOperandPosition,
    "cir-refcount-opt: sink candidate — refcounted value passed in an "
    "argument position the whitelist does not inspect (not argument 1)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkParamByReference,
    "cir-refcount-opt: not a sink — callee takes the refcounted value by "
    "const reference (copies rather than consumes)");
// Type half: copy constructors of copyable owning pointer-like records absent
// from the family registry (CIRGenRefcountedMember.cpp). The record NAME rides
// on the analysis remark; this counter is only the size of the pile.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptTypeUnrecognizedCandidate,
    "cir-refcount-opt: type candidate — copy ctor of a copyable owning "
    "pointer-like record that is not in the refcounted family registry");
// Type half, recognized side: one counter per refcounted family, so each
// recognized type's frequency is reported and not just the unrecognized
// pile's. Keep this block in RefcountFamily's order — the mapping is
// positional (see kRecognizedTypeCounters in RefcountOpt.cpp).
ALWAYS_ENABLED_STATISTIC(NumRefcountOptCandidateSharedPtr,
                         "cir-refcount-opt: candidate — shared_ptr copy");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptCandidateIntrusiveRefCntPtr,
    "cir-refcount-opt: candidate — IntrusiveRefCntPtr copy");
ALWAYS_ENABLED_STATISTIC(NumRefcountOptCandidateScopedRefptr,
                         "cir-refcount-opt: candidate — scoped_refptr copy");
ALWAYS_ENABLED_STATISTIC(NumRefcountOptCandidateRefPtr,
                         "cir-refcount-opt: candidate — RefPtr copy");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptCandidateIntrusivePtr,
    "cir-refcount-opt: candidate — intrusive_ptr copy (boost and c10)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptCandidateRetainRelease,
    "cir-refcount-opt: candidate — retain/release handle copy");

// Sink half, defined-callee side. The whitelist detectors above can only see
// declaration-only callees; every real owning container is a header-only class
// template whose methods have bodies and take the `sinkParams` summary path
// instead. These four cover that population, which is where std::vector,
// folly::fbvector, folly::small_vector and F14 actually land.
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkContainerRecognized,
    "cir-refcount-opt: sink — known container consume entry point ACCEPTED by "
    "the sinkParams summary (positive control)");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkContainerDeclined,
    "cir-refcount-opt: sink candidate — known container consume entry point "
    "(std / folly / absl / llvm) declined by the sinkParams summary");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkNonContainerDeclined,
    "cir-refcount-opt: sink candidate — defined callee declined by the "
    "sinkParams summary, not a known container entry point");
ALWAYS_ENABLED_STATISTIC(
    NumRefcountOptSinkSourceLive,
    "cir-refcount-opt: not a sink elimination — callee recognized as a sink, "
    "but the source is still live after the call");

#include "MoveSemanticsUtils.h"
#include "mlir/IR/Dominance.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Support/CommandLine.h"

// An ordered, atomic or volatile memory access.
static bool synchronizesWithOtherThreads(mlir::Operation *op) {
  if (auto load = mlir::dyn_cast<cir::LoadOp>(op))
    return load.getIsVolatile() || load.getMemOrder();
  if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
    return store.getIsVolatile() || store.getMemOrder();
  return op->getName().getStringRef().starts_with("cir.atomic.");
}

//===----------------------------------------------------------------------===//
// Helper: emit a "rejected: <reason>" remark when missed-remarks are on.
// We attach the remark to the operation passed in (typically the copy ctor
// being analyzed or the use that disqualified it) so build logs include the
// source location.
//===----------------------------------------------------------------------===//
void RefcountOptPass::emitMissedRemark(mlir::Operation *op,
                                       llvm::StringRef reason,
                                       cir::OptRejectReason rejectReason,
                                       llvm::TrackingStatistic *reasonCounter,
                                       llvm::StringRef detail) {
  if (!op)
    return;
  // Bump the aggregate rejection counter unconditionally — statistics are
  // useful even when the textual remarks are suppressed, and they let
  // -stats users see the rejection-rate vs firing-rate ratio without
  // turning on the (verbose) per-site remarks. Also bump the per-reason
  // bucket so the per-reason buckets partition the
  // aggregate (Σ per-reason == NumRefcountOptRejections).
  ++NumRefcountOptRejections;
  if (reasonCounter)
    ++*reasonCounter;

  if (!emitMissedRemarks)
    return;

  // The PER-SITE layer of `.cir_opportunity`, emitted from the one place every
  // reject path in this pass already funnels through.
  //
  // It used to live at only 6 of the 17 reject sites, as a hand-written
  // `cir::emitOptimizationRemarkMissed` call sitting next to the
  // `emitMissedRemark` call — and that asymmetry is what made cir-refcount-opt
  // the one pass whose two `.cir_opportunity` layers disagreed: on one
  // whole-app harvest the per-site records numbered 8,761 against
  // the 58,841 rejects its own aggregate counter reported (15%). The other 11
  // sites emitted only the loc-only remark below, which is UNPREFIXED and so
  // invisible to CIRPassRemarkHandler — it never reaches the section.
  //
  // Because every reject path bumps a counter here and only here, and now emits
  // a prefixed remark here and only here, the per-site missed records equal the
  // aggregate reject total exactly. `opt-record-enclosing-func.cpp` asserts it.
  // If you add a reject path, route it through this helper; do NOT hand-roll a
  // second cir::emitOptimizationRemarkMissed call beside it (that
  // double-counts).
  //
  // Note the gate: both layers are off unless -fclangir-emit-pass-remarks asked
  // for remarks (that flag is what sets `emitMissedRemarks`; see
  // clangir-emit-pass-remarks-flag.cpp, whose SILENT arm pins the contract).
  // Nothing is lost — the section is only written in that same mode.
  cir::emitOptimizationRemarkMissed(op, "cir-refcount-opt", rejectReason,
                                    detail.empty() ? llvm::Twine(reason)
                                                   : llvm::Twine(reason) +
                                                         " at " + detail);

  // Use the loc-only form to avoid op serialization (which can dump tens of
  // MB per remark for large CIR ops on large TUs). Append the
  // fundamental/addressable category marker so the rejection
  // text is directly actionable.
  mlir::emitRemark(op->getLoc()) << "refcount-opt: rejected: " << reason
                                 << cir::optRejectReasonMarker(rejectReason);
}

//===----------------------------------------------------------------------===//
// Helper: build a short string describing a "use" of the copy alloca that
// disqualified the elimination. The string includes:
//   - the user op's mnemonic (e.g. "cir.call", "cir.store", "cir.get_member")
//   - for cir.call/cir.try_call: the (possibly mangled) callee symbol in
//     quotes
//   - the operand index where the copy alloca was used
// This is appended to the always-on rejection remark so build logs can be
// post-processed to categorize what the dominant blocking sinks are.
//===----------------------------------------------------------------------===//
static std::string describeBlockingUse(mlir::OpOperand &use) {
  std::string out;
  llvm::raw_string_ostream os(out);
  auto *user = use.getOwner();
  os << user->getName().getStringRef();
  if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
    if (auto callee = call.getCalleeAttr())
      os << " to \"" << callee.getValue() << "\"";
    else
      os << " (indirect)";
  } else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
    if (auto callee = tryCall.getCalleeAttr())
      os << " to \"" << callee.getValue() << "\"";
    else
      os << " (indirect)";
  }
  os << " (operand " << use.getOperandNumber() << ")";

  // For cir.load uses, follow the loaded value to its first non-guaranteed
  // consumer to make the build log immediately actionable: the load itself
  // is just the value-based calling convention; what really matters is the
  // sink that consumes the loaded smart pointer.
  if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
    auto result = loadOp.getResult();
    for (auto &consumeUse : result.getUses()) {
      auto *consumer = consumeUse.getOwner();
      os << " -> consumed by " << consumer->getName().getStringRef();
      if (auto call = mlir::dyn_cast<cir::CallOp>(consumer)) {
        if (auto callee = call.getCalleeAttr())
          os << " to \"" << callee.getValue() << "\"";
        else
          os << " (indirect)";
      } else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(consumer)) {
        if (auto callee = tryCall.getCalleeAttr())
          os << " to \"" << callee.getValue() << "\"";
        else
          os << " (indirect)";
      }
      os << " (operand " << consumeUse.getOperandNumber() << ")";
      break; // only the first consumer to keep the remark short
    }
  }
  return out;
}

//===----------------------------------------------------------------------===//
// Sub-classify an intervening use of the copy alloca
// into benign-read / liveness-extending / escape, so the missed-remark
// sub-histogram shows how much of the InterveningUse blocker is a genuine
// (unliftable) escape vs a read/liveness use a broader analysis could
// whitelist. Returns the sub-reason and its per-reason counter.
//===----------------------------------------------------------------------===//
namespace {
struct InterveningUseClass {
  cir::OptRejectReason reason;
  llvm::TrackingStatistic *counter;
};
} // namespace

static InterveningUseClass classifyInterveningUse(mlir::OpOperand &use) {
  mlir::Operation *user = use.getOwner();
  // Escape: the copy's address is captured into other storage or returned.
  if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
    if (use.getOperandNumber() == 0) // stored as a VALUE -> address escapes
      return {cir::OptRejectReason::RcInterveningEscape,
              &NumRefcountOptRejectedInterveningEscape};
    // Stored INTO the copy (address operand) -> reassignment, liveness use.
    return {cir::OptRejectReason::RcInterveningLivenessExtending,
            &NumRefcountOptRejectedInterveningLivenessExt};
  }
  if (mlir::isa<cir::ReturnOp>(user))
    return {cir::OptRejectReason::RcInterveningEscape,
            &NumRefcountOptRejectedInterveningEscape};
  // A load whose value never reaches a call is a benign read (does not extend
  // the refcounted object's liveness); a load feeding a call is liveness-
  // extending.
  if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
    for (auto &u : loadOp.getResult().getUses())
      if (mlir::isa<cir::CallOp, cir::TryCallOp>(u.getOwner()))
        return {cir::OptRejectReason::RcInterveningLivenessExtending,
                &NumRefcountOptRejectedInterveningLivenessExt};
    return {cir::OptRejectReason::RcInterveningBenignRead,
            &NumRefcountOptRejectedInterveningBenignRead};
  }
  // A call / try_call use, or any other unmodeled use: conservatively
  // liveness-extending (addressable — a smarter analysis could prove it
  // benign or whitelist it like the consume-by-value sink path).
  return {cir::OptRejectReason::RcInterveningLivenessExtending,
          &NumRefcountOptRejectedInterveningLivenessExt};
}

// Opt-in, default off. -ftrivial-auto-var-init=zero gives every local a
// `cir.libc.memset` before its constructor runs. On the copy's alloca that
// memset precedes the copy constructor, which overwrites it, so it can
// observe nothing about the pair; counting it as an intervening use rejected
// every candidate in a build with automatic variable initialization.
static llvm::cl::opt<bool> ClRefcountOptAllowInitMemset(
    "cir-refcount-opt-allow-init-memset", llvm::cl::init(false),
    llvm::cl::Hidden,
    llvm::cl::desc("cir-refcount-opt: a memset of the copy's alloca that "
                   "runs before the copy constructor is not an intervening "
                   "use"));

static bool isInitMemsetBeforeCopy(mlir::Operation *user,
                                   mlir::Operation *copyCall) {
  if (!ClRefcountOptAllowInitMemset || !mlir::isa<cir::MemSetOp>(user))
    return false;
  mlir::Operation *copyInBlock =
      user->getBlock()->findAncestorOpInBlock(*copyCall);
  return copyInBlock && user->isBeforeInBlock(copyInBlock);
}

// The pair is going away and the copy's alloca with it: drop the
// initialization memsets isInitMemsetBeforeCopy accepted, and the casts that
// fed only them. The redirect in eliminatePair would otherwise point them at
// the SOURCE and zero the live original.
static void eraseInitMemsets(mlir::Value dstPtr, mlir::Operation *copyCall) {
  if (!ClRefcountOptAllowInitMemset)
    return;
  llvm::SmallVector<mlir::Value, 4> worklist{dstPtr};
  llvm::SmallVector<mlir::Operation *, 4> casts;
  while (!worklist.empty()) {
    mlir::Value val = worklist.pop_back_val();
    for (mlir::Operation *user : llvm::make_early_inc_range(val.getUsers())) {
      if (isInitMemsetBeforeCopy(user, copyCall)) {
        user->erase();
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
        casts.push_back(cast);
        worklist.push_back(cast.getResult());
      }
    }
  }
  for (mlir::Operation *cast : llvm::reverse(casts))
    if (cast->use_empty())
      cast->erase();
}

//===----------------------------------------------------------------------===//
// Benign, non-escaping use of a LOADED refcounted value (refcount
// callee escape-modeling / InterveningUse BenignRead whitelist). Reading the
// loaded pointer bits for a comparison (`p == q`) or a pointer-to-bool test
// (`if (p)`) neither extends the refcounted object's liveness (no call takes
// ownership of the value) nor lets the value escape (no store to non-local
// storage, no return). Such a use is safe to keep when the copy/param elision
// fires: eliminatePair redirects the load to the (live,
// source-modified-checked) original, so the compare/test observes the identical
// pointer value. Calls, stores and returns are deliberately EXCLUDED — those
// are ownership/liveness-extending (handled by the guaranteed/sink call-use
// path) or are genuine escapes.
//===----------------------------------------------------------------------===//
static bool isBenignLoadedValueUse(mlir::OpOperand &use) {
  mlir::Operation *user = use.getOwner();
  if (mlir::isa<cir::CmpOp>(user))
    return true;
  if (auto cast = mlir::dyn_cast<cir::CastOp>(user))
    return cast.getKind() == cir::CastKind::ptr_to_bool;
  return false;
}

//===----------------------------------------------------------------------===//
// What the pass knows about a callee: its `cir.refcounted_member` attribute.
//
// CIRGen decides it from the clang AST (CIRGenRefcountedMember.cpp), on
// declarations as well as definitions, and fat objects carry it, so the pass
// decides the same way in a TU compile and on a module cir-link merges. A
// callee without the attribute is nothing to the pass: not a refcounted
// copy, move or destructor, not a read-only accessor, not a sink.
//===----------------------------------------------------------------------===//
static cir::RefcountedMemberAttr getRefcountedMember(cir::FuncOp func) {
  if (!func)
    return {};
  return func->getAttrOfType<cir::RefcountedMemberAttr>(
      cir::RefcountedMemberAttr::getAttrName());
}

static bool hasRole(cir::FuncOp func, cir::RefcountRole role) {
  cir::RefcountedMemberAttr member = getRefcountedMember(func);
  return member && member.getRole() == role;
}

// The census bits are statistics only; see RefcountedMemberAttr.
static bool hasCensus(cir::FuncOp func, cir::RefcountCensus bit) {
  cir::RefcountedMemberAttr member = getRefcountedMember(func);
  return member && cir::bitEnumContainsAll(member.getCensus(), bit);
}

//===----------------------------------------------------------------------===//
// Under -cir-object-ops a complete-object constructor call sits in a
// cir.obj.init and a destruction in a cir.obj.destroy, and the operation says
// what the call does: the construction kind and the ownership class of the
// object. For such a call the pass reads the operation; for any other call,
// the callee's refcount role.
//===----------------------------------------------------------------------===//
static cir::ObjInitOp objInitOf(cir::CallOp call) {
  auto init = mlir::dyn_cast_or_null<cir::ObjInitOp>(call->getParentOp());
  return init && cir::isObjInitCall(init, call) ? init : cir::ObjInitOp();
}

// The cir.obj.destroy whose destructor call `call` is.
static cir::ObjDestroyOp objDestroyOf(cir::CallOp call) {
  auto destroy = mlir::dyn_cast_or_null<cir::ObjDestroyOp>(call->getParentOp());
  if (!destroy || destroy.getArray() || !destroy.getDtorAttr() ||
      destroy.getDtorAttr() != call.getCalleeAttr())
    return {};
  return destroy;
}

static bool isRefcountedInit(cir::ObjInitOp init, cir::ObjInitKind kind) {
  return init.getKind() == kind &&
         init.getOwnership() == cir::OwnershipClass::Refcounted;
}

//===----------------------------------------------------------------------===//
// Copy constructor detection: the owner class's copy constructor of a
// refcounted family. Returns the family's counter index, or -1.
//===----------------------------------------------------------------------===//
int RefcountOptPass::matchRefcountedTypeEntry(cir::CallOp call) {
  cir::FuncOp calleeFunc = call.getDirectCallee(*symTable);
  cir::RefcountedMemberAttr member = getRefcountedMember(calleeFunc);
  if (!member || member.getRole() != cir::RefcountRole::Copy ||
      member.getFamily() == cir::RefcountFamily::None)
    return -1;
  return static_cast<int>(member.getFamily()) - 1;
}

bool RefcountOptPass::isRefcountedCopy(cir::CallOp call) {
  if (cir::ObjInitOp init = objInitOf(call))
    return isRefcountedInit(init, cir::ObjInitKind::Copy);
  return matchRefcountedTypeEntry(call) >= 0;
}

// Per-family candidate counters, indexed by RefcountFamily - 1. Keep them in
// the enum's order; the static_assert catches a family added to one and not
// the other.
static llvm::TrackingStatistic *const kRecognizedTypeCounters[] = {
    &NumRefcountOptCandidateSharedPtr,
    &NumRefcountOptCandidateIntrusiveRefCntPtr,
    &NumRefcountOptCandidateScopedRefptr,
    &NumRefcountOptCandidateRefPtr,
    &NumRefcountOptCandidateIntrusivePtr,
    &NumRefcountOptCandidateRetainRelease,
};
static_assert(std::size(kRecognizedTypeCounters) ==
                  static_cast<size_t>(cir::RefcountFamily::RetainRelease),
              "every RefcountFamily needs a candidate counter");

//===----------------------------------------------------------------------===//
// Type-widening detector. STATISTICS ONLY.
//
// An unrecognized type is invisible to every reject counter: `runOnOperation`
// only collects candidates for which `isRefcountedCopy` holds, so a refcounted
// type missing from the registry produces no record at all. CIRGen marks the
// copy constructor of a copyable owning pointer-like class that the registry
// does not know (census `unregistered_pointer_like`, the class name as the
// label); this counts the copies that reach one and names the class, so the
// registry can be widened one type at a time. Nothing here gates a decision.
//===----------------------------------------------------------------------===//
void RefcountOptPass::detectUnrecognizedRefcountedType(cir::CallOp call) {
  cir::FuncOp calleeFunc = call.getDirectCallee(*symTable);
  if (!hasCensus(calleeFunc, cir::RefcountCensus::unregistered_pointer_like))
    return;

  // Skip structural self-delegation. A copy-ctor DEFINITION emitted into this
  // module calls the copy ctor of the same record: clang emits both the
  // complete-object (C1) and base-object (C2) constructors, and C1's body calls
  // C2. That call is not a copy SITE -- it is the ctor implementing itself.
  // Counting it doubles every type whose ctor is header-defined. Same for a
  // copy ctor delegating to a base subobject's copy ctor of the same record.
  if (auto parentFunc = call->getParentOfType<cir::FuncOp>()) {
    auto parentCtor = mlir::dyn_cast_if_present<cir::CXXCtorAttr>(
        parentFunc.getCxxSpecialMemberAttr());
    auto calleeCtor = mlir::dyn_cast_if_present<cir::CXXCtorAttr>(
        calleeFunc.getCxxSpecialMemberAttr());
    if (parentCtor && calleeCtor &&
        parentCtor.getType() == calleeCtor.getType())
      return;
  }

  ++NumRefcountOptTypeUnrecognizedCandidate;
  // The class name is the payload -- the counter only sizes the pile, the name
  // says which registry entry would collect it. Op-attached so the embedded
  // record carries the enclosing mangled function and the pile can be ranked
  // by caller.
  if (emitMissedRemarks) {
    mlir::StringAttr label = getRefcountedMember(calleeFunc).getLabel();
    cir::emitOptimizationRemarkAnalysis(
        call, "cir-refcount-opt",
        llvm::Twine("unrecognized refcounted-type candidate: ") +
            (label ? label.getValue() : llvm::StringRef()));
  }
}

//===----------------------------------------------------------------------===//
// Move-constructor detection.
//
// Mirrors `isRefcountedCopy` for the owner's move constructor. Used to
// recognize the pervasive "consume by value" sink pattern where a pass-by-value
// parameter is later moved into another local (e.g. a member field
// materialization) — a move-from-source use is value-preserving from the
// caller's standpoint (the destination steals the refcount, the source's
// dtor becomes a no-op), so it does not break the "guaranteed parameter"
// invariant in `isGuaranteedParameter`.
//===----------------------------------------------------------------------===//
bool RefcountOptPass::isRefcountedMove(cir::CallOp call) {
  if (cir::ObjInitOp init = objInitOf(call))
    return isRefcountedInit(init, cir::ObjInitKind::Move);
  return hasRole(call.getDirectCallee(*symTable), cir::RefcountRole::Move);
}

//===----------------------------------------------------------------------===//
// Destructor detection: a destructor that releases a reference, the owner's
// or an auxiliary class's (a shared_ptr control block).
//===----------------------------------------------------------------------===//
bool RefcountOptPass::isRefcountedDtor(cir::CallOp call) {
  if (cir::ObjDestroyOp destroy = objDestroyOf(call))
    return destroy.getOwnership() == cir::OwnershipClass::Refcounted;
  return hasRole(call.getDirectCallee(*symTable), cir::RefcountRole::Destroy);
}

bool RefcountOptPass::isRefcountedMoveOut(cir::CallOp call) {
  return hasRole(call.getDirectCallee(*symTable), cir::RefcountRole::MoveOut);
}

bool RefcountOptPass::isSmartPtrReadAccessor(cir::CallOp call) {
  return isSmartPtrReadAccessorImpl(call);
}

bool RefcountOptPass::isSmartPtrReadAccessor(cir::TryCallOp call) {
  return isSmartPtrReadAccessorImpl(call);
}

// A const member of the family that only reads the pointer (`operator*`,
// `operator->`, `operator bool`, `get`, `use_count`, ...): it cannot publish
// the underlying storage, so it cannot break the elimination's invariant.
template <typename CallLikeOp>
bool RefcountOptPass::isSmartPtrReadAccessorImpl(CallLikeOp call) {
  return hasRole(call.getDirectCallee(*symTable), cir::RefcountRole::Observer);
}

bool RefcountOptPass::isTransparentPtrCast(mlir::Operation *op) {
  if (mlir::isa<cir::BaseClassAddrOp>(op))
    return true;
  if (auto castOp = mlir::dyn_cast<cir::CastOp>(op))
    return castOp.getKind() == cir::CastKind::bitcast;
  return false;
}

bool RefcountOptPass::copyDestIsStandaloneAlloca(mlir::Value ptr) {
  mlir::Value root = ptr;
  while (auto *defOp = root.getDefiningOp()) {
    if (!isTransparentPtrCast(defOp))
      break;
    root = defOp->getOperand(0);
  }
  return root.getDefiningOp<cir::AllocaOp>() != nullptr;
}

template <typename CallLikeOp>
bool RefcountOptPass::isGuaranteedCallUse(CallLikeOp call,
                                          unsigned operandIdx) {
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;

  // use_count(), unique() and expired() return the number of owners, which
  // the copy being removed is one of.
  if (hasRole(calleeFunc, cir::RefcountRole::CountObserver))
    return false;

  // The callee must have a body (not just a declaration).
  if (calleeFunc.isDeclaration())
    return false;

  // Check if the callee's parameter at the operand index is guaranteed-safe.
  const auto &summary = getOrComputeSummary(calleeFunc);
  if (operandIdx >= summary.guaranteedParams.size())
    return false;

  return summary.guaranteedParams[operandIdx];
}

// Explicit instantiations for CallOp and TryCallOp.
template bool RefcountOptPass::isGuaranteedCallUse<cir::CallOp>(cir::CallOp,
                                                                unsigned);
template bool
RefcountOptPass::isGuaranteedCallUse<cir::TryCallOp>(cir::TryCallOp, unsigned);

template <typename CallLikeOp>
bool RefcountOptPass::isSinkCallUse(CallLikeOp call, unsigned operandIdx) {
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;

  if (hasRole(calleeFunc, cir::RefcountRole::CountObserver))
    return false;

  // For declaration-only callees, fall back to the mangled-name whitelist.
  // This is what unlocks `vector::push_back(T&&)` etc. directly at the
  // call site (without needing to descend into the body, which we don't
  // have). The caller MUST do an additional source-liveness check.
  if (calleeFunc.isDeclaration())
    return isConsumeByValueSinkDecl(call, operandIdx);

  // For callees we can analyze, look up the precomputed sink-param summary.
  // sinkParams subsumes guaranteedParams (every guaranteed param is also a
  // sink param), so this is a strict superset of `isGuaranteedCallUse`.
  const auto &summary = getOrComputeSummary(calleeFunc);
  bool accepted =
      operandIdx < summary.sinkParams.size() && summary.sinkParams[operandIdx];

  // Detector. This is the ONLY hook that can observe
  // a real container sink: header-only container templates have bodies, so they
  // reach this path and never the mangled-name whitelist above.
  recordDefinedSinkUse(call, calleeFunc, accepted);

  return accepted;
}

template bool RefcountOptPass::isSinkCallUse<cir::CallOp>(cir::CallOp,
                                                          unsigned);
template bool RefcountOptPass::isSinkCallUse<cir::TryCallOp>(cir::TryCallOp,
                                                             unsigned);

//===----------------------------------------------------------------------===//
// Whitelist: STL container "consume by value" sinks (declarations).
//
// CIRGen marks a std owning container's element-inserting member
// (`push_back`, `emplace_back`, ... on vector, deque, list, ...) whose element
// parameter is taken by value or by rvalue reference with role
// `consume_sink`: both MOVE FROM the source.
//
// SAFETY: A sink callee MOVES FROM the value passed in. Allowing this at the
// caller's elimination site is only sound when the caller's source is
// provably dead afterwards (the source-liveness gate). This whitelist is
// strictly an enumeration of declarations whose contract guarantees move-from
// semantics — it does not bypass the liveness check.
//===----------------------------------------------------------------------===//

// STATISTICS ONLY: the label of an ownership-taking entry point of an observed
// container (`Class::method`, census `container_entry`), or empty.
static llvm::StringRef observedContainerSinkEntry(cir::FuncOp calleeFunc) {
  if (!hasCensus(calleeFunc, cir::RefcountCensus::container_entry))
    return {};
  mlir::StringAttr label = getRefcountedMember(calleeFunc).getLabel();
  return label ? label.getValue() : llvm::StringRef();
}

//===----------------------------------------------------------------------===//
// Sink-widening detector.
//
// Every bail-out below is a site where a refcounted value reached a callee we
// cannot see the body of, and the hand-curated whitelist declined it. Which
// bail-out fired says what a widening would have to change: a non-std mangling
// means the whitelist structurally cannot reach the callee, whereas a
// const-reference parameter means there is nothing to reach — the callee
// copies. Measurement only; the return is always false, so classifying a site
// cannot change whether it is accepted.
//===----------------------------------------------------------------------===//
template <typename CallLikeOp>
bool RefcountOptPass::recordSinkMiss(CallLikeOp call,
                                     cir::OptRejectReason reason,
                                     llvm::StringRef calleeName) {
  const char *label = nullptr;
  switch (reason) {
  case cir::OptRejectReason::RcSinkUnrecognizedNonStdCallee:
    ++NumRefcountOptSinkUnrecognizedNonStdCallee;
    label = "non-std callee";
    break;
  case cir::OptRejectReason::RcSinkUnrecognizedStdContainer:
    ++NumRefcountOptSinkUnrecognizedStdContainer;
    label = "unwhitelisted std container";
    break;
  case cir::OptRejectReason::RcSinkUnrecognizedStdMethod:
    ++NumRefcountOptSinkUnrecognizedStdMethod;
    label = "unwhitelisted method";
    break;
  case cir::OptRejectReason::RcSinkUnrecognizedOperandPosition:
    ++NumRefcountOptSinkUnrecognizedOperandPosition;
    label = "operand position not inspected";
    break;
  case cir::OptRejectReason::RcSinkParamByReference:
    ++NumRefcountOptSinkParamByReference;
    label = "parameter is by-reference (copies, not a sink)";
    break;
  default:
    llvm_unreachable("recordSinkMiss called with a non-sink-detector reason");
  }

  // The callee's mangled name is the payload: the counters say how big each
  // bucket is, only the name says WHICH entry point to whitelist.
  //
  // Emitted through the op-attached analysis helper rather than a loc-only
  // mlir::emitRemark, because that helper is what calls attachEnclosingSymbol
  // — and the enclosing mangled function is the key that joins these records
  // to the -fstd-lib-stats API census (see collectEmbeddedRecord's `func`).
  // A loc-only remark reaches the section with func=null and can then only be
  // attributed by file path, which is library granularity, not caller
  // granularity. Under -fclangir-emit-pass-remarks=embed these records land in
  // `.cir_opportunity` with kind="analysis", so they stay clear of the
  // kind=="missed" stream that must keep matching the rejection counters.
  if (emitMissedRemarks)
    cir::emitOptimizationRemarkAnalysis(call, "cir-refcount-opt",
                                        llvm::Twine("sink candidate (") +
                                            label + "): " + calleeName);
  return false;
}

//===----------------------------------------------------------------------===//
// Defined-callee sink detector.
//
// Counterpart to recordSinkMiss for callees that DO have a body. The whitelist
// detectors can never see a real owning container: std::vector,
// folly::fbvector, folly::small_vector and F14 are header-only class templates,
// so the TU that uses them emits their definitions and `isSinkCallUse` routes
// them through the sinkParams summary. Without this hook their frequency reads
// as zero, which is indistinguishable from "this pattern does not occur".
//
// Both outcomes are counted, not just the failures. A bucket that only fills on
// rejection cannot tell "never seen" from "always accepted", and the whole
// point of the exercise is to know the frequency either way.
//===----------------------------------------------------------------------===//
template <typename CallLikeOp>
void RefcountOptPass::recordDefinedSinkUse(CallLikeOp call,
                                           cir::FuncOp calleeFunc,
                                           bool accepted) {
  llvm::StringRef entry = observedContainerSinkEntry(calleeFunc);
  bool isContainer = !entry.empty();

  if (!isContainer) {
    // Only the declined half of the non-container population is interesting:
    // the accepted half is ordinary cross-function sink success, already
    // visible through NumSinkPairsEliminated.
    if (!accepted)
      ++NumRefcountOptSinkNonContainerDeclined;
    return;
  }

  const char *label;
  if (accepted) {
    ++NumRefcountOptSinkContainerRecognized;
    label = "container sink accepted";
  } else {
    ++NumRefcountOptSinkContainerDeclined;
    label = "container sink declined";
  }

  // Payload is `Class::method` (the attribute's label) rather than the mangled
  // name: a template instantiation's mangled name carries the full argument
  // list, which would fragment the ranking into one bucket per element type.
  // Op-attached for the same reason as recordSinkMiss — it is what carries the
  // enclosing mangled function into the embedded record.
  if (emitMissedRemarks)
    cir::emitOptimizationRemarkAnalysis(call, "cir-refcount-opt",
                                        llvm::Twine("sink candidate (") +
                                            label + "): " + entry);
}

template <typename CallLikeOp>
bool RefcountOptPass::isConsumeByValueSinkDecl(CallLikeOp call,
                                               unsigned operandIdx) {
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;

  // We only apply this whitelist to declarations (no body to analyze). For
  // callees with bodies, the regular guaranteed/sink summary handles them.
  if (!calleeFunc.isDeclaration())
    return false;

  llvm::StringRef name = calleeFunc.getName();

  // The interesting operand must be operand 1 (the value). Operand 0 is
  // the implicit `this` and is read-only on the container. Anything beyond
  // operand 1 (e.g. `insert(it, T&&)`) is not handled by this whitelist.
  if (operandIdx != 1)
    return recordSinkMiss(
        call, cir::OptRejectReason::RcSinkUnrecognizedOperandPosition, name);

  // Loc-only, for the unprefixed "matched" debug remark at the bottom of this
  // function: it is not a classified detector, so it deliberately stays out of
  // the [CIR-PASS-ANALYSIS:] stream and out of the embedded section.
  // The sink-widening census below says why a declaration was declined; it
  // is read off the census bits and never changes the answer.
  if (!hasCensus(calleeFunc, cir::RefcountCensus::std))
    return recordSinkMiss(
        call, cir::OptRejectReason::RcSinkUnrecognizedNonStdCallee, name);
  if (!hasCensus(calleeFunc, cir::RefcountCensus::owning_container))
    return recordSinkMiss(
        call, cir::OptRejectReason::RcSinkUnrecognizedStdContainer, name);
  if (!hasCensus(calleeFunc, cir::RefcountCensus::sink_method))
    return recordSinkMiss(
        call, cir::OptRejectReason::RcSinkUnrecognizedStdMethod, name);
  if (!hasRole(calleeFunc, cir::RefcountRole::ConsumeSink))
    return recordSinkMiss(call, cir::OptRejectReason::RcSinkParamByReference,
                          name);

  if (emitMissedRemarks)
    mlir::emitRemark(call->getLoc()) << "DEBUG sink: matched " << name;
  return true;
}

template bool
RefcountOptPass::isConsumeByValueSinkDecl<cir::CallOp>(cir::CallOp, unsigned);
template bool
RefcountOptPass::isConsumeByValueSinkDecl<cir::TryCallOp>(cir::TryCallOp,
                                                          unsigned);

bool RefcountOptPass::isSourceDeadAfter(mlir::Value srcPtr, mlir::Operation *op,
                                        PointsToAnalysis &pta,
                                        LiveObjectAnalysis &liveObjects) {
  // Conservative correctness rule: the source must be a LOCAL ALLOCA that
  // we own (so that move-from is contained to this scope), and after the
  // consumer call `op` the source must not be VALUE-READ (only allowed
  // tail uses are: the source's own destructor — which becomes a no-op on
  // a moved-from refcounted object — and lifetime markers).
  //
  // We do NOT use `LiveObjectAnalysis::getOut(op)` directly because that
  // analysis classifies the destructor itself as a use that keeps the
  // source live: with that signal, NO local with a non-trivial dtor would
  // ever appear "dead" before scope exit. Instead, we walk srcPtr's use
  // list and scan operations in the same block that come AFTER `op`,
  // accepting only dtors and lifetime markers.

  // Source must look like a local alloca (or a transparent cast of one).
  mlir::Value root = srcPtr;
  while (root && !root.getDefiningOp<cir::AllocaOp>()) {
    auto *defOp = root.getDefiningOp();
    if (!defOp || !isTransparentPtrCast(defOp))
      return false;
    root = defOp->getOperand(0);
  }
  if (!root || !root.getDefiningOp<cir::AllocaOp>())
    return false;

  // Uses are ordered by position below, which sees no back edge. A consumer
  // in a loop that does not also hold the source runs again with the source
  // live from the previous iteration, and a goto can jump back to code that
  // reads the source.
  mlir::Operation *srcAlloca = root.getDefiningOp();
  for (mlir::Operation *p = op->getParentOp(); p; p = p->getParentOp()) {
    if (p->isAncestor(srcAlloca))
      break;
    if (mlir::isa<cir::LoopOpInterface>(p))
      return false;
  }
  if (auto func = op->getParentOfType<cir::FuncOp>()) {
    bool jumps = func.walk([](mlir::Operation *o) {
                       return mlir::isa<cir::GotoOp, cir::IndirectBrOp>(o)
                                  ? mlir::WalkResult::interrupt()
                                  : mlir::WalkResult::advance();
                     })
                     .wasInterrupted();
    if (jumps)
      return false;
  }

  // (NOTE: We deliberately do NOT call `pta.escaped(root)` here. PTA flags
  // any alloca whose address is passed to an external call (including the
  // copy ctor itself) as escaped — far too coarse for our purposes. The
  // structural use-walk below is the actual safety check.)

  // PTA-level early reject: if the source maps to "unknown" we can't reason
  // about its provenance. Stale-reference-into-container patterns surface
  // this way (the staleField loop above).
  auto srcIt = pta.valPointsTo.find(srcPtr);
  if (srcIt != pta.valPointsTo.end()) {
    for (auto obj : srcIt->second) {
      if (obj == pta.unknown())
        return false;
    }
  }

  // Collect ALL aliased values for the source alloca through transparent
  // pointer casts (mirroring `sourceModifiedBetween`).
  llvm::SmallPtrSet<mlir::Value, 8> srcAliases;
  llvm::SmallVector<mlir::Value, 4> aliasWorklist;
  srcAliases.insert(root);
  aliasWorklist.push_back(root);
  while (!aliasWorklist.empty()) {
    auto val = aliasWorklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();
      if (isTransparentPtrCast(user)) {
        if (auto result = user->getResult(0)) {
          if (srcAliases.insert(result).second)
            aliasWorklist.push_back(result);
        }
      }
    }
  }

  // Walk every use of every alias of the source. For each use, determine
  // whether it executes AFTER `op` in CFG order. After-op uses must be
  // either the source's destructor (refcounted dtor on a moved-from
  // refcounted object is a no-op) or a lifetime marker. Pre-op uses are
  // safe (they happen before the move) and are skipped.
  //
  // Ordering check: hoist `user` and `op` to the same block by walking up
  // through containing region/op pairs. If user's containing op (in op's
  // block) comes AFTER op, the use is after op. If they share an ancestor
  // op that contains both (use is in a different region of the same op),
  // we conservatively classify as "after op" — the use's region might be
  // entered after op completes (e.g. an exception cleanup region).
  if (!op->getBlock())
    return false;

  // Returns: -1 if user is strictly before op, 0 if user is op itself or
  // a descendant inside op's regions, +1 if user is strictly after op (in
  // execution order). On failure to determine (cross-region with no
  // shared common ancestor), returns +1 (conservative — treat as after).
  //
  // Strategy: hoist user and op upward through their parent ops until
  // they share a block, then use mlir::Operation::isBeforeInBlock.
  auto compareToOp = [&](mlir::Operation *user) -> int {
    // Build the ancestor chain of op up to ModuleOp.
    llvm::SmallPtrSet<mlir::Operation *, 8> opAncestors;
    for (mlir::Operation *o = op; o; o = o->getParentOp())
      opAncestors.insert(o);

    // Walk user up; for each ancestor, check if it shares a block with
    // any ancestor of op.
    for (mlir::Operation *u = user; u; u = u->getParentOp()) {
      // If u is op or one of op's ancestors, user is inside op.
      if (opAncestors.contains(u))
        return 0;
      // Find the deepest ancestor of op that shares u's block.
      for (mlir::Operation *o = op; o; o = o->getParentOp()) {
        if (o->getBlock() == u->getBlock()) {
          if (u == o)
            return 0;
          return u->isBeforeInBlock(o) ? -1 : +1;
        }
      }
    }
    return +1;
  };

  for (mlir::Value alias : srcAliases) {
    for (auto &use : alias.getUses()) {
      auto *user = use.getOwner();
      if (cir::isObjectOpOperand(use))
        continue;

      // Skip the consumer call itself and transparent casts that feed it.
      if (user == op)
        continue;
      if (isTransparentPtrCast(user))
        continue;

      int rel = compareToOp(user);
      if (rel < 0)
        continue; // before op — irrelevant
      if (rel == 0)
        continue; // inside op — safe (the consumer call uses the source)

      // After-op uses: allow only dtor and lifetime markers.
      if (mlir::isa<cir::LifetimeEndOp>(user) ||
          mlir::isa<cir::LifetimeStartOp>(user))
        continue;
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isRefcountedDtor(call))
          continue;
      }
      // Any other use after `op` reads the source's value — REJECT.
      return false;
    }
  }

  return true;
}

cir::CallOp RefcountOptPass::findMatchingDtor(mlir::Value dstPtr) {
  auto dtors = findAllMatchingDtors(dstPtr);
  return dtors.empty() ? cir::CallOp{} : dtors[0];
}

llvm::SmallVector<cir::CallOp, 2>
RefcountOptPass::findAllMatchingDtors(mlir::Value dstPtr) {
  // Look through transparent casts (base_class_addr, bitcast) to find
  // ALL destructor calls. With exception handling, there may be multiple
  // dtors (one per control flow path).
  llvm::SmallVector<cir::CallOp, 2> dtors;
  llvm::SmallVector<mlir::Value, 4> worklist;
  worklist.push_back(dstPtr);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isRefcountedDtor(call))
          dtors.push_back(call);
      }
      // Follow through transparent pointer casts.
      if (isTransparentPtrCast(user)) {
        if (auto result = user->getResult(0))
          worklist.push_back(result);
      }
    }
  }
  return dtors;
}

bool RefcountOptPass::calleeMayWriteMemory(cir::FuncOp func, unsigned depth) {
  if (!func || func.isDeclaration() || func.getBody().empty() || depth > 4)
    return true;
  // The body describes the callee only if the call reaches it: a weak,
  // linkonce (non-ODR) or common definition can be replaced at link time,
  // and an external definition that is not dso_local can be preempted by
  // another library at load time.
  if (cir::isInterposableLinkage(func.getLinkage()) ||
      (func.getLinkage() == cir::GlobalLinkageKind::ExternalLinkage &&
       !func.getDsoLocal()))
    return true;
  auto it = mayWriteMemoryCache.find(func.getOperation());
  if (it != mayWriteMemoryCache.end())
    return it->second;
  // Pessimistic while the walk is in progress: recursion means "may write".
  mayWriteMemoryCache[func.getOperation()] = true;
  bool writes =
      func.walk([&](mlir::Operation *op) {
            if (op == func.getOperation())
              return mlir::WalkResult::advance();
            // An ordered or volatile access synchronizes with code this
            // walk does not see: count it as a write.
            if (auto load = mlir::dyn_cast<cir::LoadOp>(op))
              if (load.getIsVolatile() || load.getMemOrder())
                return mlir::WalkResult::interrupt();
            if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
              if (store.getIsVolatile() || store.getMemOrder())
                return mlir::WalkResult::interrupt();
            if (mlir::isa<cir::AllocaOp, cir::LoadOp, cir::ConstantOp,
                          cir::GetMemberOp, cir::CastOp, cir::BaseClassAddrOp,
                          cir::BinOp, cir::UnaryOp, cir::CmpOp, cir::IfOp,
                          cir::ScopeOp, cir::YieldOp, cir::ReturnOp,
                          cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
              return mlir::WalkResult::advance();
            if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
              mlir::Value addr = store.getAddr();
              while (auto *def = addr.getDefiningOp()) {
                if (!mlir::isa<cir::CastOp, cir::BaseClassAddrOp,
                               cir::GetMemberOp>(def))
                  break;
                addr = def->getOperand(0);
              }
              auto alloca = addr.getDefiningOp<cir::AllocaOp>();
              if (alloca && alloca->getParentOfType<cir::FuncOp>() == func)
                return mlir::WalkResult::advance();
              return mlir::WalkResult::interrupt();
            }
            if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
              if (isSmartPtrReadAccessor(call) ||
                  !calleeMayWriteMemory(call.getDirectCallee(*symTable),
                                        depth + 1))
                return mlir::WalkResult::advance();
            }
            return mlir::WalkResult::interrupt();
          })
          .wasInterrupted();
  mayWriteMemoryCache[func.getOperation()] = writes;
  return writes;
}

std::optional<unsigned> RefcountOptPass::returnedArgument(cir::FuncOp func,
                                                          unsigned depth) {
  if (!func || func.isDeclaration() || depth > 4 ||
      cir::isInterposableLinkage(func.getLinkage()) ||
      (func.getLinkage() == cir::GlobalLinkageKind::ExternalLinkage &&
       !func.getDsoLocal()))
    return std::nullopt;
  cir::ReturnOp ret;
  if (func.walk([&](cir::ReturnOp r) {
            if (ret)
              return mlir::WalkResult::interrupt();
            ret = r;
            return mlir::WalkResult::advance();
          })
          .wasInterrupted() ||
      !ret || ret.getNumOperands() != 1)
    return std::nullopt;
  // Follow the value back through the slots CIRGen spills it to (one store,
  // otherwise only loads) and through calls that return an argument.
  mlir::Value value = ret.getOperand(0);
  for (unsigned steps = 0; steps < 8; ++steps) {
    if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(value))
      return arg.getOwner()->isEntryBlock() &&
                     arg.getOwner()->getParentOp() == func.getOperation()
                 ? std::optional<unsigned>(arg.getArgNumber())
                 : std::nullopt;
    if (auto load = value.getDefiningOp<cir::LoadOp>()) {
      auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || load.getIsVolatile())
        return std::nullopt;
      cir::StoreOp only;
      for (mlir::Operation *user : cir::nonDebugUsers(slot.getResult())) {
        if (mlir::isa<cir::LoadOp>(user))
          continue;
        auto store = mlir::dyn_cast<cir::StoreOp>(user);
        if (!store || store.getAddr() != slot.getResult() || only)
          return std::nullopt;
        only = store;
      }
      if (!only)
        return std::nullopt;
      value = only.getValue();
      continue;
    }
    if (auto call = value.getDefiningOp<cir::CallOp>()) {
      std::optional<unsigned> index =
          returnedArgument(call.getDirectCallee(*symTable), depth + 1);
      if (!index || *index >= call.getArgOperands().size())
        return std::nullopt;
      value = call.getArgOperands()[*index];
      continue;
    }
    return std::nullopt;
  }
  return std::nullopt;
}

void RefcountOptPass::forwardReturnedArguments(mlir::Operation *op) {
  llvm::SmallVector<cir::CallOp> copies;
  op->walk([&](cir::CallOp call) {
    if (isRefcountedCopy(call) && call.getNumOperands() > 1)
      copies.push_back(call);
  });
  for (cir::CallOp copy : copies) {
    while (auto inner = copy.getOperand(1).getDefiningOp<cir::CallOp>()) {
      cir::FuncOp callee = inner.getDirectCallee(*symTable);
      std::optional<unsigned> index = returnedArgument(callee);
      if (!index || *index >= inner.getArgOperands().size())
        break;
      mlir::Value arg = inner.getArgOperands()[*index];
      if (arg.getType() != copy.getOperand(1).getType())
        break;
      copy->setOperand(1, arg);
      // A debug use keeps the call, as does anything else reading its result.
      bool unused = inner->use_empty(); // debug-uses: a debug use keeps it
      if (unused && !calleeMayWriteMemory(callee))
        inner->erase();
    }
  }
}

bool RefcountOptPass::isPrivateSlot(
    const llvm::SmallPtrSetImpl<mlir::Value> &aliases) {
  // A call result nothing reads: unused, or only stored into a slot (the
  // `tmp.try.call.res` of a call in a synthetic try) whose loads are unused.
  auto isUnusedResult = [](mlir::Value result) {
    for (auto &use : result.getUses()) {
      auto store = mlir::dyn_cast<cir::StoreOp>(use.getOwner());
      if (!store || store.getValue() != result)
        return false;
      auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot)
        return false;
      for (auto &slotUse : slot.getResult().getUses()) {
        mlir::Operation *slotUser = slotUse.getOwner();
        if (slotUser == store.getOperation() ||
            mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(slotUser))
          continue;
        auto load = mlir::dyn_cast<cir::LoadOp>(slotUser);
        if (!load || !load.getResult().use_empty())
          return false;
      }
    }
    return true;
  };
  for (mlir::Value alias : aliases) {
    for (auto &use : alias.getUses()) {
      auto *user = use.getOwner();
      if (isTransparentPtrCast(user) || cir::isObjectOpOperand(use) ||
          mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;
      if (auto load = mlir::dyn_cast<cir::LoadOp>(user))
        if (load.getAddr() == alias)
          continue;
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user))
        if (store.getAddr() == alias && store.getValue() != alias)
          continue;
      // The initialization memset of -ftrivial-auto-var-init writes the slot
      // and keeps nothing.
      if (auto memset = mlir::dyn_cast<cir::MemSetOp>(user))
        if (memset.getDst() == alias)
          continue;
      cir::FuncOp callee;
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(call))
          continue;
        callee = call.getDirectCallee(*symTable);
      } else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(tryCall))
          continue;
        callee = tryCall.getDirectCallee(*symTable);
      }
      mlir::Attribute sm = callee ? callee.getCxxSpecialMemberAttr() : nullptr;
      // The object's own constructor, destructor or assignment. An assignment
      // returns the object's address; that result must go nowhere, or the
      // object has a name this walk does not see.
      if (sm && use.getOperandNumber() == 0) {
        if (llvm::all_of(user->getResults(), isUnusedResult))
          continue;
        return false;
      }
      // The source of a copy or a move of the same kind of object.
      if (sm && use.getOperandNumber() == 1) {
        if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(sm))
          if (ctor.getCtorKind() == cir::CtorKind::Copy ||
              ctor.getCtorKind() == cir::CtorKind::Move)
            continue;
        if (auto assign = mlir::dyn_cast<cir::CXXAssignAttr>(sm))
          if (assign.getAssignKind() == cir::AssignKind::Copy ||
              assign.getAssignKind() == cir::AssignKind::Move)
            continue;
      }
      return false;
    }
  }
  return true;
}

bool RefcountOptPass::sourceModifiedBetween(cir::CallOp copyCall,
                                            cir::CallOp dtorCall,
                                            mlir::Value srcPtr) {
  windowMayObserveOwners = false;
  // Collect all values that alias the source (through transparent pointer
  // casts like base_class_addr and bitcast). Start from the alloca that the
  // source pointer is a cast of, if any, so that uses of the alloca itself
  // are seen too.
  mlir::Value srcRoot = srcPtr;
  while (auto *def = srcRoot.getDefiningOp()) {
    if (!isTransparentPtrCast(def))
      break;
    srcRoot = def->getOperand(0);
  }
  auto collectAliases = [&](mlir::Value start,
                            llvm::SmallPtrSetImpl<mlir::Value> &aliases) {
    llvm::SmallVector<mlir::Value, 4> aliasWorklist;
    aliases.insert(start);
    aliasWorklist.push_back(start);
    while (!aliasWorklist.empty()) {
      auto val = aliasWorklist.pop_back_val();
      for (auto &use : val.getUses()) {
        auto *user = use.getOwner();
        if (isTransparentPtrCast(user)) {
          if (auto result = user->getResult(0)) {
            if (aliases.insert(result).second)
              aliasWorklist.push_back(result);
          }
        }
      }
    }
  };
  llvm::SmallPtrSet<mlir::Value, 8> srcAliases;
  collectAliases(srcRoot, srcAliases);
  collectAliases(srcPtr, srcAliases);
  llvm::SmallPtrSet<mlir::Value, 8> copyAliases;
  collectAliases(copyCall.getOperand(0), copyAliases);

  // Eliminating the pair makes every read of the copy read the source, so
  // the source must hold the same pointer until the copy's destructor. Only
  // a source that no other code can reach has its writes all visible as uses
  // here: a local alloca whose address goes nowhere but to the smart
  // pointer's own special members and read accessors. Any other source -- a
  // reference parameter, a local whose address was passed or stored -- can
  // be reassigned or released by any call between the copy and its
  // destructor, the very thing the copy kept the object alive across.
  bool srcPrivate =
      srcRoot.getDefiningOp<cir::AllocaOp>() && isPrivateSlot(srcAliases);

  // If copy and dtor are not in the same block, conservatively check all
  // uses of the source for any writes anywhere. This is sound because if
  // control flow can diverge between copy and dtor, we cannot easily
  // reason about ordering.
  // Under -cir-object-ops the copy or the destructor can sit in the body of
  // a cir.obj.init or cir.obj.destroy; the operation is where it happens.
  mlir::Operation *copyAt = cir::objectSite(copyCall);
  mlir::Operation *dtorAt = cir::objectSite(dtorCall);
  bool sameBlock = copyAt->getBlock() == dtorAt->getBlock();

  // NOTE: The previous version of this code had an isInCleanupRegion helper
  // that skipped operations in exception cleanup regions, under the incorrect
  // assumption that "cleanup regions only execute during exception unwinding."
  // This was WRONG — cleanup regions execute for BOTH uncaught exceptions
  // (unwinding) AND caught exceptions (before entering the catch handler).
  // Skipping cleanup-region destructors caused refcount corruption when
  // exceptions were caught and handled. The helper has been removed.

  // Orders a constructor on the source against the copy; see below.
  mlir::DominanceInfo funcDom(copyCall->getParentOfType<cir::FuncOp>());

  // Helper: returns true if `op` is a write to the source.
  auto isWriteToSource = [&](mlir::Operation *op) -> bool {
    // DO NOT skip operations in cleanup regions! Cleanup regions run for
    // BOTH uncaught exceptions (unwinding) AND caught exceptions (before
    // entering the catch handler). In the caught case, the cleanup affects
    // object state that's visible in the catch block and later code.
    //
    // Example:
    //   auto ptr1 = make_shared<Foo>();
    //   try {
    //     auto ptr2 = ptr1;  // copy, refcount 1 → 2
    //     throw;
    //     // cleanup region: ptr2 dtor runs, refcount 2 → 1
    //   } catch (...) {
    //     ptr1->use();  // ptr1 still valid, refcount = 1 (affected by cleanup)
    //   }
    //
    // The original code skipped cleanup-region destructors, causing
    // refcount-opt to incorrectly think the source wasn't modified, leading to
    // elimination of necessary refcount operations and subsequent corruption.
    //
    // (NOTE: Removed isInCleanupRegion check here — cleanup ops MUST be
    // analyzed)

    // Direct store to source alloca.
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (srcAliases.contains(store.getAddr()))
        return true;
    }
    // Non-const method call with source as 'this' (operand 0).
    // This catches reset(), operator=, move assignment, etc.
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (call == copyCall || call == dtorCall)
        return false;
      if (call.getNumOperands() > 0 &&
          srcAliases.contains(call.getOperand(0))) {
        // If it's a const read accessor, it's not a write.
        if (isSmartPtrReadAccessor(call))
          return false;
        // The source's own destructor is not a "modification" — it cleans
        // up the source object at scope exit but doesn't change the value
        // the source wraps (the pointer/refcount it holds). Whether the
        // source is still there when the copy's dtor runs is checked
        // separately, by the live-out test in isSafeToEliminate() and, when
        // that says no, by sourceOutlivesDtor() — which is also what sees an
        // EARLY destructor on the source, the case this exemption lets past.
        if (isRefcountedDtor(call))
          return false;
        // A constructor on the source that runs before the copy is the
        // source's initial construction, not a write in the window. Any
        // other construction, such as a placement new on the source between
        // the copy and its destructor, replaces what the source holds.
        auto calleeFunc = call.getDirectCallee(*symTable);
        if (calleeFunc) {
          auto specialMember = calleeFunc.getCxxSpecialMemberAttr();
          if (specialMember && mlir::isa<cir::CXXCtorAttr>(specialMember) &&
              funcDom.properlyDominates(cir::objectSite(call), copyAt))
            return false;
        }
        // Any other call with source as this-pointer is a potential write.
        return true;
      }
      // Source used as operand 1 (source of a copy ctor) is a read-only use.
      if (call.getNumOperands() > 1 &&
          srcAliases.contains(call.getOperand(1)) && isRefcountedCopy(call))
        return false;
    }
    if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(op)) {
      if (tryCall.getNumOperands() > 0 &&
          srcAliases.contains(tryCall.getOperand(0))) {
        if (isSmartPtrReadAccessor(tryCall))
          return false;
        return true;
      }
    }
    return false;
  };

  // A write to the source in the window between the copy and its destructor.
  // Beyond isWriteToSource: an operation nested in a region of `op` (a write
  // under a cir.if or a loop), the source passed to a call in any position
  // but the source of a copy (a reference argument, or the source of a move),
  // and, when the source is not private, any call other than a read accessor
  // or a destructor of the copy, and any store to memory that is not a local.
  // Is the object `dtor` destroys a copy constructed after `copyCall` and
  // before `dtor`, from an object that still holds its own owner there?
  auto isWindowCopyOfHeldObject = [&](mlir::Operation *dtor) -> bool {
    llvm::SmallPtrSet<mlir::Value, 8> objAliases;
    mlir::Value obj = dtor->getOperand(0);
    while (auto *def = obj.getDefiningOp()) {
      if (!isTransparentPtrCast(def))
        break;
      obj = def->getOperand(0);
    }
    collectAliases(obj, objAliases);
    for (mlir::Value alias : objAliases) {
      for (auto &use : alias.getUses()) {
        auto ctor = mlir::dyn_cast<cir::CallOp>(use.getOwner());
        if (!ctor || use.getOperandNumber() != 0 || !isRefcountedCopy(ctor))
          continue;
        if (!cir::effectivelyPrecedes(copyCall.getOperation(), ctor) ||
            !cir::effectivelyPrecedes(ctor, dtor))
          continue;
        mlir::Value from = ctor.getOperand(1);
        if (copyAliases.contains(from) || srcAliases.contains(from) ||
            sourceIsFunctionParameter(from))
          return true;
      }
    }
    return false;
  };
  // The value an address is computed from through casts, bases and members:
  // the local or parameter whose storage it lies in, if it is one.
  auto storageRoot = [](mlir::Value addr) {
    while (auto *def = addr.getDefiningOp()) {
      if (!mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp>(def))
        break;
      addr = def->getOperand(0);
    }
    return addr;
  };
  mlir::Value srcStorage = storageRoot(srcPtr);
  // A parameter, also when read back from the slot it is spilled to.
  auto isParameter = [](mlir::Value v) {
    if (mlir::isa<mlir::BlockArgument>(v))
      return true;
    auto load = v.getDefiningOp<cir::LoadOp>();
    auto slot =
        load ? load.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    if (!slot)
      return false;
    unsigned stores = 0;
    for (mlir::Operation *user : slot->getUsers()) {
      if (mlir::isa<cir::LoadOp>(user))
        continue;
      auto store = mlir::dyn_cast<cir::StoreOp>(user);
      if (!store || store.getAddr() != slot.getResult() ||
          !mlir::isa<mlir::BlockArgument>(store.getValue()))
        return false;
      ++stores;
    }
    return stores == 1;
  };
  bool srcStorageKnown =
      srcStorage.getDefiningOp<cir::AllocaOp>() || isParameter(srcStorage);
  // Whether a store to `addr`, for a source that is not private, may write
  // it. A store into the local that holds the source, such as to another
  // member of a union the source is a member of, may; so may a store into a
  // local whose address was taken, when the source's address comes from
  // memory and may point into it. A local can never hold the object a
  // parameter refers to.
  auto storeMayWriteSource = [&](mlir::Value addr) {
    mlir::Value root = storageRoot(addr);
    auto alloca = root.getDefiningOp<cir::AllocaOp>();
    if (!alloca || root == srcStorage)
      return true;
    if (srcStorageKnown)
      return false;
    llvm::SmallVector<mlir::Value, 4> worklist{alloca.getResult()};
    llvm::SmallPtrSet<mlir::Value, 8> seen{alloca.getResult()};
    while (!worklist.empty()) {
      mlir::Value v = worklist.pop_back_val();
      for (mlir::OpOperand &use : v.getUses()) {
        mlir::Operation *user = use.getOwner();
        if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp>(
                user)) {
          if (seen.insert(user->getResult(0)).second)
            worklist.push_back(user->getResult(0));
          continue;
        }
        if (mlir::isa<cir::LoadOp>(user))
          continue;
        if (auto store = mlir::dyn_cast<cir::StoreOp>(user))
          if (store.getAddr() == v)
            continue;
        return true;
      }
    }
    return false;
  };
  // Whether a call in the window can write the source or release its owner.
  auto callWritesSource = [&](mlir::Operation *op) -> bool {
    bool readAccessor = false;
    bool refcountedCopy = false;
    bool refcountedDtor = false;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      readAccessor = isSmartPtrReadAccessor(call);
      refcountedCopy = isRefcountedCopy(call);
      refcountedDtor = isRefcountedDtor(call);
    } else {
      readAccessor = isSmartPtrReadAccessor(mlir::cast<cir::TryCallOp>(op));
    }
    for (auto &operand : op->getOpOperands()) {
      if (operand.getOperandNumber() == 0 ||
          !srcAliases.contains(operand.get()))
        continue;
      if (operand.getOperandNumber() == 1 && refcountedCopy)
        continue;
      return true;
    }
    if (srcPrivate || readAccessor)
      return false;
    if (refcountedDtor && op->getNumOperands() > 0 &&
        copyAliases.contains(op->getOperand(0)))
      return false;
    // Another copy only adds an owner; it cannot release one.
    if (refcountedCopy)
      return false;
    // The destructor of a copy made in the window from the copy, from the
    // source, or from a reference parameter only drops the owner that copy
    // added: its source still holds one, since nothing else in the window
    // writes memory, so no object is destroyed.
    if (refcountedDtor && op->getNumOperands() > 0 &&
        isWindowCopyOfHeldObject(op))
      return false;
    return calleeMayWriteMemory(cir::getCalleeFunc(op, *symTable));
  };
  auto isWindowWrite = [&](mlir::Operation *op) -> bool {
    if (windowExempt.contains(op))
      return false;
    if (isWriteToSource(op))
      return true;
    // Code in the window that addresses a count field, such as a direct read
    // of the count, sees one owner fewer.
    if (readsCountField(op)) {
      windowMayObserveOwners = true;
      return true;
    }
    if (!mlir::isa<cir::CallOp, cir::TryCallOp>(op)) {
      // An ordered, atomic or volatile access lets another thread synchronize
      // with the window. That thread can then read the count, which is one
      // lower without the copy, or release the source's owner. Even a
      // private source keeps its copy.
      if (synchronizesWithOtherThreads(op)) {
        windowMayObserveOwners = true;
        return true;
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
        return !srcPrivate && storeMayWriteSource(store.getAddr());
      // Other writes (memset, memcpy, ...), through the effects the op
      // declares.
      auto effects = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op);
      if (!effects) {
        // The effects of a structured op are those of its nested ops, which
        // the walk visits one by one; a terminator and a lifetime marker
        // write nothing. Any other op that declares no effects, such as
        // inline assembly, may write anything.
        if (op->getNumRegions() > 0 ||
            op->hasTrait<mlir::OpTrait::HasRecursiveMemoryEffects>() ||
            op->hasTrait<mlir::OpTrait::IsTerminator>() ||
            mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
          return false;
        return !srcPrivate;
      }
      llvm::SmallVector<mlir::MemoryEffects::EffectInstance, 2> instances;
      effects.getEffects(instances);
      for (auto &e : instances) {
        if (!mlir::isa<mlir::MemoryEffects::Write, mlir::MemoryEffects::Free>(
                e.getEffect()))
          continue;
        mlir::Value v = e.getValue();
        if (v && srcAliases.contains(v))
          return true;
        if (!srcPrivate && (!v || storeMayWriteSource(v)))
          return true;
      }
      return false;
    }
    if (op == copyCall.getOperation() || op == dtorCall.getOperation())
      return false;
    if (callWritesSource(op))
      return true;
    // Without the copy, the window runs with one owner fewer. A call that
    // can reach an owner observer, or code the pass cannot see, could tell,
    // even when nothing can write the source.
    if (callMayObserveOwners(op)) {
      windowMayObserveOwners = true;
      return true;
    }
    return false;
  };
  auto windowWrite = [&](mlir::Operation *op) -> bool {
    return op
        ->walk([&](mlir::Operation *nested) {
          return isWindowWrite(nested) ? mlir::WalkResult::interrupt()
                                       : mlir::WalkResult::advance();
        })
        .wasInterrupted();
  };

  // Soundness gate for the narrowed-scan paths below (sameBlock + dominator):
  //
  // The narrow scans correctly answer "is the source modified between copy
  // and dtor?", but they DO NOT answer the related and equally-load-bearing
  // question "is the source's refcount accounting still consistent with
  // pre-elimination if we eliminate the copy/dtor pair?". The boundary copy
  // contributes a `+1` to the source's control block that is paired with
  // the temp's dtor (`-1`), so eliminating the pair is net-zero on refcount
  // — UNLESS some other code, AFTER the dtor, transfers the source's
  // ownership elsewhere (move-from / copy-from-to-escape). In that case the
  // pre-elimination caller-temp `+1` was actually the funded ownership for
  // the heap holder created inside the sink callee (e.g. `Set(name,
  // shared_ptr<T> value)` doing `new shared_ptr<T>(value)`), and removing
  // it leaves the heap holder sharing the source's only `+1` — when the
  // source is later moved-from, both the sink-side heap holder and the
  // move-destination compete for the same single refcount, leading to a
  // double-release / use-after-free.
  //
  // The pre-d9e44 conservative "scan all uses everywhere" path
  // incidentally caught this by counting any write-to-source as
  // disqualifying, even writes BEFORE the copy. Once the dominator-based
  // paths correctly excluded pre-copy writes, the sink-after-dtor pattern
  // lost its safety net. Restore the safety net by explicitly checking
  // for the source-modified-AFTER-dtor case.
  //
  // What we look for: any use of any source alias that occurs AFTER
  // `dtorCall` in execution order and is a "refcount-affecting" operation
  // — concretely, any use that `isWriteToSource` would flag. Stores into
  // the source alloca, non-const this-pointer method calls (operator=,
  // reset, swap, ...), and use as operand 1 of a refcounted move ctor or
  // move-assign all qualify.
  //
  // Rationale for piggybacking on `isWriteToSource`: the helper already
  // captures every flavor of "this op redirects the source's
  // ownership/refcount". The pre-patch conservative path used it for the
  // same purpose; we just gate it on after-dtor ordering instead of
  // "anywhere in the function".
  auto sourceModifiedAfterDtor = [&]() -> bool {
    for (mlir::Value alias : srcAliases) {
      for (auto &use : alias.getUses()) {
        auto *user = use.getOwner();
        if (user == copyCall.getOperation() ||
            user == dtorCall.getOperation() || cir::isObjectOpOperand(use))
          continue;
        // Walk `user` and `dtorCall` up to find a shared block, then
        // compare ordering. This mirrors `isSourceDeadAfter::compareToOp`.
        auto compareToDtor = [&]() -> int {
          llvm::SmallPtrSet<mlir::Operation *, 8> dtorAncestors;
          for (mlir::Operation *o = dtorCall; o; o = o->getParentOp())
            dtorAncestors.insert(o);
          for (mlir::Operation *u = user; u; u = u->getParentOp()) {
            if (dtorAncestors.contains(u))
              return 0; // user is dtor or descendant inside dtor's regions
            for (mlir::Operation *o = dtorCall; o; o = o->getParentOp()) {
              if (o->getBlock() == u->getBlock()) {
                if (u == o)
                  return 0;
                return u->isBeforeInBlock(o) ? -1 : +1;
              }
            }
          }
          return +1; // conservative
        };
        int rel = compareToDtor();
        if (rel <= 0)
          continue; // before-or-at-dtor uses are handled by the narrow scan
        if (isWriteToSource(user))
          return true;
        // Additionally: a use of the source as operand 1 of a refcounted
        // MOVE ctor or MOVE assign is destructive (the move steals the
        // pointer/refcount), so post-dtor it represents an ownership
        // transfer that the eliminated copy/dtor pair was implicitly
        // funding. Treat those as "modified" too. `isWriteToSource`
        // intentionally skips operand-1 of refcounted *copy* ctor (read-
        // only), and falls through for move ctor/move-assign at operand
        // 1 because no rule matches; we add the missing rule here, scoped
        // to the after-dtor window so non-EH eliminations are unaffected.
        if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
          if (use.getOperandNumber() == 1 &&
              srcAliases.contains(call.getOperand(1))) {
            auto callee = call.getDirectCallee(*symTable);
            if (callee) {
              if (auto cxxSpecial = callee.getCxxSpecialMemberAttr()) {
                if (auto ctorAttr =
                        mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial)) {
                  if (ctorAttr.getCtorKind() == cir::CtorKind::Move)
                    return true;
                }
                if (auto assignAttr =
                        mlir::dyn_cast<cir::CXXAssignAttr>(cxxSpecial)) {
                  if (assignAttr.getAssignKind() == cir::AssignKind::Move)
                    return true;
                }
              }
            }
          }
        }
      }
    }
    return false;
  };

  if (sameBlock) {
    // Walk operations strictly between copyCall and dtorCall.
    // The same-block path predates d9e44; behavior here is unchanged.
    for (auto it = std::next(copyAt->getIterator()),
              end = dtorAt->getIterator();
         it != end; ++it) {
      if (windowWrite(&*it))
        return true;
    }
    return false;
  }

  // Tier-2 conservativeness patch 3 (dominator-based extension, part 1):
  //
  // Handle the structured-CIR pattern where the copy and the dtor live
  // in different MLIR blocks because at least one of them is nested
  // inside a structured op (cir.if / cir.scope / cir.try). Pre-patch,
  // this failed the same-block check and fell into the worst-case
  // "scan ALL uses anywhere" path, which is almost always too
  // pessimistic.
  //
  // Soundness: the walk is a conservative over-approximation of "ops on
  // a copy→dtor execution path" — including extra ops can only cause a
  // false-positive bail (safe), never a false-negative miss. Sibling
  // regions of any traversed structured op are NOT scanned: those
  // execute on different dynamic paths than the one passing through
  // both copy and dtor, so writes there cannot affect the value the
  // dtor sees.

  // Hoist both copy and dtor up through their parent ops to find a
  // common block where their ancestor representatives can be ordered.
  // When found, walk:
  //   * inside copy's enclosing block, ops strictly after copy;
  //   * in the shared block, ops strictly between the two ancestors;
  //   * inside dtor's enclosing block, ops strictly before dtor.
  //
  // This subsumes both directions:
  //   (a) copy nested inside structured op, dtor at outer block;
  //   (b) copy at outer block, dtor nested inside structured op (e.g.
  //       cleanup-path dtor inside `cir.try synthetic cleanup`);
  //   (c) both nested at different depths but sharing a common ancestor
  //       block higher up.
  // The other regions of every traversed structured op are scanned too,
  // except the branches of `cir.if` and `cir.ternary`, which exclude each
  // other (see `otherRegionsWrite`).
  mlir::Operation *copyAncestor = nullptr;
  mlir::Operation *dtorAncestor = nullptr;
  for (mlir::Operation *cp = copyCall; cp; cp = cp->getParentOp()) {
    for (mlir::Operation *dp = dtorCall; dp; dp = dp->getParentOp()) {
      if (cp->getBlock() == dp->getBlock()) {
        copyAncestor = cp;
        dtorAncestor = dp;
        break;
      }
    }
    if (copyAncestor)
      break;
  }
  // The window inside the structured ops that hold the copy and the dtor:
  // at every level from the copy up to (not including) its ancestor in the
  // shared block, the ops after it in its block; at every level from the
  // dtor up to its ancestor, the ops before it. Ops before the copy or after
  // the dtor in the shared block are outside the window.
  //
  // A structured op on either path can also run its other regions in the
  // window: a `cir.try` runs its body before its cleanup and handlers, a
  // call runs before its cleanup region, a loop repeats all of its regions
  // and a `cir.switch` case can fall through into the next. So at every
  // level the op that holds the path and its other regions are scanned as
  // well. Only the branches of `cir.if` and `cir.ternary` exclude each
  // other.
  auto otherRegionsWrite = [&](mlir::Operation *parent, mlir::Region *onPath,
                               mlir::Region *otherPath) {
    if (mlir::isa<cir::IfOp, cir::TernaryOp>(parent))
      return false;
    if (isWindowWrite(parent))
      return true;
    for (mlir::Region &region : parent->getRegions()) {
      if (&region == onPath || &region == otherPath)
        continue;
      for (mlir::Block &block : region)
        for (mlir::Operation &op : block)
          if (windowWrite(&op))
            return true;
    }
    return false;
  };
  // The region of `ancestor` that holds `op`.
  auto regionUnder = [](mlir::Operation *op,
                        mlir::Operation *ancestor) -> mlir::Region * {
    while (op && op->getParentOp() != ancestor)
      op = op->getParentOp();
    return op ? op->getParentRegion() : nullptr;
  };
  // `otherPath` is the region of `stop` that holds the other end of the
  // window when both ends are inside `stop`.
  auto afterUpTo = [&](mlir::Operation *from, mlir::Operation *stop,
                       mlir::Region *otherPath = nullptr) {
    for (mlir::Operation *op = from; op && op != stop; op = op->getParentOp()) {
      for (auto it = std::next(op->getIterator()), e = op->getBlock()->end();
           it != e; ++it)
        if (windowWrite(&*it))
          return true;
      mlir::Operation *parent = op->getParentOp();
      if (parent && otherRegionsWrite(parent, op->getParentRegion(),
                                      parent == stop ? otherPath : nullptr))
        return true;
    }
    return false;
  };
  auto beforeUpTo = [&](mlir::Operation *to, mlir::Operation *stop,
                        mlir::Region *otherPath = nullptr) {
    for (mlir::Operation *op = to; op && op != stop; op = op->getParentOp()) {
      for (auto it = op->getBlock()->begin(), e = op->getIterator(); it != e;
           ++it)
        if (windowWrite(&*it))
          return true;
      mlir::Operation *parent = op->getParentOp();
      if (parent && otherRegionsWrite(parent, op->getParentRegion(),
                                      parent == stop ? otherPath : nullptr))
        return true;
    }
    return false;
  };
  if (copyAncestor && dtorAncestor) {
    if (copyAncestor != dtorAncestor &&
        copyAncestor->isBeforeInBlock(dtorAncestor)) {
      // Distinct ancestors: strictly ordered in the shared block.
      if (afterUpTo(copyCall, copyAncestor))
        return true;
      // Walk the shared block strictly between the two ancestors.
      for (auto it = std::next(copyAncestor->getIterator()),
                end = dtorAncestor->getIterator();
           it != end; ++it) {
        if (windowWrite(&*it))
          return true;
      }
      if (beforeUpTo(dtorCall, dtorAncestor))
        return true;
      // Soundness gate (see `sourceModifiedAfterDtor` doc above).
      if (sourceModifiedAfterDtor())
        return true;
      return false;
    }
    if (copyAncestor == dtorAncestor) {
      // Both copy and dtor live inside the SAME structured op (e.g. the
      // copy is in the body region and the dtor is in the cleanup region
      // of the same `cir.try synthetic`). Scan the ops AFTER the copy and
      // the ops BEFORE the dtor, level by level up to that op, and the
      // regions of that op that hold neither end.
      mlir::Region *copyRegion = regionUnder(copyCall, copyAncestor);
      mlir::Region *dtorRegion = regionUnder(dtorCall, dtorAncestor);
      if (afterUpTo(copyCall, copyAncestor, dtorRegion) ||
          beforeUpTo(dtorCall, dtorAncestor, copyRegion))
        return true;
      // Soundness gate (see `sourceModifiedAfterDtor` doc above).
      if (sourceModifiedAfterDtor())
        return true;
      return false;
    }
  }

  // Tier-2 conservativeness patch 3 (dominator-based extension, part 2):
  // CFG-block dominator path. When copy and dtor are in different blocks
  // but the copy block properly dominates the dtor block (and both live
  // in the same parent region — i.e. the same enclosing function or
  // scope op), we can safely narrow the "any write anywhere" scan to the
  // CFG region between copy and dtor:
  //
  //   * Walk the rest of copy's block (after copyCall) — those ops happen
  //     after copy.
  //   * Then walk every block forward-reachable from copy's block within
  //     the same region, stopping at dtor's block (we still scan the
  //     prefix of dtor's block up to dtorCall). Blocks beyond dtor's
  //     block aren't on a copy→dtor path.
  //
  // Soundness: a write to the source affects the dtor's value only if
  // there is a CFG path from copy to dtor that passes through the write.
  // Restricting the scan to the forward-reachable set of copy bounded by
  // dtor's block is a conservative over-approximation of that set: it
  // includes every op that could execute between copy and dtor, plus
  // some that won't (e.g. ops in branches that don't reach dtor) — but
  // including extra ops only causes the analysis to bail out (false
  // positive on safety, never false negative). When copy does NOT
  // properly dominate dtor (e.g. dtor in a sibling branch that's not
  // necessarily reached after copy), we still need the strict "scan
  // everywhere" path because we can't characterize a single copy→dtor
  // chain.
  auto *parentRegion = copyAt->getBlock()->getParent();
  bool sameParentRegion = parentRegion == dtorAt->getBlock()->getParent();
  if (sameParentRegion) {
    auto *parentOp = parentRegion->getParentOp();
    mlir::DominanceInfo dom(parentOp);
    if (dom.properlyDominates(copyAt->getBlock(), dtorAt->getBlock())) {
      // Pre-walk the suffix of copyCall's block.
      for (auto it = std::next(copyAt->getIterator()),
                end = copyAt->getBlock()->end();
           it != end; ++it) {
        if (windowWrite(&*it))
          return true;
      }

      // BFS over forward-reachable successor blocks within the same
      // region, stopping the FIRST time we reach dtor's block (where we
      // only scan the prefix up to dtorCall).
      llvm::SmallPtrSet<mlir::Block *, 8> visited;
      llvm::SmallVector<mlir::Block *, 8> worklist;
      visited.insert(copyAt->getBlock());
      for (auto *succ : copyAt->getBlock()->getSuccessors()) {
        if (visited.insert(succ).second)
          worklist.push_back(succ);
      }
      while (!worklist.empty()) {
        auto *blk = worklist.pop_back_val();
        if (blk == dtorAt->getBlock()) {
          // Scan the prefix up to dtorCall; do not enqueue successors of
          // dtor's block — they happen after the dtor and cannot affect
          // the value the dtor sees.
          for (auto it = blk->begin(), end = dtorAt->getIterator(); it != end;
               ++it) {
            if (windowWrite(&*it))
              return true;
          }
          continue;
        }
        // Any other reachable block: scan all ops.
        for (auto &op : *blk) {
          if (windowWrite(&op))
            return true;
        }
        for (auto *succ : blk->getSuccessors()) {
          if (visited.insert(succ).second)
            worklist.push_back(succ);
        }
      }
      // Soundness gate (see `sourceModifiedAfterDtor` doc above).
      if (sourceModifiedAfterDtor())
        return true;
      return false;
    }
  }

  // Fallback (copy does NOT properly dominate dtor, OR they live in
  // different parent regions — e.g. nested cir.scope ops). Stay
  // conservative: scan ALL uses of the source aliases for any write. A
  // source that is not private cannot be bounded by its uses at all.
  if (!srcPrivate)
    return true;
  for (auto srcVal : srcAliases) {
    for (auto &use : srcVal.getUses()) {
      if (!cir::isObjectOpOperand(use) && isWindowWrite(use.getOwner()))
        return true;
    }
  }

  return false;
}

bool RefcountOptPass::sourceIsFunctionParameter(mlir::Value srcPtr) {
  // Look through transparent pointer casts.
  mlir::Value val = srcPtr;
  while (val) {
    mlir::Operation *def = val.getDefiningOp();
    if (!def || !isTransparentPtrCast(def))
      break;
    val = def->getOperand(0);
  }
  if (!val)
    return false;

  // The parameter itself, unmaterialized.
  if (mlir::isa<mlir::BlockArgument>(val))
    return true;

  // The usual CIRGen shape: an alloca holding the incoming pointer, read back
  // with a load. It is a parameter slot only if a block argument is the ONLY
  // thing ever written to it -- one other store and the load could be reading
  // something whose lifetime is not the function's.
  auto load = val.getDefiningOp<cir::LoadOp>();
  if (!load)
    return false;
  auto alloca = load.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!alloca)
    return false;

  bool sawParamStore = false;
  for (auto &use : alloca.getResult().getUses()) {
    auto store = mlir::dyn_cast<cir::StoreOp>(use.getOwner());
    if (!store || store.getAddr() != alloca.getResult())
      continue;
    if (!mlir::isa<mlir::BlockArgument>(store.getValue()))
      return false;
    sawParamStore = true;
  }
  return sawParamStore;
}

// Where does `a` run relative to `b`? -1 if strictly before, +1 if strictly
// after, 0 when the two cannot be ordered (no shared block, or one contains
// the other). Callers treat 0 as "cannot prove before", which is the
// permissive answer -- so this must only report -1 when it is certain.
static int execOrderWithin(mlir::Operation *a, mlir::Operation *b) {
  for (mlir::Operation *x = a; x; x = x->getParentOp()) {
    for (mlir::Operation *y = b; y; y = y->getParentOp()) {
      // A DETACHED op has no parent block, and two detached ops therefore
      // compare EQUAL on the test below (null == null) -- which walked
      // straight into `isBeforeInBlock` and tripped its
      // "Operations without parent blocks" assertion. Ordering is undefined
      // for an op that is not in a block, so refuse before comparing.
      if (!x->getBlock() || !y->getBlock())
        continue;
      if (x->getBlock() != y->getBlock())
        continue;
      if (x == y)
        return 0;
      return x->isBeforeInBlock(y) ? -1 : +1;
    }
  }
  return 0;
}

// Whether every path from `from` leaves the function before it can reach `to`:
// some block holding `from` ends in a return (or an unreachable or trap)
// before control gets back to a block holding `to`. A guard macro's early
// exit is `if (!tmp) { ~tmp(); ~src(); return; }`, and execOrderWithin() puts
// that `~src()` before the destructors after the `if`, which it never reaches.
// A `cir.goto` after `from` can jump anywhere, and a block that branches to
// another is not followed, so both answer false.
static bool leavesFunctionBefore(mlir::Operation *from, mlir::Operation *to) {
  for (mlir::Operation *op = from; op; op = op->getParentOp()) {
    mlir::Block *block = op->getBlock();
    if (!block || block->findAncestorOpInBlock(*to))
      return false;
    for (mlir::Operation &after :
         llvm::make_range(std::next(op->getIterator()), block->end()))
      if (after.walk([](cir::GotoOp) { return mlir::WalkResult::interrupt(); })
              .wasInterrupted())
        return false;
    mlir::Operation *terminator = block->getTerminator();
    if (mlir::isa_and_nonnull<cir::ReturnOp, cir::UnreachableOp, cir::TrapOp>(
            terminator))
      return true;
    if (!terminator || terminator->getNumSuccessors() > 0)
      return false;
  }
  return false;
}

llvm::ArrayRef<cir::CallOp> RefcountOptPass::getDtorCallsIn(cir::FuncOp func) {
  auto it = dtorCallsPerFunc.find(func.getOperation());
  if (it != dtorCallsPerFunc.end())
    return it->second;
  llvm::SmallVector<cir::CallOp, 8> dtors;
  func->walk([&](cir::CallOp call) {
    if (call.getNumOperands() > 0 && isRefcountedDtor(call))
      dtors.push_back(call);
  });
  return dtorCallsPerFunc[func.getOperation()] = std::move(dtors);
}

bool RefcountOptPass::sourceDestroyedBefore(mlir::Value srcPtr,
                                            cir::CallOp copyCall,
                                            cir::CallOp dtorCall,
                                            PointsToAnalysis &pta) {
  auto srcIt = pta.valPointsTo.find(srcPtr);
  if (srcIt == pta.valPointsTo.end())
    return false;

  // Named objects only. `unknown` is handled by the provenance gate; matching
  // on it here would make every destructor in the function look like a hit.
  llvm::SmallPtrSet<mlir::Value, 4> srcObjs;
  for (mlir::Value obj : srcIt->second)
    if (obj != pta.unknown())
      srcObjs.insert(obj);
  if (srcObjs.empty())
    return false;

  auto func = copyCall->getParentOfType<cir::FuncOp>();
  if (!func)
    return false;

  for (cir::CallOp cand : getDtorCallsIn(func)) {
    if (cand == dtorCall || cand == copyCall)
      continue;

    auto candIt = pta.valPointsTo.find(cand.getOperand(0));
    if (candIt == pta.valPointsTo.end())
      continue;
    bool hitsSource = false;
    for (mlir::Value obj : candIt->second)
      if (obj != pta.unknown() && srcObjs.contains(obj)) {
        hitsSource = true;
        break;
      }
    if (!hitsSource)
      continue;

    // Only destructors that run on the SAME path as `dtorCall`. A destructor
    // in a cleanup region that does not contain `dtorCall` runs on an unwind
    // path, and on that path control reaches a handler, never `dtorCall` --
    // CIRGen puts a cleanup destructor for every live local in the cleanup of
    // each call that can throw, so without this every source in an
    // -fexceptions build looks destroyed. When `dtorCall` is itself inside
    // that cleanup, the walk stops there and the candidate is considered, as
    // it must be: the two are then ordered on one path.
    //
    // This is NOT the isInCleanupRegion() use that was removed from
    // sourceModifiedBetween() above. That one skipped cleanup-region WRITES,
    // which is wrong because a caught exception makes the write visible to
    // code after the handler. This asks a different question -- whether two
    // destructors are ordered on a shared path -- and answers it only for the
    // path `dtorCall` is on.
    //
    // Under -cir-object-ops both destructions say which path they are on:
    // `eh` marks one that runs only while unwinding. One that runs only while
    // unwinding never comes before one on the normal path, and two on the
    // normal path are ordered below. For two unwind destructions the regions
    // still say whether they are on the same path.
    cir::ObjDestroyOp candDestroy = objDestroyOf(cand);
    cir::ObjDestroyOp dtorDestroy = objDestroyOf(dtorCall);
    if (candDestroy && dtorDestroy && !dtorDestroy.getEh()) {
      if (candDestroy.getEh())
        continue;
    } else if (isInCleanupRegion(cir::objectSite(cand),
                                 cir::objectSite(dtorCall))) {
      continue;
    }

    // The window is strictly BETWEEN the copy and its destructor, and both
    // ends matter.
    //
    // Ordering rather than containment, because same-region-different-block
    // is not an ordering: under -fexceptions the copy's destructor and the
    // source's scope-exit destructor sit in sibling blocks of one cleanup
    // region.
    //
    // After the copy, because a destructor BEFORE it is not our problem -- the
    // copy read a live object, or the program was already broken without any
    // help from this pass. That end of the window is load-bearing: CIRGen
    // emits a cleanup destructor for the source inside the `cir.try synthetic`
    // of any preceding call, which hoists into the same block as the copy's
    // destructor and reads as "before" it. That destructor runs only on the
    // exception path -- the path on which the copy was never constructed.
    if (execOrderWithin(copyCall, cand) < 0 &&
        execOrderWithin(cand, dtorCall) < 0 &&
        !leavesFunctionBefore(cir::objectSite(cand), cir::objectSite(dtorCall)))
      return true;
  }
  return false;
}

bool RefcountOptPass::sourceOutlivesDtor(mlir::Value obj,
                                         cir::CallOp dtorCall) {
  // Only an alloca has a lifetime the region tree describes. A pointee that
  // came from a global, an allocation call, or anywhere else could be released
  // by code we are not looking at, so it does not get this answer.
  auto alloca = obj.getDefiningOp<cir::AllocaOp>();
  if (!alloca)
    return false;

  mlir::Region *srcRegion = alloca->getParentRegion();
  mlir::Region *dtorRegion = cir::objectSite(dtorCall)->getParentRegion();
  if (!srcRegion || !dtorRegion)
    return false;

  // The source has to be declared in a STRICTLY enclosing region. Then its
  // scope-exit destructor runs when that outer region ends, which is after the
  // inner region -- and so after `dtorCall` -- has finished. Same-region is
  // deliberately not accepted: reverse-construction order does put the source's
  // destructor last, but ordering two destructors inside one region is a
  // different argument from containment, and it is not one this function makes.
  if (srcRegion == dtorRegion || !srcRegion->isProperAncestor(dtorRegion))
    return false;

  return true;
}

bool RefcountOptPass::isSafeToEliminate(cir::CallOp copyCall,
                                        cir::CallOp dtorCall,
                                        PointsToAnalysis &pta,
                                        LiveObjectAnalysis &liveObjects) {
  auto dstPtr = copyCall.getOperand(0);
  auto srcPtr = copyCall.getOperand(1);

  // The use-walks below only see SSA uses of the copy destination (through
  // transparent casts). If the destination is a subobject -- e.g. a lambda
  // capture or member init reached via cir.get_member -- reads, writes, and
  // destruction routed through the enclosing object (parent move/copy ctor,
  // parent dtor, any call taking the parent) are invisible here, and the
  // "matching dtor" may be a merely conditional EH-cleanup dtor while the
  // real destruction runs via the parent. Eliminating the copy then leaves
  // the subobject uninitialized on the normal path: the parent move hands
  // garbage to consumers and a later inc/dec faults on it.
  if (!copyDestIsStandaloneAlloca(dstPtr)) {
    emitMissedRemark(copyCall,
                     "copy destination is a subobject whose enclosing object "
                     "has uses invisible to this analysis",
                     cir::OptRejectReason::RcCopyDestSubobject,
                     &NumRefcountOptRejectedCopyDestSubobject);
    return false;
  }

  if (functionCallsReturnsTwice(copyCall->getParentOfType<cir::FuncOp>())) {
    emitMissedRemark(copyCall,
                     "the function calls a function that can return twice, "
                     "such as setjmp",
                     cir::OptRejectReason::RcReturnsTwice,
                     &NumRefcountOptRejectedReturnsTwice);
    return false;
  }

  // Track whether ANY use along the way required the source-dead-after gate
  // (the consume-by-value sink path). If so, we count the elimination as a
  // "sink" elimination for diagnostics. The source-liveness check is the
  // ONLY thing that distinguishes the safe `Builder::add(staleField)`
  // single-use pattern from the unsafe loop-reused `staleField` pattern.
  bool usedSinkPath = false;

  // Local helper: is `op` a "consume-by-value sink" call use of `val` at
  // `operandIdx`, with the additional source-liveness gate satisfied?
  // This is the relaxation that unlocks the `Builder::add → push_back`
  // pattern that dominates pando hot files.
  auto isSafeSinkCallUse = [&](mlir::Operation *op, unsigned operandIdx,
                               mlir::Operation *liveAtOp) -> bool {
    bool sinkOk = false;
    if (auto c = mlir::dyn_cast<cir::CallOp>(op))
      sinkOk = isSinkCallUse(c, operandIdx);
    else if (auto tc = mlir::dyn_cast<cir::TryCallOp>(op))
      sinkOk = isSinkCallUse(tc, operandIdx);
    if (!sinkOk)
      return false;
    // Without the copy, the sink takes the source's own owner, and the object
    // then dies with the sink's holder: possibly before the source's
    // destructor, while a raw pointer or reference into the object, which
    // this analysis cannot see, is still used. So a sink keeps the copy.
    (void)liveAtOp;
    ++NumRefcountOptSinkSourceLive;
    return false;
  };

  // Safety check: the copy alloca must have no uses (transitively through
  // transparent pointer casts) other than:
  //   - the copy ctor call (operand 0)
  //   - the dtor call (operand 0)
  //   - transparent pointer casts (base_class_addr, bitcast) whose own
  //     uses are also safe
  //   - Phase 2: const read-only accessor calls (operator*, operator->, get)
  //     passed as operand 0 (this pointer)
  //   - Cross-function: calls to functions where the corresponding parameter
  //     is "guaranteed-safe" (only read through, never stored/escaped)
  //   - Sink: calls to "consume-by-value sink" callees (vector::push_back
  //     rvalue overload, Builder::add-style consume params), provided the
  //     source object is dead after the call.
  //   - cir.lifetime.end on the alloca
  //
  // If the alloca is only used by these operations, it cannot have escaped.
  // The read-only accessors only read the data pointer field (index 0) and
  // never touch the control block (index 1), so they don't affect refcount
  // safety. We redirect them to the original alloca when eliminating.
  llvm::SmallVector<mlir::Value, 4> worklist;
  worklist.push_back(dstPtr);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();
      if (user == copyCall.getOperation() || user == dtorCall.getOperation() ||
          cir::isObjectOpOperand(use))
        continue;
      if (isInitMemsetBeforeCopy(user, copyCall.getOperation()))
        continue;
      // Allow transparent pointer casts -- recurse into their uses.
      if (isTransparentPtrCast(user)) {
        if (auto result = user->getResult(0))
          worklist.push_back(result);
        continue;
      }
      // Phase 2: allow const read-only accessor calls through the copy.
      if (auto callUser = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(callUser))
          continue;
        // Being used as the SOURCE (operand 1) of a copy constructor is
        // a read-only use — the copy ctor only reads from the source.
        if (use.getOperandNumber() == 1 && isRefcountedCopy(callUser))
          continue;
        // Being used as the SOURCE (operand 1) of a move constructor hands
        // the copy's owner to the move's destination. Without the copy, the
        // move takes the source's owner, and the object dies with the
        // destination, which may be before the source's destructor while a
        // raw pointer or reference into it is still used. So it is a use
        // that keeps the copy.
        // Cross-function: allow calls to functions where the parameter is
        // guaranteed-safe (only reads through it, never stores/escapes).
        if (isGuaranteedCallUse(callUser, use.getOperandNumber()))
          continue;
        // Sink path: allow calls to consume-by-value sink callees PROVIDED
        // the source object is dead afterwards.
        if (isSafeSinkCallUse(callUser, use.getOperandNumber(), callUser)) {
          usedSinkPath = true;
          continue;
        }
      }
      if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(tryCallUser))
          continue;
        // Cross-function: allow try_calls to guaranteed-safe callees.
        if (isGuaranteedCallUse(tryCallUser, use.getOperandNumber()))
          continue;
        if (isSafeSinkCallUse(tryCallUser, use.getOperandNumber(),
                              tryCallUser)) {
          usedSinkPath = true;
          continue;
        }
      }
      // Allow lifetime markers.
      if (mlir::isa<cir::LifetimeEndOp>(user) ||
          mlir::isa<cir::LifetimeStartOp>(user))
        continue;
      // Allow loads from the alloca when the loaded value is only used
      // to pass to a guaranteed callee (value-based calling convention).
      if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
        auto loadResult = loadOp.getResult();
        bool loadSafe = true;
        bool loadUsedSink = false;
        bool loadHadBenign = false;
        for (auto &loadUse : loadResult.getUses()) {
          auto *loadUser = loadUse.getOwner();
          if (auto callUser = mlir::dyn_cast<cir::CallOp>(loadUser)) {
            if (isGuaranteedCallUse(callUser, loadUse.getOperandNumber()))
              continue;
            if (isSafeSinkCallUse(callUser, loadUse.getOperandNumber(),
                                  callUser)) {
              loadUsedSink = true;
              continue;
            }
          }
          if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(loadUser)) {
            if (isGuaranteedCallUse(tryCallUser, loadUse.getOperandNumber()))
              continue;
            if (isSafeSinkCallUse(tryCallUser, loadUse.getOperandNumber(),
                                  tryCallUser)) {
              loadUsedSink = true;
              continue;
            }
          }
          // Benign non-call use (compare / bool test): does not extend the
          // object's liveness and does not escape — safe to keep. This is the
          // InterveningUse BenignRead whitelist:
          // eliminatePair redirects the load to the (live, unmodified) source.
          if (isBenignLoadedValueUse(loadUse)) {
            loadHadBenign = true;
            continue;
          }
          loadSafe = false;
          break;
        }
        if (loadSafe) {
          if (loadUsedSink)
            usedSinkPath = true;
          if (loadHadBenign)
            ++NumRefcountOptBenignLoadedValueAccepted;
          continue;
        }
        emitMissedRemark(loadOp,
                         "loaded copy value passed to "
                         "non-guaranteed callee",
                         cir::OptRejectReason::RcInterveningLoadUse,
                         &NumRefcountOptRejectedInterveningLoadUse);
      }
      // Any other use is unsafe. Sub-classify it.
      InterveningUseClass ic = classifyInterveningUse(use);
      emitMissedRemark(user, "intervening use of copy alloca", ic.reason,
                       ic.counter, describeBlockingUse(use));
      return false;
    }
  }

  if (usedSinkPath)
    ++NumSinkPairsEliminated;

  return sourceOutlivesCopy(copyCall, dtorCall, pta, liveObjects);
}

bool RefcountOptPass::isSafeToEliminate(cir::CallOp copyCall,
                                        llvm::ArrayRef<cir::CallOp> dtorCalls,
                                        PointsToAnalysis &pta,
                                        LiveObjectAnalysis &liveObjects) {
  auto dstPtr = copyCall.getOperand(0);
  auto srcPtr = copyCall.getOperand(1);

  // Same subobject guard as the single-dtor overload: the use-walks cannot
  // see parent-routed uses of a member/capture destination.
  if (!copyDestIsStandaloneAlloca(dstPtr)) {
    emitMissedRemark(copyCall,
                     "copy destination is a subobject whose enclosing object "
                     "has uses invisible to this analysis",
                     cir::OptRejectReason::RcCopyDestSubobject,
                     &NumRefcountOptRejectedCopyDestSubobject);
    return false;
  }

  if (functionCallsReturnsTwice(copyCall->getParentOfType<cir::FuncOp>())) {
    emitMissedRemark(copyCall,
                     "the function calls a function that can return twice, "
                     "such as setjmp",
                     cir::OptRejectReason::RcReturnsTwice,
                     &NumRefcountOptRejectedReturnsTwice);
    return false;
  }

  // Build a set of all dtor operations for quick lookup.
  llvm::SmallPtrSet<mlir::Operation *, 4> dtorOps;
  for (auto dtor : dtorCalls)
    dtorOps.insert(dtor.getOperation());

  bool usedSinkPath = false;
  auto isSafeSinkCallUse = [&](mlir::Operation *op, unsigned operandIdx,
                               mlir::Operation *liveAtOp) -> bool {
    bool sinkOk = false;
    if (auto c = mlir::dyn_cast<cir::CallOp>(op))
      sinkOk = isSinkCallUse(c, operandIdx);
    else if (auto tc = mlir::dyn_cast<cir::TryCallOp>(op))
      sinkOk = isSinkCallUse(tc, operandIdx);
    if (!sinkOk)
      return false;
    // Without the copy, the sink takes the source's own owner, and the object
    // then dies with the sink's holder: possibly before the source's
    // destructor, while a raw pointer or reference into the object, which
    // this analysis cannot see, is still used. So a sink keeps the copy.
    (void)liveAtOp;
    ++NumRefcountOptSinkSourceLive;
    return false;
  };

  // Safety check: the copy alloca must have no unsafe uses.
  llvm::SmallVector<mlir::Value, 4> worklist;
  worklist.push_back(dstPtr);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();
      if (user == copyCall.getOperation() || dtorOps.contains(user) ||
          cir::isObjectOpOperand(use))
        continue;
      if (isInitMemsetBeforeCopy(user, copyCall.getOperation()))
        continue;
      if (isTransparentPtrCast(user)) {
        if (auto result = user->getResult(0))
          worklist.push_back(result);
        continue;
      }
      if (auto callUser = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(callUser))
          continue;
        // Source of a copy ctor is a read-only use.
        if (use.getOperandNumber() == 1 && isRefcountedCopy(callUser))
          continue;
        // Source of a move ctor: a use that keeps the copy; see the
        // single-destructor overload.
        if (isGuaranteedCallUse(callUser, use.getOperandNumber()))
          continue;
        if (isSafeSinkCallUse(callUser, use.getOperandNumber(), callUser)) {
          usedSinkPath = true;
          continue;
        }
      }
      if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(tryCallUser))
          continue;
        if (isGuaranteedCallUse(tryCallUser, use.getOperandNumber()))
          continue;
        if (isSafeSinkCallUse(tryCallUser, use.getOperandNumber(),
                              tryCallUser)) {
          usedSinkPath = true;
          continue;
        }
      }
      if (mlir::isa<cir::LifetimeEndOp>(user) ||
          mlir::isa<cir::LifetimeStartOp>(user))
        continue;
      // Allow loads from the alloca when the loaded value is only used
      // to pass to a guaranteed callee (value-based calling convention).
      if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
        auto loadResult = loadOp.getResult();
        bool loadSafe = true;
        bool loadUsedSink = false;
        bool loadHadBenign = false;
        for (auto &loadUse : loadResult.getUses()) {
          auto *loadUser = loadUse.getOwner();
          if (auto callUser = mlir::dyn_cast<cir::CallOp>(loadUser)) {
            if (isGuaranteedCallUse(callUser, loadUse.getOperandNumber()))
              continue;
            if (isSafeSinkCallUse(callUser, loadUse.getOperandNumber(),
                                  callUser)) {
              loadUsedSink = true;
              continue;
            }
          }
          if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(loadUser)) {
            if (isGuaranteedCallUse(tryCallUser, loadUse.getOperandNumber()))
              continue;
            if (isSafeSinkCallUse(tryCallUser, loadUse.getOperandNumber(),
                                  tryCallUser)) {
              loadUsedSink = true;
              continue;
            }
          }
          // Benign non-call use (compare / bool test): non-escaping,
          // non-liveness-extending — safe (InterveningUse BenignRead
          // whitelist).
          if (isBenignLoadedValueUse(loadUse)) {
            loadHadBenign = true;
            continue;
          }
          loadSafe = false;
          break;
        }
        if (loadSafe) {
          if (loadUsedSink)
            usedSinkPath = true;
          if (loadHadBenign)
            ++NumRefcountOptBenignLoadedValueAccepted;
          continue;
        }
        emitMissedRemark(loadOp,
                         "loaded copy value passed to "
                         "non-guaranteed callee",
                         cir::OptRejectReason::RcInterveningLoadUse,
                         &NumRefcountOptRejectedInterveningLoadUse);
      }
      // Sub-classify the intervening use.
      InterveningUseClass ic = classifyInterveningUse(use);
      emitMissedRemark(user, "intervening use of copy alloca", ic.reason,
                       ic.counter, describeBlockingUse(use));
      return false;
    }
  }

  if (usedSinkPath)
    ++NumSinkPairsEliminated;

  return sourceOutlivesCopy(copyCall, dtorCalls, pta, liveObjects);
}

bool RefcountOptPass::sourceOutlivesCopy(cir::CallOp copyCall,
                                         llvm::ArrayRef<cir::CallOp> dtorCalls,
                                         PointsToAnalysis &pta,
                                         LiveObjectAnalysis &liveObjects) {
  auto srcPtr = copyCall.getOperand(1);
  auto report = [&](llvm::StringRef reason, llvm::TrackingStatistic *counter,
                    cir::OptRejectReason rejectReason) {
    emitMissedRemark(copyCall, reason, rejectReason, counter);
    return false;
  };

  // If reads of the copy go to the source, the source must not be modified
  // (reset, reassigned, etc.) between the copy constructor and a destructor,
  // nor its owners observed there (sourceModifiedBetween).
  for (auto dtorCall : dtorCalls) {
    if (sourceModifiedBetween(copyCall, dtorCall, srcPtr)) {
      emitWindowRejectRemark(copyCall);
      return false;
    }
  }

  // The source must still be alive at every destructor. A function
  // parameter (`unknown` in PTA) is alive for the whole body, so the liveness
  // check below skips it. That skip rests on `unknown` meaning "a parameter".
  // A clamped set holds the same `unknown` and means the opposite -- the
  // analysis gave up naming the objects it points at -- so skipping the
  // liveness check on it would clear the gate using the names it just
  // discarded.
  if (pta.valSetClamped(srcPtr))
    return report("source points-to set exceeded the analysis "
                  "budget; liveness cannot be established",
                  &NumRefcountOptRejectedSourceNotLive,
                  cir::OptRejectReason::RcSourceNotLive);

  // Independent of liveness: if the source was destroyed before the copy is,
  // reading the source in its place reads a destroyed object.
  for (auto dtorCall : dtorCalls)
    if (sourceDestroyedBefore(srcPtr, copyCall, dtorCall, pta))
      return report("source destroyed between the copy and its dtor",
                    &NumRefcountOptRejectedSourceNotLive,
                    cir::OptRejectReason::RcSourceNotLive);

  // An absent or empty points-to set is the analysis having surrendered, not
  // the source pointing at nothing -- and the code below skips its whole check
  // in that case, which is the permissive answer.
  if (!pta.hasEvidenceFor(srcPtr))
    return report("points-to analysis produced no evidence for the source",
                  &NumRefcountOptRejectedSourceNotLive,
                  cir::OptRejectReason::RcSourceNotLive);

  auto srcIt = pta.valPointsTo.find(srcPtr);
  if (srcIt == pta.valPointsTo.end())
    return true;
  for (auto dtorCall : dtorCalls) {
    const auto &liveOut = liveObjects.getOut(dtorCall);
    for (auto obj : srcIt->second) {
      if (obj == pta.unknown()) {
        // `unknown` is only "always alive" when it is a parameter. It also
        // covers opaque call results, globals, and hand-managed storage, none
        // of which the function keeps alive on our behalf.
        if (sourceIsFunctionParameter(srcPtr))
          continue;
        return report("source has unknown provenance; liveness cannot be "
                      "established",
                      &NumRefcountOptRejectedSourceNotLive,
                      cir::OptRejectReason::RcSourceNotLive);
      }
      // Live-out answers "read again after this point", which is sufficient
      // but far from necessary -- see sourceOutlivesDtor() for the lifetime
      // question this gate is actually asking.
      if (!liveOut.contains(obj) && !sourceOutlivesDtor(obj, dtorCall))
        return report("source object not live at dtor",
                      &NumRefcountOptRejectedSourceNotLive,
                      cir::OptRejectReason::RcSourceNotLive);
    }
  }
  return true;
}

void RefcountOptPass::eliminatePair(cir::CallOp copyCall,
                                    cir::CallOp dtorCall) {
  auto dstPtr = copyCall.getOperand(0);
  auto srcPtr = copyCall.getOperand(1);

  cir::emitOptimizationRemark(
      copyCall, "cir-refcount-opt",
      "eliminated refcounted smart pointer copy/destroy pair");
  ++NumPairsEliminated;

  // Evaluate-only (-fclangir-opt-evaluate-only): the applied remark + counter
  // above already reported this eliminable pair; skip the IR mutation below so
  // the refcount inc/dec pair (copy ctor + dtor calls) is left in place.
  if (evaluateOnly)
    return;

  eraseInitMemsets(dstPtr, copyCall.getOperation());

  // Phase 2: redirect all remaining uses of the copy alloca to the
  // original. For transparent casts (base_class_addr, bitcast), we
  // redirect their source operand from the copy to the original. For
  // direct CallOp uses, we redirect the this-pointer operand.
  //
  // Walk transitively through casts to redirect all accessor calls.
  llvm::SmallVector<mlir::Value, 4> worklist;
  worklist.push_back(dstPtr);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    // Collect uses into a vector first to avoid iterator invalidation.
    llvm::SmallVector<mlir::OpOperand *, 4> uses;
    for (auto &use : val.getUses())
      uses.push_back(&use);

    for (auto *use : uses) {
      auto *user = use->getOwner();
      if (user == copyCall.getOperation() || user == dtorCall.getOperation())
        continue;
      // The cir.obj.init and cir.obj.destroy of the pair go with it; another
      // one names the source from now on, as its body's call does.
      if (cir::isObjectOpOperand(*use)) {
        if (user != cir::objectSite(copyCall) &&
            user != cir::objectSite(dtorCall))
          user->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      // Transparent casts: redirect their input operand and recurse.
      if (isTransparentPtrCast(user)) {
        user->setOperand(use->getOperandNumber(), srcPtr);
        if (auto result = user->getResult(0))
          worklist.push_back(result);
        continue;
      }
      // Load from the copy alloca: redirect to load from the original.
      // This handles the case where the smart pointer value is loaded
      // from the copy alloca and passed by value to a callee.
      if (mlir::isa<cir::LoadOp>(user)) {
        user->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      // Read accessor calls: redirect operand 0 (this pointer).
      if (auto callUser = mlir::dyn_cast<cir::CallOp>(user)) {
        callUser->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(user)) {
        tryCallUser->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      // Lifetime markers: just drop them (will be cleaned up).
      if (mlir::isa<cir::LifetimeEndOp>(user) ||
          mlir::isa<cir::LifetimeStartOp>(user)) {
        eraseOpAndInvalidate(user);
        continue;
      }
    }
  }

  // Erase the copy ctor and dtor calls, or the object operations that hold
  // them.
  eraseOpAndInvalidate(cir::objectSite(dtorCall));
  eraseOpAndInvalidate(cir::objectSite(copyCall));

  // If the alloca has no remaining uses, erase it too.
  if (auto *defOp = dstPtr.getDefiningOp()) {
    if (defOp->use_empty())
      eraseOpAndInvalidate(defOp);
  }
}

void RefcountOptPass::eliminatePair(cir::CallOp copyCall,
                                    llvm::ArrayRef<cir::CallOp> dtorCalls) {
  auto dstPtr = copyCall.getOperand(0);
  auto srcPtr = copyCall.getOperand(1);

  cir::emitOptimizationRemark(
      copyCall, "cir-refcount-opt",
      "eliminated refcounted smart pointer copy/destroy pair");
  ++NumPairsEliminated;

  // Evaluate-only (-fclangir-opt-evaluate-only): the applied remark + counter
  // above already reported this eliminable pair; skip the IR mutation below so
  // the refcount inc/dec pair (copy ctor + dtor calls) is left in place.
  if (evaluateOnly)
    return;

  eraseInitMemsets(dstPtr, copyCall.getOperation());

  // Build a set of all dtor operations for quick lookup.
  llvm::SmallPtrSet<mlir::Operation *, 4> dtorOps;
  for (auto dtor : dtorCalls)
    dtorOps.insert(dtor.getOperation());
  llvm::SmallPtrSet<mlir::Operation *, 4> dtorSites;
  for (auto dtor : dtorCalls)
    dtorSites.insert(cir::objectSite(dtor));

  // Redirect all remaining uses of the copy alloca to the original.
  llvm::SmallVector<mlir::Value, 4> worklist;
  worklist.push_back(dstPtr);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    llvm::SmallVector<mlir::OpOperand *, 4> uses;
    for (auto &use : val.getUses())
      uses.push_back(&use);

    for (auto *use : uses) {
      auto *user = use->getOwner();
      if (user == copyCall.getOperation() || dtorOps.contains(user))
        continue;
      if (cir::isObjectOpOperand(*use)) {
        if (user != cir::objectSite(copyCall) && !dtorSites.contains(user))
          user->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      if (isTransparentPtrCast(user)) {
        user->setOperand(use->getOperandNumber(), srcPtr);
        if (auto result = user->getResult(0))
          worklist.push_back(result);
        continue;
      }
      // Load from the copy alloca: redirect to load from the original.
      if (mlir::isa<cir::LoadOp>(user)) {
        user->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      if (auto callUser = mlir::dyn_cast<cir::CallOp>(user)) {
        callUser->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(user)) {
        tryCallUser->setOperand(use->getOperandNumber(), srcPtr);
        continue;
      }
      if (mlir::isa<cir::LifetimeEndOp>(user) ||
          mlir::isa<cir::LifetimeStartOp>(user)) {
        eraseOpAndInvalidate(user);
        continue;
      }
    }
  }

  // Erase all dtor calls and the copy ctor, or the object operations that hold
  // them.
  for (mlir::Operation *site : dtorSites)
    eraseOpAndInvalidate(site);
  eraseOpAndInvalidate(cir::objectSite(copyCall));

  // If the alloca has no remaining uses, erase it too.
  if (auto *defOp = dstPtr.getDefiningOp()) {
    if (defOp->use_empty())
      eraseOpAndInvalidate(defOp);
  }
}

//===----------------------------------------------------------------------===//
// Copies moved out to another handle
//===----------------------------------------------------------------------===//

// The local handle the use moves the reference into, and the operation that
// initializes it, or a null value: the destination of a move constructor whose
// source is the use, or the alloca a `move_out` member's result (on its object,
// the use) is stored to and nothing else reads.
static std::pair<mlir::Value, mlir::Operation *>
movedOutTo(RefcountOptPass &pass, mlir::OpOperand &use) {
  auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner());
  if (!call)
    return {};
  if (use.getOperandNumber() == 1 && pass.isRefcountedMove(call))
    return {call.getOperand(0), call};
  if (use.getOperandNumber() != 0 || !pass.isRefcountedMoveOut(call) ||
      call->getNumResults() != 1 || !cir::hasOneNonDebugUse(call->getResult(0)))
    return {};
  auto store = mlir::dyn_cast<cir::StoreOp>(
      *cir::nonDebugUsers(call->getResult(0)).begin());
  if (!store || store.getValue() != call->getResult(0))
    return {};
  return {store.getAddr(), store};
}

bool RefcountOptPass::borrowThroughMoves(cir::CallOp copyCall,
                                         PointsToAnalysis &pta,
                                         LiveObjectAnalysis &liveObjects) {
  mlir::Value srcPtr = copyCall.getOperand(1);

  // The handles holding the copy's reference, the copy's destination first;
  // the operations that initialize them; the destructors of all of them.
  llvm::SmallVector<mlir::Value, 4> holders = {copyCall.getOperand(0)};
  llvm::SmallPtrSet<mlir::Operation *, 4> inits = {copyCall};
  // The calls that move the reference from one holder to the next.
  llvm::SmallPtrSet<mlir::Operation *, 4> moves;
  llvm::SmallVector<cir::CallOp, 4> dtors;
  llvm::SmallPtrSet<mlir::Operation *, 8> dtorOps;

  // Every use of a holder must leave the reference where it is, or move it to
  // a new holder: a read through an accessor, a copy from it (which takes its
  // own reference), a callee that only reads its parameter, a load whose
  // value only feeds such a callee or a compare.
  auto keepsReference = [&](mlir::OpOperand &use) {
    mlir::Operation *user = use.getOwner();
    unsigned idx = use.getOperandNumber();
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
        cir::isDebugOp(user) || cir::isObjectOpOperand(use) ||
        isInitMemsetBeforeCopy(user, copyCall.getOperation()))
      return true;
    if (auto call = mlir::dyn_cast<cir::CallOp>(user))
      return (idx == 0 && isSmartPtrReadAccessor(call)) ||
             (idx == 1 && isRefcountedCopy(call)) ||
             isGuaranteedCallUse(call, idx);
    if (auto call = mlir::dyn_cast<cir::TryCallOp>(user))
      return (idx == 0 && isSmartPtrReadAccessor(call)) ||
             isGuaranteedCallUse(call, idx);
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user))
      return llvm::all_of(
          load.getResult().getUses(), // debug-uses: skipped below
          [&](auto &loadUse) {
            if (cir::isDebugOp(loadUse.getOwner()))
              return true;
            unsigned loadIdx = loadUse.getOperandNumber();
            if (auto call = mlir::dyn_cast<cir::CallOp>(loadUse.getOwner()))
              return isGuaranteedCallUse(call, loadIdx);
            if (auto call = mlir::dyn_cast<cir::TryCallOp>(loadUse.getOwner()))
              return isGuaranteedCallUse(call, loadIdx);
            return isBenignLoadedValueUse(loadUse);
          });
    return false;
  };

  for (unsigned i = 0; i < holders.size(); ++i) {
    mlir::Value holder = holders[i];
    if (!copyDestIsStandaloneAlloca(holder)) {
      emitMissedRemark(copyCall,
                       "copy destination is a subobject whose enclosing object "
                       "has uses invisible to this analysis",
                       cir::OptRejectReason::RcCopyDestSubobject,
                       &NumRefcountOptRejectedCopyDestSubobject);
      return false;
    }
    // A holder nothing destroys hands its reference on unseen (returned,
    // say), so the reference is needed.
    auto holderDtors = findAllMatchingDtors(holder);
    if (holderDtors.empty()) {
      emitMissedRemark(copyCall,
                       "the copy's reference moves to a handle no destructor "
                       "runs on",
                       cir::OptRejectReason::RcMoveOutHolderEscapes,
                       &NumRefcountOptRejectedMoveOutHolderEscapes);
      return false;
    }
    for (cir::CallOp dtor : holderDtors)
      if (dtorOps.insert(dtor).second)
        dtors.push_back(dtor);

    llvm::SmallVector<mlir::Value, 4> worklist = {holder};
    while (!worklist.empty()) {
      mlir::Value val = worklist.pop_back_val();
      for (mlir::OpOperand &use :
           val.getUses()) { // debug-uses: keepsReference skips them
        mlir::Operation *user = use.getOwner();
        if (inits.contains(user) || dtorOps.contains(user))
          continue;
        if (isTransparentPtrCast(user)) {
          worklist.push_back(user->getResult(0));
          continue;
        }
        if (keepsReference(use))
          continue;
        auto [next, init] = movedOutTo(*this, use);
        if (!next || !next.getDefiningOp<cir::AllocaOp>() ||
            llvm::is_contained(holders, next)) {
          emitMissedRemark(user,
                           "a handle the copy's reference moves to has a use "
                           "the borrow does not model",
                           cir::OptRejectReason::RcMoveOutHolderUse,
                           &NumRefcountOptRejectedMoveOutHolderUse,
                           describeBlockingUse(use));
          return false;
        }
        holders.push_back(next);
        inits.insert(init);
        moves.insert(user);
      }
    }
  }

  // The holders read the source's object through the source's own reference,
  // so the source has to keep it until the last holder is destroyed. The moves
  // between holders and the holders' destructors are not writes to it.
  windowExempt.clear();
  for (mlir::Operation *init : inits)
    if (init != copyCall.getOperation())
      windowExempt.insert(init);
  windowExempt.insert(moves.begin(), moves.end());
  windowExempt.insert(dtorOps.begin(), dtorOps.end());
  bool outlives = sourceOutlivesCopy(copyCall, dtors, pta, liveObjects);
  windowExempt.clear();
  if (!outlives)
    return false;

  cir::emitOptimizationRemark(copyCall, "cir-refcount-opt",
                              "copy moved out to another handle borrows its "
                              "source: retain and releases eliminated");
  ++NumPairsEliminated;
  ++NumMoveOutBorrows;
  if (evaluateOnly)
    return true;

  // The copy constructor becomes a bitwise copy: a handle's whole state is its
  // pointer, and a shared_ptr's is its two.
  mlir::OpBuilder builder(copyCall);
  mlir::Location loc = copyCall.getLoc();
  mlir::Type handleTy =
      mlir::cast<cir::PointerType>(srcPtr.getType()).getPointee();
  auto bits = cir::LoadOp::create(builder, loc, handleTy, srcPtr);
  cir::StoreOp::create(builder, loc, bits.getResult(), copyCall.getOperand(0),
                       /*is_volatile=*/false, /*is_nontemporal=*/false,
                       /*alignment=*/mlir::IntegerAttr{},
                       /*sync_scope=*/cir::SyncScopeKindAttr{},
                       /*mem_order=*/cir::MemOrderAttr{}, /*tbaa=*/{});
  for (cir::CallOp dtor : dtors)
    eraseOpAndInvalidate(dtor);
  eraseOpAndInvalidate(copyCall);
  return true;
}

//===----------------------------------------------------------------------===//
// Cross-function refcount elimination: parameter analysis
//===----------------------------------------------------------------------===//

bool RefcountOptPass::isGuaranteedParameter(cir::FuncOp func, unsigned paramIdx,
                                            bool sinkMode) {
  // The function must have a body (not just a declaration).
  if (func.isDeclaration())
    return false;

  auto &body = func.getBody();
  if (body.empty())
    return false;

  // Get the block argument corresponding to this parameter.
  auto &entryBlock = body.front();
  if (paramIdx >= entryBlock.getNumArguments())
    return false;

  auto paramVal = entryBlock.getArgument(paramIdx);

  // Walk all uses of the parameter (transitively through transparent casts).
  // A parameter is "guaranteed" if it is only used for read-only access:
  //
  // Allowed uses:
  //   - Const read-only accessor call (operand 0) — operator*, operator->, get
  //   - Transparent pointer casts (base_class_addr, bitcast)
  //   - Lifetime markers
  //   - Calls to other functions where the parameter is also guaranteed
  //     (transitive safety)
  //
  // Disallowed:
  //   - Destructor call (operand 0) — the callee CONSUMES a reference (see
  //     below); the caller-side copy provides it, so eliminating the copy
  //     while the callee still decrefs is a net -1 (use-after-free)
  //   - Stored to memory (cir.store with param as value)
  //   - Returned from function
  //   - Passed as operand 0 to a non-const method that is not a dtor or
  //     read accessor (e.g., reset(), operator=)
  //   - Passed to another function as a non-guaranteed argument
  //   - Any other use
  //
  // Note: a destructor use on the parameter disqualifies it in BOTH modes.
  // By-value refcounted parameters may be passed by value (the caller loads
  // the value, the callee materializes and destroys its own copy): the
  // callee-side dtor then consumes the reference the caller's copy provides.
  // eliminatePair erases the caller-side copy but never the callee-side
  // dtor (nor the source's dtor), so treating such a param as guaranteed or
  // sink removes the incref while the decref still runs -- a net -1 that
  // frees the object while owners still hold it (a SIGSEGV:
  // drain lambdas copy a locked
  // shared_ptr into onDrainLambda's by-value parameter).
  llvm::SmallVector<mlir::Value, 4> worklist;
  llvm::SmallPtrSet<mlir::Value, 8> visited;
  worklist.push_back(paramVal);
  visited.insert(paramVal);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();
      if (cir::isObjectOpOperand(use))
        continue;

      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        // Destructor on the parameter CONSUMES a reference the caller-side
        // copy provides. Eliminating the copy while this dtor still runs is
        // a net -1 (see the note above). Reject in both modes: the sink
        // path cannot establish transfer semantics either, because
        // eliminatePair never removes the source's dtor.
        if (use.getOperandNumber() == 0 && isRefcountedDtor(call)) {
          emitMissedRemark(call,
                           "param destroyed by callee (consumes the "
                           "reference the caller-side copy provides)",
                           cir::OptRejectReason::RcParamDestroyedByCallee,
                           &NumRefcountOptRejectedParamDestroyedByCallee);
          return false;
        }
        // Read-only accessor (operator*, operator->, get) with param as this.
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(call))
          continue;
        // Being used as the DESTINATION (operand 0) of a refcounted copy or
        // move constructor is safe — this is initialization of the alloca
        // we're tracking, not an escape. We've already pushed the
        // destination alloca on the worklist when we accepted the source-
        // position use of the move/copy in the OTHER branch (the one that
        // recurses); seeing the matching destination-position use is the
        // same op and must not bail.
        if (use.getOperandNumber() == 0 &&
            (isRefcountedCopy(call) || isRefcountedMove(call)))
          continue;
        // Being used as the SOURCE (operand 1) of a copy constructor is
        // a read-only use — the copy ctor only reads from the source.
        if (use.getOperandNumber() == 1 && isRefcountedCopy(call))
          continue;
        // Being used as the SOURCE (operand 1) of a refcounted move
        // constructor is the canonical "consume by value" sink pattern
        // (Builder::add(FieldPtr field), vector::push_back(T), etc.):
        // CIR materializes the by-value parameter into a local alloca and
        // then move-constructs it into the destination. The move steals the
        // source's pointer/refcount.
        //
        // SAFETY: this is ONLY safe to mark in `sinkMode` (sinkParams), NOT
        // in guaranteed mode. Reason: for the LOCAL by-value parameter
        // inside this function, the move-from leaves the param in a
        // moved-from state and the param's eventual dtor is a no-op — so
        // the function-internal refcount math is balanced. BUT if a CALLER
        // were to also eliminate its caller-side copy/dtor pair (treating
        // this param as "guaranteed"), the callee's call to this function
        // would now receive the CALLER'S source pointer directly. The
        // std::move inside this function would then move-from the CALLER'S
        // source, leaving it in a moved-from state for the rest of the
        // caller's body. That's a use-after-move bug if the caller (or its
        // callers transitively) read the source again.
        //
        // The yaml-cpp bug8 pattern is exactly this: `node::equals(rhs,
        // pMemory)` does `std::move(pMemory)` internally; without this
        // gate, equals's pMemory was classified as "guaranteed" and
        // callers (including a find_if predicate looped over a map)
        // eliminated the per-iteration copy, causing the loop's captured
        // shared_ptr to be moved-from on the first iteration and
        // dereferenced as null thereafter.
        //
        // By gating behind sinkMode, callers must clear the additional
        // source-liveness check in `isSourceDeadAfter` before eliminating,
        // which correctly REJECTS the unsafe loop / repeated-read
        // patterns.
        if (sinkMode && use.getOperandNumber() == 1 && isRefcountedMove(call)) {
          // The destination is operand 0 of the move ctor. Push it on the
          // worklist so the existing safety walk verifies its uses (dtor +
          // accessors + lifetime + further guaranteed callees).
          auto destOperand = call.getOperand(0);
          // We only "transfer" safely if the destination is a local alloca
          // (or a transparent cast of one). A non-alloca destination would
          // mean the move targets some other escaping storage.
          mlir::Value destAlloca = destOperand;
          while (destAlloca && !destAlloca.getDefiningOp<cir::AllocaOp>()) {
            auto *defOp = destAlloca.getDefiningOp();
            if (!defOp || !isTransparentPtrCast(defOp))
              break;
            destAlloca = defOp->getOperand(0);
          }
          if (destAlloca && destAlloca.getDefiningOp<cir::AllocaOp>()) {
            if (visited.insert(destAlloca).second)
              worklist.push_back(destAlloca);
            continue;
          }
          // Move into a non-alloca destination escapes.
          emitMissedRemark(call, "param moved into non-alloca destination",
                           cir::OptRejectReason::RcParamMovedNonAlloca,
                           &NumRefcountOptRejectedParamMovedNonAlloca);
          return false;
        }
        // In guaranteed mode (sinkMode=false), reject move-from-param.
        // See the long comment above for why this is unsafe.
        if (!sinkMode && use.getOperandNumber() == 1 &&
            isRefcountedMove(call)) {
          emitMissedRemark(call,
                           "param consumed via move ctor (sink-only, requires "
                           "source-liveness gate at caller)",
                           cir::OptRejectReason::RcParamMoveSinkOnly,
                           &NumRefcountOptRejectedParamMoveSinkOnly);
          return false;
        }
        // Transitive guaranteed: if the callee's parameter is also
        // guaranteed-safe, passing our parameter to it is safe.
        if (isGuaranteedCallUse(call, use.getOperandNumber()))
          continue;
        // Sink-mode relaxation: also accept transitive sink call uses
        // (including known consume-by-value sink declarations such as
        // `vector::push_back(T&&)`). Caller of the chain MUST gate
        // elimination by source-liveness.
        if (sinkMode && isSinkCallUse(call, use.getOperandNumber()))
          continue;
        // Any other call use — the parameter escapes.
        emitMissedRemark(call, "param has unrecognized call use (escaped)",
                         cir::OptRejectReason::RcParamUnrecognizedCallUse,
                         &NumRefcountOptRejectedParamUnrecognizedCallUse);
        return false;
      }

      if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
        if (use.getOperandNumber() == 0 && isSmartPtrReadAccessor(tryCall))
          continue;
        // Transitive guaranteed for try_call.
        if (isGuaranteedCallUse(tryCall, use.getOperandNumber()))
          continue;
        if (sinkMode && isSinkCallUse(tryCall, use.getOperandNumber()))
          continue;
        emitMissedRemark(tryCall,
                         "param has unrecognized try-call use (escaped)",
                         cir::OptRejectReason::RcParamUnrecognizedTryCallUse,
                         &NumRefcountOptRejectedParamUnrecognizedTryCallUse);
        return false;
      }

      // Transparent pointer casts — recurse into their uses.
      if (isTransparentPtrCast(user)) {
        if (auto result = user->getResult(0))
          if (visited.insert(result).second)
            worklist.push_back(result);
        continue;
      }

      // Lifetime markers are fine.
      if (mlir::isa<cir::LifetimeEndOp>(user) ||
          mlir::isa<cir::LifetimeStartOp>(user))
        continue;

      // Load from the parameter alloca: check if the loaded value is only
      // used by guaranteed callees (value-based calling convention).
      if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
        auto loadResult = loadOp.getResult();
        bool loadSafe = true;
        bool loadHadBenign = false;
        // Decl-vs-visible ceiling split: classify
        // the blocking use so the sub-histogram separates genuine cross-TU
        // escapes (declaration-only callee — addressable only under LTO/IPA)
        // from visible-body callees a smarter per-TU analysis could
        // recover.
        // The loop below breaks at the FIRST blocking use, so exactly one kind
        // is ever recorded. Four kinds, not two: `blockerVisibleOrLocal` used
        // to fold together a visible-body callee (a per-TU analysis limitation,
        // genuinely addressable), a call whose callee did not resolve at all,
        // and a non-call use such as a store or return. Only the first is
        // liftable per TU, so counting all three as VisibleCallee overstated
        // the ceiling -- and VisibleCallee is the number anyone sizing an
        // improvement would reach for.
        enum class BlockerKind {
          None,
          DeclCallee,     // callee is a declaration: cross-TU, needs LTO/IPA
          IndirectCallee, // no resolvable direct callee: needs devirt
          VisibleCallee,  // callee has a body: addressable per TU
          NonCallUse,     // store / return / unmodeled: a genuine escape
        };
        BlockerKind blocker = BlockerKind::None;
        auto noteCallBlocker = [&](mlir::Operation *callOp) {
          cir::FuncOp callee;
          if (auto c = mlir::dyn_cast<cir::CallOp>(callOp))
            callee = c.getDirectCallee(*symTable);
          else if (auto tc = mlir::dyn_cast<cir::TryCallOp>(callOp))
            callee = tc.getDirectCallee(*symTable);
          if (!callee)
            blocker = BlockerKind::IndirectCallee;
          else if (callee.isDeclaration())
            blocker = BlockerKind::DeclCallee;
          else
            blocker = BlockerKind::VisibleCallee;
        };
        for (auto &loadUse : loadResult.getUses()) {
          auto *loadUser = loadUse.getOwner();
          if (auto callUser = mlir::dyn_cast<cir::CallOp>(loadUser)) {
            if (isGuaranteedCallUse(callUser, loadUse.getOperandNumber()))
              continue;
            if (sinkMode && isSinkCallUse(callUser, loadUse.getOperandNumber()))
              continue;
          }
          if (auto tryCallUser = mlir::dyn_cast<cir::TryCallOp>(loadUser)) {
            if (isGuaranteedCallUse(tryCallUser, loadUse.getOperandNumber()))
              continue;
            if (sinkMode &&
                isSinkCallUse(tryCallUser, loadUse.getOperandNumber()))
              continue;
          }
          // Benign non-call use (compare / bool test): the loaded param value
          // is only observed, never handed to a callee that could retain it and
          // never stored/returned — so the param does not escape through this
          // use.
          if (isBenignLoadedValueUse(loadUse)) {
            loadHadBenign = true;
            continue;
          }
          // This use blocks. Record why for the ceiling split.
          if (mlir::isa<cir::CallOp, cir::TryCallOp>(loadUser))
            noteCallBlocker(loadUser);
          else
            blocker = BlockerKind::NonCallUse; // store / return / unmodeled
          loadSafe = false;
          break;
        }
        if (loadSafe) {
          if (loadHadBenign)
            ++NumRefcountOptBenignLoadedValueAccepted;
          continue;
        }
        emitMissedRemark(loadOp, "loaded value passed to non-guaranteed callee",
                         cir::OptRejectReason::RcParamLoadedEscapes,
                         &NumRefcountOptRejectedParamLoadedEscapes);
        // Counter-only partition (no second per-site remark): Σ of the four
        // sub-counters == NumRefcountOptRejectedParamLoadedEscapes. `None`
        // cannot happen -- we only get here after a blocker set it -- but it
        // is folded into VisibleCallee rather than dropped so the Σ invariant
        // holds unconditionally, which is what the lit gate asserts.
        switch (blocker) {
        case BlockerKind::DeclCallee:
          ++NumRefcountOptRejectedParamLoadedEscapesDeclCallee;
          break;
        case BlockerKind::IndirectCallee:
          ++NumRefcountOptRejectedParamLoadedEscapesIndirectCallee;
          break;
        case BlockerKind::NonCallUse:
          ++NumRefcountOptRejectedParamLoadedEscapesNonCallUse;
          break;
        case BlockerKind::VisibleCallee:
        case BlockerKind::None:
          ++NumRefcountOptRejectedParamLoadedEscapesVisibleCallee;
          break;
        }
        return false;
      }

      // Store: check which operand our value is.
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == val) {
          // Our tracked value is the ADDRESS — something is being stored
          // into it. This is the materialization of a by-value parameter
          // into a local alloca. This write is safe; continue checking
          // other uses of this alloca.
          continue;
        }
        if (store.getValue() == val) {
          // Our tracked value is the VALUE being stored. Check if the
          // target is a local alloca — if so, follow through to check
          // the alloca's uses (the parameter is being materialized).
          auto addr = store.getAddr();
          if (addr.getDefiningOp<cir::AllocaOp>()) {
            if (visited.insert(addr).second)
              worklist.push_back(addr);
            continue;
          }
          // Store to non-alloca (global, member, etc.) — escapes.
          emitMissedRemark(store, "param value stored to non-alloca address",
                           cir::OptRejectReason::RcParamStoredNonAlloca,
                           &NumRefcountOptRejectedParamStoredNonAlloca);
          return false;
        }
        emitMissedRemark(store, "param used in unrecognized store position",
                         cir::OptRejectReason::RcParamUnrecognizedStore,
                         &NumRefcountOptRejectedParamUnrecognizedStore);
        return false;
      }

      // Return: parameter escapes.
      if (mlir::isa<cir::ReturnOp>(user)) {
        emitMissedRemark(user, "param returned from function",
                         cir::OptRejectReason::RcParamReturned,
                         &NumRefcountOptRejectedParamReturned);
        return false;
      }

      // Any other use is unsafe.
      emitMissedRemark(user, "param has unrecognized use",
                       cir::OptRejectReason::RcParamUnrecognizedUse,
                       &NumRefcountOptRejectedParamUnrecognizedUse);
      return false;
    }
  }

  return true;
}

const RefcountOptPass::FunctionSummary &
RefcountOptPass::getOrComputeSummary(cir::FuncOp func) {
  auto it = summaryCache.find(func);
  if (it != summaryCache.end() && it->second.analyzed)
    return it->second;

  // Detect recursion: if we're currently analyzing this function,
  // return a conservative summary (no guaranteed params). This breaks
  // cycles like A->B->A or A->B->C->A where mutual recursion would
  // otherwise cause infinite recursion (and stack overflow).
  if (analyzingFuncs.contains(func)) {
    auto &summary = summaryCache[func];
    summary.analyzed = true;
    return summary;
  }

  // Mark as currently analyzing BEFORE any recursive calls. This must
  // happen before we call isGuaranteedParameter (which may recurse back
  // into getOrComputeSummary for callees).
  analyzingFuncs.insert(func);

  if (func.isDeclaration() || func.getBody().empty()) {
    // No body — no guaranteed parameters (conservative).
    auto &summary = summaryCache[func];
    summary.analyzed = true;
    analyzingFuncs.erase(func);
    return summary;
  }

  unsigned numParams = func.getBody().front().getNumArguments();

  // Compute guaranteed-ness into a local vector to avoid holding a
  // dangling reference into summaryCache. The recursive calls through
  // isGuaranteedParameter -> isGuaranteedCallUse -> getOrComputeSummary
  // can insert new entries into the DenseMap, which may trigger a rehash
  // and invalidate any references/iterators we hold.
  llvm::SmallVector<bool> localGuaranteed(numParams, false);
  llvm::SmallVector<bool> localSink(numParams, false);
  for (unsigned i = 0; i < numParams; ++i) {
    localGuaranteed[i] = isGuaranteedParameter(func, i, /*sinkMode=*/false);
    if (localGuaranteed[i]) {
      // Every guaranteed param is trivially also a sink param.
      localSink[i] = true;
    } else {
      localSink[i] = isGuaranteedParameter(func, i, /*sinkMode=*/true);
    }
  }

  analyzingFuncs.erase(func);

  // A parameter whose copy the caller drops is still the caller's object: if
  // anything the callee runs can observe the owners of what it points to,
  // the callee would see one owner fewer. The whole callee runs while the
  // copy would have been alive, so code the pass cannot see counts too.
  if (mayObserveOwners(func, /*unseenObserves=*/true)) {
    std::fill(localGuaranteed.begin(), localGuaranteed.end(), false);
    std::fill(localSink.begin(), localSink.end(), false);
  }

  // Now write the results back to the cache. It's safe to take a
  // reference here because no more recursive calls will follow.
  auto &summary = summaryCache[func];
  summary.guaranteedParams = std::move(localGuaranteed);
  summary.sinkParams = std::move(localSink);
  summary.analyzed = true;

  return summary;
}

//===----------------------------------------------------------------------===//
// What a refcounted copy and destructor do to the object
//
// Removing a copy and its destructor drops one increment and one decrement
// of the count. That is right only if the copy's increment and the
// destructor's decrement change the count and nothing else: a count update
// that also logs, or records something in another field, loses that effect
// with the pair. countChangeOnly() proves it from the bodies: a function
// that only updates one field of an object by one (a read-modify-write or an
// atomic fetch), constructs its own fields, or calls such functions. A
// decrement may run anything under a test that holds only when the count
// reaches zero, which cannot happen while the source still holds an owner.
// The standard library's smart pointers and control blocks, and WebRTC's
// `RefCounter`, are taken by their names.
//===----------------------------------------------------------------------===//

// The standard library's own count updates: the members of the
// shared-pointer control blocks, and the constructors and destructors of the
// std smart pointers built on them.
static bool isStdCountUpdate(cir::FuncOp func) {
  llvm::StringRef name = func.getSymName();
  if (!name.starts_with("_ZNSt") && !name.starts_with("_ZNKSt"))
    return false;
  if (mlir::Attribute sm = func.getCxxSpecialMemberAttr())
    if (mlir::isa<cir::CXXCtorAttr, cir::CXXDtorAttr>(sm))
      return true;
  bool block = name.contains("__shared_count") ||
               name.contains("__shared_weak_count") ||
               name.contains("_Sp_counted_base");
  bool update = name.contains("__add_shared") ||
                name.contains("__release_shared") ||
                name.contains("_M_add_ref_copy") || name.contains("_M_release");
  return block && update;
}

// WebRTC's count, `webrtc::webrtc_impl::RefCounter`: `IncRef` adds an owner,
// and `DecRef` drops one and returns `kDroppedLastRef`, which is 0, only when
// it dropped the last.
static bool isWebrtcRefCounterIncRef(cir::FuncOp func) {
  return func.getSymName() == "_ZN6webrtc11webrtc_impl10RefCounter6IncRefEv";
}
static bool isWebrtcRefCounterDecRef(cir::FuncOp func) {
  return func.getSymName() == "_ZN6webrtc11webrtc_impl10RefCounter6DecRefEv";
}

static mlir::Value stripAddrCasts(mlir::Value v) {
  while (mlir::Operation *def = v.getDefiningOp()) {
    if (!mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(def))
      break;
    v = def->getOperand(0);
  }
  return v;
}

// The field an address names, as its record type and member index.
static std::optional<std::pair<mlir::Type, unsigned>>
countFieldOf(mlir::Value addr) {
  auto member = stripAddrCasts(addr).getDefiningOp<cir::GetMemberOp>();
  if (!member)
    return std::nullopt;
  auto ptrTy = mlir::cast<cir::PointerType>(member.getAddr().getType());
  return std::make_pair(ptrTy.getPointee(), unsigned(member.getIndex()));
}

static bool isLocalSlot(mlir::Value addr, cir::FuncOp func) {
  auto alloca = stripAddrCasts(addr).getDefiningOp<cir::AllocaOp>();
  return alloca && alloca->getParentOfType<cir::FuncOp>() == func;
}

// Whether `addr` is `arg`, or a field or base of it, also through the local
// slot CIRGen spills `this` to.
static bool derivesFromArg(mlir::Value addr, mlir::Value arg) {
  for (unsigned steps = 0; addr && steps < 32; ++steps) {
    if (addr == arg)
      return true;
    mlir::Operation *def = addr.getDefiningOp();
    if (!def)
      return false;
    if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp>(def)) {
      addr = def->getOperand(0);
      continue;
    }
    auto load = mlir::dyn_cast<cir::LoadOp>(def);
    auto slot =
        load ? load.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    if (!slot)
      return false;
    mlir::Value stored;
    for (mlir::Operation *user : slot->getUsers())
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() != slot.getResult() || stored)
          return false;
        stored = store.getValue();
      }
    addr = stored;
  }
  return false;
}

static std::optional<int64_t> intConstant(mlir::Value v) {
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  if (auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue()))
    return i.getSInt();
  return std::nullopt;
}

namespace {
// What a value read from a count update is: the count before the update,
// after it, or unknown.
enum class CountValue { Unknown, Old, New };
} // namespace

static CountValue classifyCountValue(mlir::Value v, mlir::SymbolTable &table,
                                     unsigned depth) {
  if (depth > 8)
    return CountValue::Unknown;
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return CountValue::Unknown;
  if (auto fetch = mlir::dyn_cast<cir::AtomicFetchOp>(def))
    return fetch.getFetchFirst() ? CountValue::Old : CountValue::New;
  if (auto unary = mlir::dyn_cast<cir::UnaryOp>(def))
    return unary.getKind() == cir::UnaryOpKind::Dec ? CountValue::New
                                                    : CountValue::Unknown;
  if (auto bin = mlir::dyn_cast<cir::BinOp>(def)) {
    std::optional<int64_t> rhs = intConstant(bin.getRhs());
    if (rhs && ((bin.getKind() == cir::BinOpKind::Sub && *rhs == 1) ||
                (bin.getKind() == cir::BinOpKind::Add && *rhs == -1)))
      return CountValue::New;
    return CountValue::Unknown;
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(def))
    return cast.getKind() == cir::CastKind::integral
               ? classifyCountValue(cast.getSrc(), table, depth + 1)
               : CountValue::Unknown;
  if (auto load = mlir::dyn_cast<cir::LoadOp>(def)) {
    auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot)
      return CountValue::Unknown;
    mlir::Value stored;
    for (mlir::Operation *user : slot->getUsers())
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (stored)
          return CountValue::Unknown;
        stored = store.getValue();
      }
    return stored ? classifyCountValue(stored, table, depth + 1)
                  : CountValue::Unknown;
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    cir::FuncOp callee = call.getDirectCallee(table);
    // Its status is 0 only when the count reached zero, like a new count.
    if (callee && isWebrtcRefCounterDecRef(callee))
      return CountValue::New;
    if (!callee || callee.isDeclaration() ||
        cir::isInterposableLinkage(callee.getLinkage()))
      return CountValue::Unknown;
    mlir::Value returned;
    bool single = true;
    callee.walk([&](cir::ReturnOp ret) {
      if (ret.getNumOperands() != 1 || returned)
        single = false;
      else
        returned = ret.getOperand(0);
    });
    return single && returned ? classifyCountValue(returned, table, depth + 1)
                              : CountValue::Unknown;
  }
  return CountValue::Unknown;
}

// A test that holds only when a decrement took the count to zero. While the
// source holds an owner, the count before the dropped decrement is at least
// 2 and after it at least 1; a count biased by -1, as in libc++, is one
// lower, so comparing the old value to at most 1 or the new one to at most 0
// never holds in the window.
static bool isCountReachedZeroTest(mlir::Value cond, mlir::SymbolTable &table) {
  auto cmp = cond.getDefiningOp<cir::CmpOp>();
  if (!cmp || cmp.getKind() != cir::CmpOpKind::eq)
    return false;
  mlir::Value value = cmp.getLhs();
  std::optional<int64_t> c = intConstant(cmp.getRhs());
  if (!c) {
    value = cmp.getRhs();
    c = intConstant(cmp.getLhs());
  }
  if (!c)
    return false;
  switch (classifyCountValue(value, table, 0)) {
  case CountValue::Old:
    return *c <= 1;
  case CountValue::New:
    return *c <= 0;
  case CountValue::Unknown:
    return false;
  }
  return false;
}

// A handler that only ends the program.
static bool onlyTerminates(mlir::Region &region) {
  for (mlir::Block &block : region)
    for (mlir::Operation &op : block) {
      if (mlir::isa<cir::CatchParamOp, cir::UnreachableOp, cir::YieldOp,
                    cir::ResumeOp>(op))
        continue;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      auto callee = call ? call.getCalleeAttr() : mlir::FlatSymbolRefAttr();
      if (!callee || callee.getValue() != "_ZSt9terminatev")
        return false;
    }
  return true;
}

RefcountOptPass::CountChange RefcountOptPass::countChangeOnly(cir::FuncOp func,
                                                              bool decrement,
                                                              unsigned depth) {
  CountChange result;
  if (!func)
    return result;
  if (isStdCountUpdate(func)) {
    result.proven = true;
    return result;
  }
  if (isWebrtcRefCounterIncRef(func) || isWebrtcRefCounterDecRef(func)) {
    result.proven = true;
    result.updatesSelf = true;
    return result;
  }
  if (depth > 8 || func.isDeclaration() || func.getBody().empty() ||
      cir::isInterposableLinkage(func.getLinkage()))
    return result;
  auto key = std::make_pair(func.getOperation(), unsigned(decrement));
  if (auto it = countChangeCache.find(key); it != countChangeCache.end())
    return it->second;
  // Recursion proves nothing.
  countChangeCache[key] = result;

  mlir::Value self =
      func.getNumArguments() ? func.getArgument(0) : mlir::Value();
  mlir::Attribute sm = func.getCxxSpecialMemberAttr();
  bool isCtor = sm && mlir::isa<cir::CXXCtorAttr>(sm);
  std::optional<std::pair<mlir::Type, unsigned>> updated;
  bool updatesSelf = false;
  // One field per function: a second updated field is a side effect.
  auto noteUpdate = [&](mlir::Value addr) -> bool {
    std::optional<std::pair<mlir::Type, unsigned>> field = countFieldOf(addr);
    if (!field || (updated && *updated != *field))
      return false;
    updated = field;
    countFields.insert(*field);
    if (!llvm::is_contained(result.fields, *field))
      result.fields.push_back(*field);
    if (self && derivesFromArg(addr, self))
      updatesSelf = true;
    return true;
  };

  std::function<bool(mlir::Region &)> checkRegion;
  auto checkOp = [&](mlir::Operation *op) -> bool {
    if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
      if (decrement && isCountReachedZeroTest(ifOp.getCondition(), *symTable))
        return checkRegion(ifOp.getElseRegion());
      return checkRegion(ifOp.getThenRegion()) &&
             checkRegion(ifOp.getElseRegion());
    }
    if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
      if (!checkRegion(tryOp.getTryRegion()))
        return false;
      for (mlir::Region &handler : tryOp.getHandlerRegions())
        if (!onlyTerminates(handler))
          return false;
      return true;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      mlir::Value addr = store.getAddr();
      if (isLocalSlot(addr, func))
        return true;
      // A constructor initializing the smart pointer's own fields.
      if (isCtor && self && derivesFromArg(addr, self) &&
          !store.getIsVolatile() && !store.getMemOrder())
        return true;
      // A read-modify-write by one of the count.
      mlir::Operation *def = store.getValue().getDefiningOp();
      mlir::Value read;
      if (auto unary = mlir::dyn_cast_or_null<cir::UnaryOp>(def)) {
        if (unary.getKind() == cir::UnaryOpKind::Inc ||
            unary.getKind() == cir::UnaryOpKind::Dec)
          read = unary.getInput();
      } else if (auto bin = mlir::dyn_cast_or_null<cir::BinOp>(def)) {
        std::optional<int64_t> rhs = intConstant(bin.getRhs());
        if (rhs && (*rhs == 1 || *rhs == -1) &&
            (bin.getKind() == cir::BinOpKind::Add ||
             bin.getKind() == cir::BinOpKind::Sub))
          read = bin.getLhs();
      }
      auto load = read ? read.getDefiningOp<cir::LoadOp>() : cir::LoadOp();
      return load && stripAddrCasts(load.getAddr()) == stripAddrCasts(addr) &&
             noteUpdate(addr);
    }
    if (auto fetch = mlir::dyn_cast<cir::AtomicFetchOp>(op)) {
      if (fetch.getBinop() != cir::AtomicFetchKind::Add &&
          fetch.getBinop() != cir::AtomicFetchKind::Sub)
        return false;
      return noteUpdate(fetch.getPtr());
    }
    if (mlir::isa<cir::CallOp, cir::TryCallOp>(op)) {
      CountChange callee = countChangeOnly(cir::getCalleeFunc(op, *symTable),
                                           decrement, depth + 1);
      if (!callee.proven)
        return false;
      for (const auto &field : callee.fields)
        if (!llvm::is_contained(result.fields, field))
          result.fields.push_back(field);
      // The callee updated a count in its first argument's object: a field
      // here when that argument names one, this function's own object, or
      // another object whose count the callee recorded.
      if (callee.updatesSelf && op->getNumOperands() > 0) {
        mlir::Value arg = op->getOperand(0);
        if (countFieldOf(arg))
          return noteUpdate(arg);
        if (self && derivesFromArg(arg, self))
          updatesSelf = true;
      }
      return true;
    }
    if (op->getNumRegions() > 0 &&
        mlir::isa<cir::ScopeOp, cir::TernaryOp, cir::SwitchOp, cir::CaseOp>(
            op)) {
      for (mlir::Region &region : op->getRegions())
        if (!checkRegion(region))
          return false;
      return true;
    }
    if (op->getNumRegions() > 0)
      return false;
    if (op->hasTrait<mlir::OpTrait::IsTerminator>() ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
      return true;
    auto effects = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op);
    if (!effects)
      return mlir::isPure(op);
    llvm::SmallVector<mlir::MemoryEffects::EffectInstance, 2> instances;
    effects.getEffects(instances);
    for (auto &e : instances)
      if (mlir::isa<mlir::MemoryEffects::Write, mlir::MemoryEffects::Free>(
              e.getEffect()) &&
          !(e.getValue() && isLocalSlot(e.getValue(), func)))
        return false;
    return true;
  };
  checkRegion = [&](mlir::Region &region) -> bool {
    for (mlir::Block &block : region)
      for (mlir::Operation &op : block)
        if (!checkOp(&op))
          return false;
    return true;
  };

  result.proven = checkRegion(func.getBody());
  result.updatesSelf = result.proven && updatesSelf;
  if (!result.proven)
    result.fields.clear();
  countChangeCache[key] = result;
  return result;
}

// A longjmp back to a setjmp, or a second return from vfork, runs code after
// the call again, which no ordering this pass uses accounts for.
bool RefcountOptPass::functionCallsReturnsTwice(cir::FuncOp func) {
  if (!func)
    return true;
  auto it = returnsTwiceCache.find(func.getOperation());
  if (it != returnsTwiceCache.end())
    return it->second;
  auto hasReturnsTwice = [](mlir::Operation *op) {
    auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
    return extra && extra.getElements().contains("returns_twice");
  };
  static constexpr llvm::StringLiteral kNames[] = {
      "setjmp",      "_setjmp",     "__setjmp",        "_setjmpex", "sigsetjmp",
      "__sigsetjmp", "qsetjmp",     "savectx",         "vfork",     "__vfork",
      "getcontext",  "swapcontext", "__builtin_setjmp"};
  bool found =
      func.walk([&](mlir::Operation *op) {
            // `__builtin_setjmp`.
            if (mlir::isa<cir::EhSetjmpOp>(op))
              return mlir::WalkResult::interrupt();
            if (!mlir::isa<cir::CallOp, cir::TryCallOp>(op))
              return mlir::WalkResult::advance();
            cir::FuncOp callee = cir::getCalleeFunc(op, *symTable);
            if (hasReturnsTwice(op) ||
                (callee && (hasReturnsTwice(callee) ||
                            llvm::is_contained(kNames, callee.getSymName()))))
              return mlir::WalkResult::interrupt();
            return mlir::WalkResult::advance();
          })
          .wasInterrupted();
  returnsTwiceCache[func.getOperation()] = found;
  return found;
}

bool RefcountOptPass::readsCountField(mlir::Operation *op) {
  auto member = mlir::dyn_cast<cir::GetMemberOp>(op);
  if (!member)
    return false;
  auto ptrTy = mlir::cast<cir::PointerType>(member.getAddr().getType());
  return countFields.contains(
      std::make_pair(ptrTy.getPointee(), unsigned(member.getIndex())));
}

bool RefcountOptPass::countChangesProven(
    cir::CallOp copyCall, llvm::ArrayRef<cir::CallOp> dtorCalls) {
  if (!countChangesProvenQuiet(copyCall, dtorCalls)) {
    emitMissedRemark(copyCall,
                     "the copy's increment or the destructor's decrement is "
                     "not proven to only change the count",
                     cir::OptRejectReason::RcCountChangeUnproven,
                     &NumRefcountOptRejectedCountChangeUnproven);
    return false;
  }
  // The window check sees reads of the count field in the window and in the
  // callees it reaches. A pointer to the field taken anywhere else, a
  // pointer to data member or a byte copy of the object can read it there
  // too, so a class whose count is exposed that way keeps every copy.
  auto exposed = [&](cir::FuncOp f, bool decrement) {
    auto it = countChangeCache.find(
        std::make_pair(f.getOperation(), unsigned(decrement)));
    if (it == countChangeCache.end())
      return false;
    for (const auto &field : it->second.fields)
      if (exposedCountRecords.contains(field.first))
        return true;
    return false;
  };
  bool anyExposed = false;
  if (cir::FuncOp copyFunc = copyCall.getDirectCallee(*symTable))
    anyExposed |= exposed(copyFunc, /*decrement=*/false);
  for (cir::CallOp dtor : dtorCalls)
    if (cir::FuncOp dtorFunc = dtor.getDirectCallee(*symTable))
      anyExposed |= exposed(dtorFunc, /*decrement=*/true);
  if (anyExposed) {
    emitMissedRemark(copyCall,
                     "the object's count can be read other than through its "
                     "count updates (a pointer to it, a pointer to data "
                     "member, or a copy of the object's bytes)",
                     cir::OptRejectReason::RcCountExposed,
                     &NumRefcountOptRejectedCountExposed);
    return false;
  }
  return true;
}

// Whether `outer` is `rec`, or holds it as a base or member, directly or in
// an array.
static bool recordHolds(mlir::Type outer, mlir::Type rec, unsigned depth = 0) {
  if (outer == rec)
    return true;
  if (depth > 8)
    return false;
  if (auto array = mlir::dyn_cast<cir::ArrayType>(outer))
    return recordHolds(array.getElementType(), rec, depth + 1);
  if (auto record = mlir::dyn_cast<cir::RecordType>(outer))
    for (mlir::Type member : record.getMembers())
      if (recordHolds(member, rec, depth + 1))
        return true;
  return false;
}

// The pointee of an address before casts to `void *` and other pointers.
static mlir::Type originalPointee(mlir::Value addr) {
  while (auto cast = addr.getDefiningOp<cir::CastOp>())
    addr = cast.getSrc();
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(addr.getType());
  return ptrTy ? ptrTy.getPointee() : mlir::Type();
}

void RefcountOptPass::computeCountExposure(mlir::Operation *root) {
  // The records whose counts are checked: not a library type, whose fields
  // are reached only through the field of the object that holds them.
  llvm::SmallVector<std::pair<mlir::Type, unsigned>> fields;
  for (const auto &field : countFields) {
    auto record = mlir::dyn_cast<cir::RecordType>(field.first);
    if (record && record.getName() &&
        record.getName().getValue().starts_with("std::"))
      continue;
    fields.push_back(field);
  }
  if (fields.empty())
    return;
  llvm::SmallPtrSet<mlir::Operation *, 16> countFuncs;
  for (const auto &entry : countChangeCache)
    if (entry.second.proven)
      countFuncs.insert(entry.first.first);
  auto isCountField = [&](mlir::Type rec, unsigned idx) {
    return llvm::is_contained(fields, std::make_pair(rec, idx));
  };
  auto exposeHolders = [&](mlir::Type pointee) {
    if (!pointee)
      return;
    for (const auto &field : fields)
      if (recordHolds(pointee, field.first))
        exposedCountRecords.insert(field.first);
  };
  // The type behind any number of pointer levels, so that a pointer to a
  // holder, or to such a pointer, counts as the holder.
  auto exposeBehind = [&](mlir::Type type) {
    while (auto ptr = mlir::dyn_cast_or_null<cir::PointerType>(type))
      type = ptr.getPointee();
    exposeHolders(type);
  };
  // A pointer to a holder cast to an integer or to another pointer type can
  // read the count's bytes with any type (`reinterpret_cast`, `offsetof`
  // arithmetic, a layout-compatible mirror, a byte view, `void *` into a
  // callee). The one cast kept: the deleting destructor's own `this` passed
  // to `operator delete`, which runs once the count reached zero.
  auto isOperatorDelete = [&](mlir::Operation *user) {
    auto call = mlir::dyn_cast<cir::CallOp>(user);
    auto callee = call ? call.getCalleeAttr() : nullptr;
    return callee && callee.getValue().starts_with("_ZdlPv");
  };
  auto exposesThroughCast = [&](cir::CastOp cast) {
    if (cast.getKind() == cir::CastKind::ptr_to_bool)
      return false;
    if (!mlir::isa<cir::PointerType>(cast.getSrc().getType()) ||
        cast.getSrc().getType() == cast.getType())
      return false;
    auto func = cast->getParentOfType<cir::FuncOp>();
    if (func && countFuncs.contains(func.getOperation()))
      return false;
    mlir::Attribute sm = func ? func.getCxxSpecialMemberAttr() : nullptr;
    if (auto dtor = mlir::dyn_cast_or_null<cir::CXXDtorAttr>(sm);
        dtor && originalPointee(cast.getSrc()) == dtor.getType() &&
        llvm::all_of(cast->getUsers(), isOperatorDelete))
      return false;
    return true;
  };
  auto holdsCount = [&](mlir::Type type) {
    while (auto ptr = mlir::dyn_cast_or_null<cir::PointerType>(type))
      type = ptr.getPointee();
    return type && llvm::any_of(fields, [&](const auto &field) {
             return recordHolds(type, field.first);
           });
  };
  std::function<void(mlir::Type, llvm::SmallVectorImpl<mlir::Type> &, unsigned)>
      leaves = [&](mlir::Type type, llvm::SmallVectorImpl<mlir::Type> &out,
                   unsigned depth) {
        if (depth > 8) {
          out.push_back(mlir::Type());
          return;
        }
        if (auto record = mlir::dyn_cast<cir::RecordType>(type)) {
          for (mlir::Type member : record.getMembers())
            leaves(member, out, depth + 1);
          return;
        }
        if (auto array = mlir::dyn_cast<cir::ArrayType>(type)) {
          leaves(array.getElementType(), out, depth + 1);
          return;
        }
        out.push_back(type);
      };
  auto exposeUnionPuns = [&](cir::RecordType record) {
    llvm::ArrayRef<mlir::Type> members = record.getMembers();
    if (members.size() > 1)
      for (mlir::Type member : members)
        if (!mlir::isa<cir::PointerType>(member))
          exposeHolders(member);
    llvm::SmallVector<mlir::Type> all;
    for (mlir::Type member : members)
      leaves(member, all, 0);
    llvm::SmallPtrSet<mlir::Type, 4> pointers, others;
    for (mlir::Type leaf : all)
      (leaf && mlir::isa<cir::PointerType>(leaf) && holdsCount(leaf) ? pointers
                                                                     : others)
          .insert(leaf);
    if (!pointers.empty() && (pointers.size() > 1 || !others.empty()))
      for (mlir::Type pointer : pointers)
        exposeBehind(pointer);
  };
  root->walk([&](mlir::Operation *op) {
    if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
      if (exposesThroughCast(cast))
        exposeBehind(cast.getSrc().getType());
      return;
    }
    if (mlir::isa<cir::InlineAsmOp>(op)) {
      for (mlir::Value operand : op->getOperands())
        exposeBehind(operand.getType());
      return;
    }
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(op)) {
      auto ptrTy = mlir::cast<cir::PointerType>(member.getAddr().getType());
      mlir::Type rec = ptrTy.getPointee();
      // A union puns a holder it holds by value, and a pointer to a holder
      // that shares its storage with a scalar of another type.
      if (auto record = mlir::dyn_cast<cir::RecordType>(rec);
          record && record.isUnion())
        exposeUnionPuns(record);
      if (!isCountField(rec, member.getIndex()))
        return;
      auto func = op->getParentOfType<cir::FuncOp>();
      if (func && countFuncs.contains(func.getOperation()))
        return;
      // The object's own constructor initializing the count, and its own
      // destructor, which runs only once the count reached zero.
      mlir::Attribute sm = func ? func.getCxxSpecialMemberAttr() : nullptr;
      auto initializes = [&](mlir::OpOperand &use) {
        if (auto store = mlir::dyn_cast<cir::StoreOp>(use.getOwner()))
          return store.getAddr() == member.getResult();
        auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner());
        cir::FuncOp callee =
            call ? call.getDirectCallee(*symTable) : cir::FuncOp();
        mlir::Attribute calleeSm =
            callee ? callee.getCxxSpecialMemberAttr() : nullptr;
        return use.getOperandNumber() == 0 &&
               mlir::isa_and_nonnull<cir::CXXCtorAttr>(calleeSm);
      };
      if (auto ctor = mlir::dyn_cast_or_null<cir::CXXCtorAttr>(sm);
          ctor && ctor.getType() == rec &&
          llvm::all_of(member->getUses(), initializes))
        return;
      if (auto dtor = mlir::dyn_cast_or_null<cir::CXXDtorAttr>(sm);
          dtor && dtor.getType() == rec)
        return;
      exposedCountRecords.insert(rec);
      return;
    }
    if (mlir::isa<cir::GetRuntimeMemberOp>(op)) {
      exposeBehind(originalPointee(op->getOperand(0)));
      return;
    }
    if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
      exposeBehind(originalPointee(copy.getSrc()));
      return;
    }
    if (mlir::isa<cir::MemCpyOp, cir::MemMoveOp, cir::MemCpyInlineOp>(op)) {
      for (mlir::Value operand : op->getOperands())
        exposeBehind(originalPointee(operand));
      return;
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      auto callee = call.getCalleeAttr();
      if (callee && llvm::is_contained({llvm::StringRef("memcpy"),
                                        llvm::StringRef("memmove"),
                                        llvm::StringRef("bcopy")},
                                       callee.getValue()))
        for (mlir::Value operand : call.getArgOperands())
          exposeBehind(originalPointee(operand));
    }
  });
}

bool RefcountOptPass::countChangesProvenQuiet(
    cir::CallOp copyCall, llvm::ArrayRef<cir::CallOp> dtorCalls) {
  if (!countChangeOnly(copyCall.getDirectCallee(*symTable),
                       /*decrement=*/false, 0)
           .proven)
    return false;
  for (cir::CallOp dtor : dtorCalls)
    if (!countChangeOnly(dtor.getDirectCallee(*symTable), /*decrement=*/true, 0)
             .proven)
      return false;
  return true;
}

// The smart pointers' own members (copy, move, destroy, assignment, read
// accessors, sinks) and pure destroys change or read an owner count without
// observing one.
static bool isTransparentMember(cir::FuncOp func) {
  cir::RefcountedMemberAttr member = getRefcountedMember(func);
  return member && member.getRole() != cir::RefcountRole::None &&
         member.getRole() != cir::RefcountRole::CountObserver &&
         member.getRole() != cir::RefcountRole::Deallocate;
}

bool RefcountOptPass::mayObserveOwners(cir::FuncOp root, bool unseenObserves) {
  auto &cache = observesOwnersCache[unseenObserves];
  if (auto it = cache.find(root); it != cache.end())
    return it->second;
  // Is an owner observer reachable from `root` through calls to functions
  // defined in the module? A cached answer is final: `false` is recorded only
  // for functions whose whole reachable set was walked.
  //
  // With `unseenObserves`, code that addresses a count field (see
  // countChangeOnly()) observes, as does code the walk cannot see: a
  // call with no direct callee (a virtual call through any vtable layout, a
  // checked vtable load, a function pointer), and a callee whose body is not
  // the one the call reaches (a declaration, or a weak, linkonce or common
  // definition the link can replace). The smart pointers' own members are
  // the exception; see isTransparentMember(). A call to the global
  // `operator new` or `operator delete` with no body here observes too: a
  // replacement defined elsewhere in the program can do anything, and only
  // a whole-program view can show that there is none.
  llvm::SmallPtrSet<mlir::Operation *, 16> visited;
  llvm::SmallVector<cir::FuncOp> worklist{root};
  visited.insert(root);
  bool observes = false;
  while (!worklist.empty() && !observes) {
    cir::FuncOp func = worklist.pop_back_val();
    func.walk([&](mlir::Operation *op) {
      // A read or write of a count field, by any member or directly, and an
      // access through which another thread may read one.
      if (unseenObserves &&
          (readsCountField(op) || synchronizesWithOtherThreads(op))) {
        observes = true;
        return mlir::WalkResult::interrupt();
      }
      if (!mlir::isa<cir::CallOp, cir::TryCallOp>(op))
        return mlir::WalkResult::advance();
      cir::FuncOp callee = cir::getCalleeFunc(op, *symTable);
      if (hasRole(callee, cir::RefcountRole::CountObserver) ||
          (!callee && unseenObserves)) {
        observes = true;
        return mlir::WalkResult::interrupt();
      }
      if (!callee)
        return mlir::WalkResult::advance();
      if (unseenObserves && isTransparentMember(callee))
        return mlir::WalkResult::advance();
      if (callee.isDeclaration() || callee.getBody().empty() ||
          (unseenObserves && cir::isInterposableLinkage(callee.getLinkage()))) {
        observes = unseenObserves;
        return observes ? mlir::WalkResult::interrupt()
                        : mlir::WalkResult::advance();
      }
      if (!visited.insert(callee).second)
        return mlir::WalkResult::advance();
      if (auto it = cache.find(callee); it != cache.end()) {
        observes = it->second;
        return observes ? mlir::WalkResult::interrupt()
                        : mlir::WalkResult::advance();
      }
      worklist.push_back(callee);
      return mlir::WalkResult::advance();
    });
  }
  if (observes) {
    cache[root] = true;
    return true;
  }
  // Nothing reachable from `root` observes, so nothing reachable from any
  // function the walk visited does either.
  for (mlir::Operation *visitedFunc : visited)
    cache[mlir::cast<cir::FuncOp>(visitedFunc)] = false;
  return false;
}

bool RefcountOptPass::callMayObserveOwners(mlir::Operation *call) {
  cir::FuncOp callee = cir::getCalleeFunc(call, *symTable);
  if (!callee || hasRole(callee, cir::RefcountRole::CountObserver))
    return true;
  if (isTransparentMember(callee))
    return false;
  if (callee.isDeclaration() || callee.getBody().empty() ||
      cir::isInterposableLinkage(callee.getLinkage()))
    return true;
  return mayObserveOwners(callee, /*unseenObserves=*/true);
}

void RefcountOptPass::emitWindowRejectRemark(cir::CallOp copyCall) {
  if (windowMayObserveOwners)
    emitMissedRemark(copyCall,
                     "a call before the copy's destructor may observe the "
                     "owners of an object",
                     cir::OptRejectReason::RcOwnersObserved,
                     &NumRefcountOptRejectedOwnersObserved);
  else
    emitMissedRemark(copyCall, "source alloca modified between copy and dtor",
                     cir::OptRejectReason::RcSourceModified,
                     &NumRefcountOptRejectedSourceModified);
}

void RefcountOptPass::runOnOperation() {
  // NOTE: this pass does NOT read `astCtx`. What it knows about a callee comes
  // from the CIR module: the `special_member` and `cir.refcounted_member`
  // attributes on cir.func, which CIRGen sets and fat objects carry. So it runs
  // on a merged module in cir-link, whose fat-object CIR carries no AST, and
  // under cir-opt. The member is kept only because the createRefcountOptPass()
  // overloads used by CIRPasses.cpp still pass it.

  mlir::Operation *op = getOperation();

  if (mlir::isa<mlir::ModuleOp>(op))
    theModule = mlir::cast<mlir::ModuleOp>(op);

  mlir::SymbolTable symTableStorage(theModule);
  symTable = &symTableStorage;

  // The fields the count updates of the module's refcounted copies and
  // destructors write, before any walk asks whether code reads one.
  op->walk([&](cir::CallOp call) {
    if (isRefcountedCopy(call))
      (void)countChangeOnly(call.getDirectCallee(*symTable),
                            /*decrement=*/false, 0);
    else if (call.getNumOperands() > 0 && isRefcountedDtor(call))
      (void)countChangeOnly(call.getDirectCallee(*symTable),
                            /*decrement=*/true, 0);
  });
  computeCountExposure(op);

  // Before the analyses, so they see the object a copy really reads.
  forwardReturnedArguments(op);

  // Compute analyses once (single pass, no fixpoint — consistent with MoveOpt).
  auto &pta = getAnalysis<PointsToAnalysis>();
  auto &liveObjects = getAnalysis<LiveObjectAnalysis>();
  reportPointsToBailOut(pta, op, "cir-refcount-opt");

  // Phase 2: Multi-caller function cloning.
  // Before the main per-call-site pass, do a module-level scan for functions
  // with guaranteed-safe parameters that have multiple callers. If some but
  // not all call sites can be optimized, clone the function into a
  // "guaranteed" variant and redirect optimizable call sites. This creates
  // a separate function symbol that can be used across TU boundaries in LTO.
  if (enableXfuncClone)
    runModuleLevelCloning(pta, liveObjects);

  // Main pass: collect all refcounted smart pointer copy constructor calls
  // and attempt to eliminate each copy+dtor pair.
  llvm::SmallVector<cir::CallOp> copies;
  op->walk([&](cir::CallOp call) {
    if (isRefcountedCopy(call)) {
      // Per-type candidate counter. Bumped here, at
      // the single collection walk, rather than inside the predicate:
      // `isRefcountedCopy` is also called from the use-classification loops, so
      // counting there would multiply-count one site.
      if (int entry = matchRefcountedTypeEntry(call); entry >= 0)
        ++*kRecognizedTypeCounters[entry];
      copies.push_back(call);
      return;
    }
    // Type-widening detector. This is the only hook
    // point that can see an unrecognized refcounted type: a copy the registry
    // does not match never enters `copies`, so it never reaches a reject
    // counter either — the pile is not under-counted, it is absent.
    detectUnrecognizedRefcountedType(call);
  });

  for (auto copyCall : copies) {
    // Without the copy, an owner observer anywhere the function reaches could
    // see one owner fewer: through the copy, its source, or another pointer
    // to the same object (`copy->HasOneRef()`).
    if (auto parent = copyCall->getParentOfType<cir::FuncOp>();
        parent && mayObserveOwners(parent)) {
      emitMissedRemark(copyCall,
                       "the function may observe the owners of an object",
                       cir::OptRejectReason::RcOwnersObserved,
                       &NumRefcountOptRejectedOwnersObserved);
      continue;
    }
    auto dstPtr = copyCall.getOperand(0);

    auto dtorCalls = findAllMatchingDtors(dstPtr);
    if (dtorCalls.empty())
      continue;

    // A copy whose reference moves on to another handle borrows its source,
    // or stays. The pair checks would redirect the move to the source, which
    // it would then empty.
    if (llvm::any_of(dstPtr.getUses(), // debug-uses: a debug op never moves
                     [&](mlir::OpOperand &use) {
                       return movedOutTo(*this, use).first != nullptr;
                     })) {
      borrowThroughMoves(copyCall, pta, liveObjects);
      continue;
    }

    // Check if this is a cross-function elimination (the copy alloca
    // is passed to a function whose parameter is guaranteed-safe).
    auto hasCrossFunctionUse = [&]() -> bool {
      for (auto &use : dstPtr.getUses()) {
        auto *user = use.getOwner();
        if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
          if (user == copyCall.getOperation())
            continue;
          if (isGuaranteedCallUse(call, use.getOperandNumber()))
            return true;
        }
        if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
          if (isGuaranteedCallUse(tryCall, use.getOperandNumber()))
            return true;
        }
        if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
          for (auto &loadUse : loadOp.getResult().getUses()) {
            if (auto call = mlir::dyn_cast<cir::CallOp>(loadUse.getOwner())) {
              if (isGuaranteedCallUse(call, loadUse.getOperandNumber()))
                return true;
            }
          }
        }
      }
      return false;
    };

    if (dtorCalls.size() == 1) {
      // Single dtor: use the original path.
      if (!isSafeToEliminate(copyCall, dtorCalls[0], pta, liveObjects) ||
          !countChangesProven(copyCall, dtorCalls))
        continue;
      if (hasCrossFunctionUse())
        ++NumCrossFunctionPairsEliminated;
      // eliminatePair() erases ops; the dtor-call cache is invalidated by
      // eraseOpAndInvalidate() rather than here, so that erase sites added
      // later cannot forget to do it.
      eliminatePair(copyCall, dtorCalls[0]);
    } else {
      // Multiple dtors (exception handling paths): use multi-dtor path.
      if (!isSafeToEliminate(copyCall, dtorCalls, pta, liveObjects) ||
          !countChangesProven(copyCall, dtorCalls))
        continue;
      if (hasCrossFunctionUse())
        ++NumCrossFunctionPairsEliminated;
      eliminatePair(copyCall, dtorCalls);
    }
  }

  // Clear caches for the next invocation.
  summaryCache.clear();
  analyzingFuncs.clear();
  dtorCallsPerFunc.clear();
  mayWriteMemoryCache.clear();

  // Then the copies the pairs above cannot reach: shared_ptr members of local
  // aggregates (RefcountOptAggregates.cpp).
  if (aggregates)
    runAggregatePhase();
}

//===----------------------------------------------------------------------===//
// Phase 2: Multi-caller function cloning
//===----------------------------------------------------------------------===//

/// Information about a call site that passes a refcounted copy to a callee
/// with a guaranteed-safe parameter.
struct CallSiteInfo {
  cir::CallOp callOp;                        // The call to the callee
  cir::CallOp copyCtorOp;                    // The copy ctor creating the temp
  llvm::SmallVector<cir::CallOp, 2> dtorOps; // The dtor(s) of the temp
  unsigned paramIdx; // Which callee parameter is guaranteed
  bool optimizable;  // Whether the caller can be optimized
};

void RefcountOptPass::runModuleLevelCloning(PointsToAnalysis &pta,
                                            LiveObjectAnalysis &liveObjects) {
  if (!theModule)
    return;

  // Step 1: Collect all internal functions with guaranteed-safe parameters.
  struct CandidateFunc {
    cir::FuncOp func;
    llvm::SmallVector<unsigned> guaranteedParams; // indices
  };
  llvm::SmallVector<CandidateFunc> candidates;

  theModule.walk([&](cir::FuncOp func) {
    // Only clone internal/private functions (not externally visible).
    if (func.isDeclaration())
      return;
    auto linkage = func.getLinkage();
    if (linkage != cir::GlobalLinkageKind::InternalLinkage &&
        linkage != cir::GlobalLinkageKind::PrivateLinkage)
      return;

    // Size guard: don't clone functions that are too large.
    unsigned opCount = 0;
    func.walk([&](mlir::Operation *) { ++opCount; });
    if (opCount > MaxCloneSize)
      return;

    // Check which parameters are guaranteed-safe.
    const auto &summary = getOrComputeSummary(func);
    llvm::SmallVector<unsigned> guaranteedParams;
    for (unsigned i = 0; i < summary.guaranteedParams.size(); ++i) {
      if (summary.guaranteedParams[i])
        guaranteedParams.push_back(i);
    }
    if (guaranteedParams.empty())
      return;

    candidates.push_back({func, std::move(guaranteedParams)});
  });

  if (candidates.empty())
    return;

  // Step 2: For each candidate, gather all call sites and partition them
  // into optimizable/non-optimizable.
  for (auto &candidate : candidates) {
    auto callee = candidate.func;

    // For each guaranteed parameter, collect call sites.
    // We process one parameter at a time for simplicity. In practice,
    // a single clone can handle all guaranteed params at once.
    // For now, we pick the first guaranteed param (usually there's one).
    // A more sophisticated version could handle multiple simultaneously.

    // Collect ALL call sites to this function in the module.
    llvm::SmallVector<cir::CallOp> callSites;
    auto calleeName = callee.getSymName();
    theModule.walk([&](cir::CallOp call) {
      auto calleeAttr = call.getCalleeAttr();
      if (calleeAttr && calleeAttr.getValue() == calleeName)
        callSites.push_back(call);
    });

    if (callSites.empty())
      continue;

    // For each call site, determine if it's optimizable for any of the
    // guaranteed parameters.
    llvm::SmallVector<CallSiteInfo> optimizableSites;
    for (auto callOp : callSites) {
      bool siteOptimizable = false;
      // The caller keeps its copy if it may observe owners itself.
      if (auto caller = callOp->getParentOfType<cir::FuncOp>();
          caller && mayObserveOwners(caller))
        continue;

      for (unsigned paramIdx : candidate.guaranteedParams) {
        // Check if this call site has a refcounted copy as the argument
        // for the guaranteed parameter.
        if (paramIdx >= callOp.getNumArgOperands()) {
          cir::emitOptimizationRemarkAnalysis(
              callOp, "cir-refcount-opt",
              llvm::Twine("clone: paramIdx ") + llvm::Twine(paramIdx) +
                  " >= numArgOperands " +
                  llvm::Twine(callOp.getNumArgOperands()));
          continue;
        }

        auto argVal = callOp.getArgOperand(paramIdx);

        // The argument may be either:
        // (a) A pointer to a temp alloca (alloca directly passed), or
        // (b) A loaded value from a temp alloca (value-based calling conv).
        // In case (b), we need to trace through the load to the alloca.
        mlir::Value tempAlloca = argVal;
        if (auto loadOp = argVal.getDefiningOp<cir::LoadOp>())
          tempAlloca = loadOp.getAddr();

        // The temp alloca should be an AllocaOp.
        if (!tempAlloca.getDefiningOp<cir::AllocaOp>())
          continue;

        // Look for a copy ctor that writes to this alloca.
        cir::CallOp copyCtorOp;
        mlir::Value srcPtr;

        for (auto &use : tempAlloca.getUses()) {
          auto *user = use.getOwner();
          if (auto copyCall = mlir::dyn_cast<cir::CallOp>(user)) {
            if (use.getOperandNumber() == 0 && isRefcountedCopy(copyCall)) {
              copyCtorOp = copyCall;
              srcPtr = copyCall.getOperand(1);
              break;
            }
          }
        }

        if (!copyCtorOp || !srcPtr)
          continue;

        // Find the dtor(s) for the temp alloca.
        auto dtorCalls = findAllMatchingDtors(tempAlloca);
        if (dtorCalls.empty())
          continue;

        // Simple liveness check: the source pointer must not be the
        // temp alloca itself (it should be a different alloca or param).
        if (srcPtr == tempAlloca)
          continue;

        // Check safety using the existing infrastructure.
        // The module-level PTA and LiveObjectAnalysis cover all functions.
        bool safe = false;
        if (dtorCalls.size() == 1)
          safe = isSafeToEliminate(copyCtorOp, dtorCalls[0], pta, liveObjects);
        else
          safe = isSafeToEliminate(copyCtorOp, dtorCalls, pta, liveObjects);
        safe = safe && countChangesProven(copyCtorOp, dtorCalls);

        if (safe) {
          siteOptimizable = true;
          optimizableSites.push_back(
              {callOp, copyCtorOp, dtorCalls, paramIdx, true});
          break; // This site is optimizable for at least one param
        }
      }

      (void)siteOptimizable;
    }

    // Decision: should we clone?
    unsigned M = optimizableSites.size();
    unsigned N = callSites.size();

    if (M == 0)
      continue; // No benefit

    if (N < 2)
      continue; // Single caller — no clone needed, Phase 1 handles it

    // Evaluate-only (-fclangir-opt-evaluate-only): report the cross-function
    // cloning + redirection this candidate WOULD perform (applied remarks +
    // counters), but do NOT materialize the clone, redirect call sites, or
    // erase any copy/dtor pairs. The classification above (optimizableSites,
    // via isSafeToEliminate) has already run unconditionally, so the reported
    // would-fire set equals what the transform path would clone. The clone op
    // does not exist in this mode, so the "cloned function" applied remark is
    // attached to the original callee instead.
    if (evaluateOnly) {
      cir::emitOptimizationRemark(
          callee, "cir-refcount-opt",
          "cloned function for guaranteed parameter elimination");
      ++NumFunctionsCloned;
      for (auto &site : optimizableSites) {
        cir::emitOptimizationRemark(site.callOp, "cir-refcount-opt",
                                    "redirected call site to guaranteed clone");
        ++NumPairsEliminated;
        ++NumCrossFunctionPairsEliminated;
        ++NumClonedCallSitesRedirected;
      }
      continue;
    }

    // M > 0 and N >= 2: clone the function. This creates a named
    // "guaranteed" variant that can be used across TU boundaries in LTO.
    // When M == N, all callers are redirected and the original becomes
    // dead (can be cleaned up by a dead-code pass later).
    // Create the clone.
    auto clone = callee.clone();

    // Build the clone name: @func_guaranteed_P where P is the param index.
    std::string cloneName = callee.getSymName().str() + "_guaranteed";
    for (unsigned paramIdx : candidate.guaranteedParams)
      cloneName += "_" + std::to_string(paramIdx);

    clone->setAttr(mlir::SymbolTable::getSymbolAttrName(),
                   mlir::StringAttr::get(callee.getContext(), cloneName));

    // Make the clone private.
    clone.setSymVisibility("private");
    clone.setLinkage(cir::GlobalLinkageKind::InternalLinkage);

    // Insert the clone into the module right after the original.
    symTable->insert(clone, mlir::Block::iterator(callee->getNextNode()));

    // In the clone, remove the destructors for the guaranteed parameters.
    // Walk the clone's body and erase dtor calls on the guaranteed params.
    auto &cloneBody = clone.getBody();
    if (!cloneBody.empty()) {
      auto &cloneEntry = cloneBody.front();
      for (unsigned paramIdx : candidate.guaranteedParams) {
        if (paramIdx >= cloneEntry.getNumArguments())
          continue;
        auto cloneParamVal = cloneEntry.getArgument(paramIdx);

        // Find and erase all refcounted dtors on this parameter.
        llvm::SmallVector<cir::CallOp> dtorsToErase;
        llvm::SmallVector<mlir::Value, 4> worklist;
        worklist.push_back(cloneParamVal);

        while (!worklist.empty()) {
          auto val = worklist.pop_back_val();
          for (auto &use : val.getUses()) {
            auto *user = use.getOwner();
            if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
              if (use.getOperandNumber() == 0 && isRefcountedDtor(call))
                dtorsToErase.push_back(call);
            }
            if (isTransparentPtrCast(user)) {
              if (auto result = user->getResult(0))
                worklist.push_back(result);
            }
          }
        }

        for (auto dtor : dtorsToErase)
          eraseOpAndInvalidate(dtor);
      }
    }

    cir::emitOptimizationRemark(
        clone, "cir-refcount-opt",
        "cloned function for guaranteed parameter elimination");
    ++NumFunctionsCloned;

    // Redirect optimizable call sites to the clone and eliminate the
    // copy+dtor at each.
    for (auto &site : optimizableSites) {
      // Redirect the call to the clone.
      site.callOp.setCalleeAttr(
          mlir::FlatSymbolRefAttr::get(callee.getContext(), cloneName));

      // Eliminate the copy ctor + dtor at this call site.
      // Redirect the call's argument from the temp to the original source.
      auto srcPtr = site.copyCtorOp.getOperand(1);
      auto dstPtr = site.copyCtorOp.getOperand(0); // temp alloca

      // The call's argument may be a loaded value from the temp alloca
      // (value-based calling convention). In that case, redirect the
      // load to read from the source alloca instead.
      auto callArg = site.callOp.getArgOperand(site.paramIdx);
      if (auto loadOp = callArg.getDefiningOp<cir::LoadOp>()) {
        // Redirect the load from the temp to the source.
        loadOp.setOperand(srcPtr);
      } else {
        // Direct pointer passing — redirect the call operand.
        site.callOp.setOperand(site.paramIdx, srcPtr);
      }

      // Erase the copy ctor and dtor(s).
      for (auto dtor : site.dtorOps)
        eraseOpAndInvalidate(dtor);
      eraseOpAndInvalidate(site.copyCtorOp);

      // Clean up the temp alloca if it has no remaining uses.
      if (auto *defOp = dstPtr.getDefiningOp()) {
        // Remove lifetime markers and loads first.
        llvm::SmallVector<mlir::Operation *, 4> toErase;
        for (auto &use : dstPtr.getUses()) {
          if (mlir::isa<cir::LifetimeEndOp>(use.getOwner()) ||
              mlir::isa<cir::LifetimeStartOp>(use.getOwner()))
            toErase.push_back(use.getOwner());
        }
        for (auto *op : toErase)
          eraseOpAndInvalidate(op);

        if (defOp->use_empty())
          eraseOpAndInvalidate(defOp);
      }

      cir::emitOptimizationRemark(site.callOp, "cir-refcount-opt",
                                  "redirected call site to guaranteed clone");
      ++NumPairsEliminated;
      ++NumCrossFunctionPairsEliminated;
      ++NumClonedCallSitesRedirected;
    }

    // Update the summary cache for the clone.
    summaryCache.erase(callee);
  }
}

void RefcountOptPass::setASTContext(clang::ASTContext *astCtx) {
  this->astCtx = astCtx;
}

std::unique_ptr<Pass> mlir::createRefcountOptPass() {
  auto pass = std::make_unique<RefcountOptPass>();
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createRefcountOptPass(clang::ASTContext *astCtx) {
  auto pass = std::make_unique<RefcountOptPass>();
  pass->setASTContext(astCtx);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createRefcountOptPass(clang::ASTContext *astCtx,
                                                  bool enableXfuncClone) {
  auto pass = std::make_unique<RefcountOptPass>();
  pass->setASTContext(astCtx);
  pass->setEnableXfuncClone(enableXfuncClone);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createRefcountOptPass(clang::ASTContext *astCtx,
                                                  bool enableXfuncClone,
                                                  bool emitMissedRemarks) {
  auto pass = std::make_unique<RefcountOptPass>();
  pass->setASTContext(astCtx);
  pass->setEnableXfuncClone(enableXfuncClone);
  pass->setEmitMissedRemarks(emitMissedRemarks);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createRefcountOptPass(clang::ASTContext *astCtx,
                                                  bool enableXfuncClone,
                                                  bool emitMissedRemarks,
                                                  bool evaluateOnly,
                                                  bool aggregates) {
  auto pass = std::make_unique<RefcountOptPass>();
  pass->setASTContext(astCtx);
  pass->setEnableXfuncClone(enableXfuncClone);
  pass->setEmitMissedRemarks(emitMissedRemarks);
  pass->setEvaluateOnly(evaluateOnly);
  pass->setAggregates(aggregates);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createRefcountOptPass(clang::ASTContext *astCtx,
                                                  bool enableXfuncClone,
                                                  bool emitMissedRemarks,
                                                  bool evaluateOnly) {
  auto pass = std::make_unique<RefcountOptPass>();
  pass->setASTContext(astCtx);
  pass->setEnableXfuncClone(enableXfuncClone);
  pass->setEmitMissedRemarks(emitMissedRemarks);
  pass->setEvaluateOnly(evaluateOnly);
  return std::move(pass);
}

// -fclangir-opt-evaluate-only aggregate contributor.
// Applied sums the elimination counters (intra + cross-function + sink). The
// two coarse buckets (intervening-use and
// cross-function ParamAnalysis) are now split into per-reason counters, so the
// aggregate maps each to its own OptRejectReason. The coarse
// NumRefcountOptRejections total is intentionally omitted (it double-counts the
// per-reason buckets).
void cir::collectRefcountOptAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-refcount-opt";
  agg.applied = NumPairsEliminated.getValue() +
                NumCrossFunctionPairsEliminated.getValue() +
                NumSinkPairsEliminated.getValue();
  cir::addOptReject(agg, NumRefcountOptRejectedInterveningLoadUse,
                    cir::OptRejectReason::RcInterveningLoadUse);
  // Intervening-use sub-reasons.
  cir::addOptReject(agg, NumRefcountOptRejectedInterveningBenignRead,
                    cir::OptRejectReason::RcInterveningBenignRead);
  cir::addOptReject(agg, NumRefcountOptRejectedInterveningLivenessExt,
                    cir::OptRejectReason::RcInterveningLivenessExtending);
  cir::addOptReject(agg, NumRefcountOptRejectedInterveningEscape,
                    cir::OptRejectReason::RcInterveningEscape);
  cir::addOptReject(agg, NumRefcountOptRejectedSourceModified,
                    cir::OptRejectReason::RcSourceModified);
  cir::addOptReject(agg, NumRefcountOptRejectedSourceNotLive,
                    cir::OptRejectReason::RcSourceNotLive);
  cir::addOptReject(agg, NumRefcountOptRejectedCopyDestSubobject,
                    cir::OptRejectReason::RcCopyDestSubobject);
  // Cross-function parameter (ParamAnalysis) sub-reasons.
  cir::addOptReject(agg, NumRefcountOptRejectedParamMovedNonAlloca,
                    cir::OptRejectReason::RcParamMovedNonAlloca);
  cir::addOptReject(agg, NumRefcountOptRejectedParamMoveSinkOnly,
                    cir::OptRejectReason::RcParamMoveSinkOnly);
  cir::addOptReject(agg, NumRefcountOptRejectedParamDestroyedByCallee,
                    cir::OptRejectReason::RcParamDestroyedByCallee);
  cir::addOptReject(agg, NumRefcountOptRejectedOwnersObserved,
                    cir::OptRejectReason::RcOwnersObserved);
  cir::addOptReject(agg, NumRefcountOptRejectedParamUnrecognizedCallUse,
                    cir::OptRejectReason::RcParamUnrecognizedCallUse);
  cir::addOptReject(agg, NumRefcountOptRejectedParamUnrecognizedTryCallUse,
                    cir::OptRejectReason::RcParamUnrecognizedTryCallUse);
  // ParamLoadedEscapes is decomposed into its decl-vs-visible ceiling split
  // the two sub-counters partition the parent
  // (Σ == NumRefcountOptRejectedParamLoadedEscapes), so — mirroring the Phase-1
  // sub-reason decomposition — the aggregate lists the children, not the
  // parent, to avoid double-counting the addressable/fundamental headroom.
  cir::addOptReject(agg, NumRefcountOptRejectedParamLoadedEscapesDeclCallee,
                    cir::OptRejectReason::RcParamLoadedEscapesDeclCallee);
  cir::addOptReject(agg, NumRefcountOptRejectedParamLoadedEscapesVisibleCallee,
                    cir::OptRejectReason::RcParamLoadedEscapesVisibleCallee);
  cir::addOptReject(agg, NumRefcountOptRejectedParamLoadedEscapesIndirectCallee,
                    cir::OptRejectReason::RcParamLoadedEscapesIndirectCallee);
  cir::addOptReject(agg, NumRefcountOptRejectedParamLoadedEscapesNonCallUse,
                    cir::OptRejectReason::RcParamLoadedEscapesNonCallUse);
  cir::addOptReject(agg, NumRefcountOptRejectedParamStoredNonAlloca,
                    cir::OptRejectReason::RcParamStoredNonAlloca);
  cir::addOptReject(agg, NumRefcountOptRejectedParamUnrecognizedStore,
                    cir::OptRejectReason::RcParamUnrecognizedStore);
  cir::addOptReject(agg, NumRefcountOptRejectedParamReturned,
                    cir::OptRejectReason::RcParamReturned);
  cir::addOptReject(agg, NumRefcountOptRejectedParamUnrecognizedUse,
                    cir::OptRejectReason::RcParamUnrecognizedUse);
  // Widening detectors go in `detectors`, NOT in
  // `rejects`. `rejects` is a strict partition of this pass's per-site missed
  // records and the two layers are gated against each other; a detector counts
  // something that is not a rejection — the sink buckets re-describe sites that
  // already counted under an intervening-use or ParamAnalysis reason, and the
  // type bucket counts sites that never became candidates at all — and emits no
  // per-site record. Neither may be summed with the reasons above.
  cir::addOptDetector(agg, NumRefcountOptSinkUnrecognizedNonStdCallee,
                      cir::OptRejectReason::RcSinkUnrecognizedNonStdCallee);
  cir::addOptDetector(agg, NumRefcountOptSinkUnrecognizedStdContainer,
                      cir::OptRejectReason::RcSinkUnrecognizedStdContainer);
  cir::addOptDetector(agg, NumRefcountOptSinkUnrecognizedStdMethod,
                      cir::OptRejectReason::RcSinkUnrecognizedStdMethod);
  cir::addOptDetector(agg, NumRefcountOptSinkUnrecognizedOperandPosition,
                      cir::OptRejectReason::RcSinkUnrecognizedOperandPosition);
  cir::addOptDetector(agg, NumRefcountOptSinkParamByReference,
                      cir::OptRejectReason::RcSinkParamByReference);
  cir::addOptDetector(
      agg, NumRefcountOptTypeUnrecognizedCandidate,
      cir::OptRejectReason::RcTypeUnrecognizedRefcountCandidate);
  // Defined-callee sink buckets: the population the whitelist detectors above
  // structurally cannot see (header-only container templates).
  cir::addOptDetector(agg, NumRefcountOptSinkContainerRecognized,
                      cir::OptRejectReason::RcSinkContainerRecognized);
  cir::addOptDetector(agg, NumRefcountOptSinkContainerDeclined,
                      cir::OptRejectReason::RcSinkContainerDeclined);
  cir::addOptDetector(agg, NumRefcountOptSinkNonContainerDeclined,
                      cir::OptRejectReason::RcSinkNonContainerDeclined);
  cir::addOptDetector(agg, NumRefcountOptSinkSourceLive,
                      cir::OptRejectReason::RcSinkSourceLive);
  // Per-type candidate counters, one per registry entry.
  for (auto *counter : kRecognizedTypeCounters)
    cir::addOptDetector(agg, *counter,
                        cir::OptRejectReason::RcTypeCandidateRecognized);
  out.push_back(std::move(agg));
}
