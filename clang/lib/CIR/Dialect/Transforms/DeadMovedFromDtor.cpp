//===- DeadMovedFromDtor.cpp - elide destructors of moved-from objects ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "DeadMovedFromDtor.h"
#include "MoveSemanticsUtils.h"
#include "mlir/IR/Dominance.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"

#include <optional>
#include <tuple>

#define DEBUG_TYPE "cir-dead-moved-from-dtor"

// NOTE: counters are ALWAYS_ENABLED_STATISTIC (not plain
// STATISTIC) so they keep counting on the shipping/release (NDEBUG) toolchain
// where plain STATISTIC is a no-op. The opportunity-analysis pipeline
// serializes these aggregates, so they must survive on release.

// --- dead-moved-from-dtor (cir-dead-moved-from-dtor) ---
ALWAYS_ENABLED_STATISTIC(
    NumDMDTApplied,
    "dead-moved-from-dtor: move-ctor candidates that eliminated at least one "
    "moved-from destructor (per-candidate applied counter)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRemoved,
    "dead-moved-from-dtor: destructors of moved-from sources eliminated");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRemovedIPA,
    "dead-moved-from-dtor: destructors eliminated via interprocedural "
    "guarantee (IPA)");
// dead-moved-from-dtor: analysis counter. Number of
// move candidates whose source was chased through one or more identity /
// forwarding calls (std::move/forward/addressof/...) to reach the value that
// carries the object's dtor. This is the identity-call fraction of the old
// ViaCallResult bucket; the ViaCallResult reject count drops by exactly this
// many (the residual is non-identity call results, e.g. accessors).
ALWAYS_ENABLED_STATISTIC(
    NumDMDTSourceIdentityCallWalked,
    "dead-moved-from-dtor: move sources chased through an identity/forwarding "
    "call (std::move/forward/addressof/...) to the forwarded argument");
// dead-moved-from-dtor: move-source-not-rooted-at-alloca, split into
// sub-reasons. findAllocaRoot already walks
// value-preserving cast/get_member/base_class_addr chains, so the reject fires
// only at a non-alloca terminal; these classify that terminal. Σ == the old
// NumDMDTRejectedSourceNotAlloca.
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceViaCallResult,
    "dead-moved-from-dtor: rejected — move source is a call result (e.g. "
    "std::move/forward or an accessor); walkable in principle");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceViaLoad,
    "dead-moved-from-dtor: rejected — move source is a loaded pointer "
    "(reference/indirection), not a local alloca");
// ViaLoad sub-histogram: split the #1-DMDT-blocker
// ViaLoad bucket along TWO orthogonal dimensions so we can see the TRUE per-TU
// liftable fraction and which capture strategy (Option A: consult the existing
// Andersen PTA; Option B: a reference marker) would fire. Behavior-neutral: no
// transform / no gate change — only finer classification. The parent
// NumDMDTRejectedSourceViaLoad still increments, so Σ(shape leaves) ==
// Σ(pta leaves) == parent ViaLoad (the invariant we verify).
//
// Dimension A — static shape of the loaded reference/pointer slot:
ALWAYS_ENABLED_STATISTIC(
    NumDMDTViaLoadRefLocal,
    "dead-moved-from-dtor: ViaLoad — loaded slot is a local ptr alloca with a "
    "single binding store rooted at a LOCAL alloca (per-TU liftable; Option "
    "A/B "
    "sweet spot)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTViaLoadRefParam,
    "dead-moved-from-dtor: ViaLoad — loaded slot is a function-argument spill "
    "/ "
    "the reference traces to a FuncOp parameter (caller-provided; per-TU "
    "dead-end, needs LTO/IPA)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTViaLoadMember,
    "dead-moved-from-dtor: ViaLoad — loaded slot is a member/get_member into a "
    "non-local, has multiple stores, or its binding roots at a "
    "call/global/unknown (genuinely aliased)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTViaLoadUnknownSlot,
    "dead-moved-from-dtor: ViaLoad — loaded slot shape not recognized (walk "
    "gave up: non-entry block-arg, zero-store slot, or unmodeled def)");
// Dimension B — READ-ONLY Andersen PTA resolvability of the loaded pointer
// (pta.valPointsTo[loadResult]); this is the key number: how much the EXISTING
// PTA already buys with zero representation change.
ALWAYS_ENABLED_STATISTIC(NumDMDTViaLoadPtaSingletonLocal,
                         "dead-moved-from-dtor: ViaLoad — PTA resolves the "
                         "loaded pointer to exactly "
                         "one non-escaped local alloca (Option A would fire)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTViaLoadPtaUnresolvable,
    "dead-moved-from-dtor: ViaLoad — PTA resolves the loaded pointer to "
    "multiple / escaped / unknown(top) objects (PTA cannot help)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceSubobject,
    "dead-moved-from-dtor: rejected — move source is a get_member subobject "
    "(own dtor) of a non-local base");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceNonLocalArg,
    "dead-moved-from-dtor: rejected — move source is a block argument / "
    "function parameter (non-local per-TU)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceChaseLimit,
    "dead-moved-from-dtor: rejected — move-source root walk hit the hop "
    "cap before reaching an alloca");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceUnknownOp,
    "dead-moved-from-dtor: rejected — move source terminates at an "
    "unmodeled defining op");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedNonCallUse,
    "dead-moved-from-dtor: rejected — source has unsupported non-call "
    "use (load/store/cast/derived-ptr extending past the move)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedUseAfterMove,
    "dead-moved-from-dtor: rejected — non-ctor/non-dtor use does not "
    "strictly precede the move");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedNoMatchingDtor,
    "dead-moved-from-dtor: rejected — no matching destructor found for "
    "the source");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedNotDominated,
    "dead-moved-from-dtor: rejected — move does not effectively "
    "dominate any candidate destructor");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedCleanupRegion,
    "dead-moved-from-dtor: rejected — IPA dtor lives in a cleanup "
    "region (different from the guaranteed-move call's region)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedMoveCallShape,
    "dead-moved-from-dtor: rejected — move call shape unrecognized "
    "(<2 operands, unresolved callee, or no enclosing func)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedCleanupPromotion,
    "dead-moved-from-dtor: rejected — move runs only on the unwind path "
    "(cir.scope cleanup region) and cannot be promoted past its scope");

// On by default. The transform accepts any use of the source that precedes
// the move, including a call that captures its address. Code after the move
// can then write a live value back into the moved-from object through that
// address, and the elided destructor was needed. So a source the points-to
// analysis says may have escaped keeps its destructor. Setting this to false
// restores the unsound rule, for measurement only.
static llvm::cl::opt<bool> ClDmdtRejectEscaped(
    "cir-dmdt-reject-escaped", llvm::cl::init(true), llvm::cl::Hidden,
    llvm::cl::desc("dead-moved-from-dtor: keep the destructor of a source "
                   "whose address may have escaped"));

// The escape question needs the points-to analysis to model two operations
// precisely, or every local in an -ftrivial-auto-var-init=zero build (its
// initialization memset) and every local with a destructor (the destructor
// call) reads as escaped. The gate builds its own analysis with both, so it
// changes nothing for the other points-to consumers.
static constexpr PointsToAnalysis::Precision kEscapeGatePrecision{
    /*modelMemset=*/true, /*dtorThisNoEscape=*/true};

// Opt-in, default off. The C++ standard itself specifies the moved-from state
// of three library types, and that destroying it has no effect:
//   unique_ptr(unique_ptr&& u): u.get() == nullptr afterwards
//     [unique.ptr.single.ctor]; ~unique_ptr: "If get() == nullptr there are no
//     effects" [unique.ptr.single.dtor]. The deleter subobject is still
//     destroyed, so only std::default_delete qualifies; the array form too.
//   shared_ptr(shared_ptr&& r): r is empty afterwards
//     [util.smartptr.shared.const]; ~shared_ptr: if *this is empty "there are
//     no side effects" [util.smartptr.shared.dest].
//   weak_ptr(weak_ptr&& r): r is empty afterwards
//     [util.smartptr.weak.const]; destroying an empty weak_ptr touches no
//     control block.
// So for these the proof needs no body at all: whatever library implements
// them, the destructor of the moved-from source is a no-op. The structural
// proof below cannot see this in libc++, where unique_ptr clears its source
// through release() and guards its delete inside reset(), one call away.
static llvm::cl::opt<bool> ClDmdtStdSmartPtrs(
    "cir-dmdt-std-smart-ptrs", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("dead-moved-from-dtor: a moved-from std::unique_ptr, "
                   "std::shared_ptr or std::weak_ptr is destroyed without "
                   "effect (the standard specifies both)"));

ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedSourceEscaped,
    "dead-moved-from-dtor: rejected — the source's address may have escaped "
    "before the move (-cir-dmdt-reject-escaped)");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedIPAInterposable,
    "dead-moved-from-dtor: IPA callee summary not trusted -- the definition "
    "may be replaced at link or load time");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedCtorAfterMove,
    "dead-moved-from-dtor: rejected — source is constructed again after the "
    "move, re-establishing a live object");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedMoveCtorNotVisible,
    "dead-moved-from-dtor: rejected — move constructor has no body in this "
    "TU, so the moved-from state is unknowable");
ALWAYS_ENABLED_STATISTIC(
    NumDMDTRejectedDtorNotProvenNoOp,
    "dead-moved-from-dtor: rejected — could not prove destroying the "
    "moved-from state is a no-op");

// DeadMovedFromDtorPass method implementations

bool DeadMovedFromDtorPass::isMoveConstructor(cir::CallOp call) {
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;

  // Check the cxx_special_member attribute on the callee.
  auto specialMember = calleeFunc.getCxxSpecialMember();
  if (!specialMember)
    return false;

  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(*specialMember);
  if (!ctorAttr)
    return false;

  return ctorAttr.getCtorKind() == cir::CtorKind::Move;
}

bool DeadMovedFromDtorPass::isDestructor(cir::CallOp call) {
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;

  auto specialMember = calleeFunc.getCxxSpecialMember();
  if (!specialMember)
    return false;

  return mlir::isa<cir::CXXDtorAttr>(*specialMember);
}

bool DeadMovedFromDtorPass::isSameRecordType(cir::FuncOp moveFunc,
                                             cir::FuncOp dtorFunc) {
  auto moveSM = moveFunc.getCxxSpecialMember();
  auto dtorSM = dtorFunc.getCxxSpecialMember();
  if (!moveSM || !dtorSM)
    return false;

  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(*moveSM);
  auto dtorAttr = mlir::dyn_cast<cir::CXXDtorAttr>(*dtorSM);
  if (!ctorAttr || !dtorAttr)
    return false;

  return ctorAttr.getType() == dtorAttr.getType();
}

// Recognize the small, CLOSED set of std:: identity
// / forwarding calls that return EXACTLY their argument's address/reference
// unchanged, so the move-source alloca-root walk may continue *through* the
// call to its argument.
//
// The whitelist is the C++ "cast-only" helpers: std::move / std::forward /
// std::move_if_noexcept / std::forward_like / std::as_const / std::addressof.
// Each returns a pointer/reference denoting the SAME storage as its single
// argument, performs no allocation/copy, and transfers no ownership -- so
// eliding the argument object's dtor after a move *through* one is exactly as
// sound as the builtin-folded case (where CIRGen lowers these to a bare
// `emitLValue(arg).getPointer()` with no call at all; see CIRGenBuiltin.cpp
// BImove/BIforward/BIaddressof/...). These survive as real cir.call ops only
// when NOT builtin-folded (e.g. taken via a using-decl the builtin table
// misses), which is exactly the ViaCallResult population we want to recover.
//
// Deliberately CONSERVATIVE: a general "accessor that returns a reference"
// (e.g. vector::back(), optional::operator*, unique_ptr::get()) is NOT an
// identity forwarder -- it returns a reference into a DIFFERENT (often heap)
// object with its own lifetime/dtor, so walking through it would be unsound.
// Only the closed whitelist above qualifies. Returns the forwarded operand
// index (always 0 for these single-argument helpers) or -1.
static int identityForwardArgIndex(mlir::Operation *op,
                                   mlir::SymbolTable &symTable) {
  if (!mlir::isa<cir::CallOp, cir::TryCallOp>(op))
    return -1;
  cir::FuncOp callee = getCalleeFunc(op, symTable);
  if (!callee)
    return -1;
  llvm::StringRef name = callee.getSymName();
  // Itanium mangling: the std namespace prefix (`_ZSt...` for a plain std::,
  // `_ZNSt...` for an inline-namespaced std::__1:: as in libc++) followed by a
  // length-prefixed name component. The trailing `I` pins the match to the
  // function-template instantiation (all six helpers are templates), which
  // avoids collisions with unrelated symbols that merely contain the substring.
  if (!name.starts_with("_ZSt") && !name.starts_with("_ZNSt"))
    return -1;
  static constexpr llvm::StringLiteral kTokens[] = {
      llvm::StringLiteral("4moveI"),              // std::move
      llvm::StringLiteral("7forwardI"),           // std::forward
      llvm::StringLiteral("17move_if_noexceptI"), // std::move_if_noexcept
      llvm::StringLiteral("12forward_likeI"),     // std::forward_like
      llvm::StringLiteral("8as_constI"),          // std::as_const
      llvm::StringLiteral("9addressofI"),         // std::addressof
  };
  for (llvm::StringRef tok : kTokens)
    if (name.contains(tok))
      return op->getNumOperands() >= 1 ? 0 : -1;
  return -1;
}

// Walk a move-source pointer back through identity /
// forwarding calls (see identityForwardArgIndex) to the underlying argument
// value, so the rest of the dead-moved-from-dtor analysis (alloca-root gate,
// use enumeration, dtor matching) operates on the value that actually carries
// the object's ctor/dtor uses -- the forwarded call result itself only feeds
// the move ctor. Bounded by a fixed chase limit to cap compile-time on the
// large ViaCallResult population. `hops` receives the number of identity calls
// stripped (0 == value unchanged, i.e. the common non-identity case).
static constexpr unsigned kDmdtIdentityCallChaseLimit = 8;
static mlir::Value stripIdentityForwardingCalls(mlir::Value v,
                                                mlir::SymbolTable &symTable,
                                                unsigned &hops) {
  hops = 0;
  for (unsigned i = 0; i < kDmdtIdentityCallChaseLimit; ++i) {
    mlir::Operation *def = v.getDefiningOp();
    if (!def)
      break;
    int fwd = identityForwardArgIndex(def, symTable);
    if (fwd < 0 || static_cast<unsigned>(fwd) >= def->getNumOperands())
      break;
    v = def->getOperand(fwd);
    ++hops;
  }
  return v;
}

// Sub-classify WHY findAllocaRoot(v) failed, so the
// missed-remark sub-histogram separates the cheaply-liftable move sources
// (call/load results) from the unsound (non-local subobject) and the merely
// non-local (block-arg) ones. Re-walks the SAME value-preserving chain
// findAllocaRoot walks (cast/get_member/base_class_addr) and reports the
// terminal that broke it. Precondition: findAllocaRoot(v) returned null.
namespace {
struct DmdtSourceReject {
  cir::OptRejectReason reason;
  std::string message;
};

// ViaLoad Dimension-A shape of the loaded reference/pointer slot.
enum class ViaLoadShape { RefLocal, RefParam, Member, UnknownSlot };
} // namespace

// True iff `v` is an entry-block argument of a cir.func (i.e. a function
// parameter — the object lives in the caller's frame).
static bool isFuncEntryArg(mlir::Value v) {
  auto ba = mlir::dyn_cast<mlir::BlockArgument>(v);
  if (!ba)
    return false;
  mlir::Block *blk = ba.getOwner();
  return blk->isEntryBlock() &&
         mlir::isa_and_nonnull<cir::FuncOp>(blk->getParentOp());
}

// Walk `v` through value-preserving cast/get_member/base_class_addr hops and
// report whether it roots at a function parameter (block arg of a cir.func
// entry block). Mirrors findAllocaRoot's walk but for the param terminal.
static bool valueRootsAtFuncArg(mlir::Value v) {
  for (unsigned i = 0; i < 8; ++i) {
    if (isFuncEntryArg(v))
      return true;
    mlir::Operation *def = v.getDefiningOp();
    if (!def)
      return false;
    if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::BaseClassAddrOp>(def)) {
      v = def->getOperand(0);
      continue;
    }
    return false;
  }
  return false;
}

// Dimension A: classify the SHAPE of a ViaLoad's loaded slot (`slot` is the
// address operand of the terminal cir.load). See ViaLoadShape / the counters.
static ViaLoadShape classifyViaLoadShape(mlir::Value slot) {
  // Walk the slot to its root through pure pointer derivations. A get_member
  // hop means the reference lives in a subobject/member field, not a plain
  // `!cir.ptr` local — that is the Member bucket regardless of the base.
  mlir::Value cur = slot;
  bool sawMember = false;
  cir::AllocaOp slotAlloca;
  for (unsigned i = 0; i < 8; ++i) {
    if (auto ba = mlir::dyn_cast<mlir::BlockArgument>(cur)) {
      // Slot itself is a block arg. A cir.func parameter that is a pointer slot
      // is caller-provided (RefParam); any other region block-arg is unmodeled.
      if (isFuncEntryArg(ba))
        return sawMember ? ViaLoadShape::Member : ViaLoadShape::RefParam;
      return ViaLoadShape::UnknownSlot;
    }
    mlir::Operation *def = cur.getDefiningOp();
    if (!def)
      return ViaLoadShape::UnknownSlot;
    if (auto a = mlir::dyn_cast<cir::AllocaOp>(def)) {
      slotAlloca = a;
      break;
    }
    if (mlir::isa<cir::GetMemberOp>(def))
      sawMember = true;
    if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::BaseClassAddrOp>(def)) {
      cur = def->getOperand(0);
      continue;
    }
    // Root is a global / call result / other non-local: genuinely aliased.
    return ViaLoadShape::Member;
  }
  if (!slotAlloca)
    return ViaLoadShape::UnknownSlot;
  // The reference is stored in a member field of a local — treat as Member
  // (it is not a plain `!cir.ptr<T>` reference local).
  if (sawMember)
    return ViaLoadShape::Member;

  // Plain local pointer slot. Its shape hinges on how it is bound: find the
  // stores INTO the slot (store %val, %slot -> slot is operand 1).
  cir::StoreOp singleStore;
  unsigned numStores = 0;
  for (auto &use : slotAlloca.getResult().getUses()) {
    if (auto st = mlir::dyn_cast<cir::StoreOp>(use.getOwner())) {
      if (use.getOperandNumber() == 1) { // addr operand
        ++numStores;
        singleStore = st;
      }
    }
  }
  if (numStores == 0)
    return ViaLoadShape::UnknownSlot; // binding not visible in this view
  if (numStores > 1)
    return ViaLoadShape::Member; // multiple bindings -> aliased

  // Single dominating binding store: where does the stored pointer come from?
  mlir::Value bound = singleStore.getValue();
  if (findAllocaRoot(bound))
    return ViaLoadShape::RefLocal; // binds to a LOCAL alloca
  if (valueRootsAtFuncArg(bound))
    return ViaLoadShape::RefParam; // binds to a caller pointer/parameter
  return ViaLoadShape::Member;     // binds to a call/global/unknown
}

// Dimension B: READ-ONLY Andersen PTA resolvability of the loaded pointer.
// Returns true iff PTA resolves `loadResult` to exactly one non-escaped local
// alloca (the case where Option A — consulting the existing PTA — would fire).
// Does NOT mutate IR; only queries the already-built analysis (via find(), so
// it does not even grow the map).
static bool viaLoadPtaSingletonLocal(mlir::Value loadResult,
                                     PointsToAnalysis &pta) {
  auto it = pta.valPointsTo.find(loadResult);
  if (it == pta.valPointsTo.end())
    return false;
  const auto &pointsTo = it->second;
  if (pointsTo.size() != 1)
    return false;
  mlir::Value obj = pointsTo.front();
  if (!obj || obj == pta.unknown()) // unknown/top
    return false;
  if (pta.escaped(obj))
    return false;
  return mlir::isa_and_nonnull<cir::AllocaOp>(obj.getDefiningOp());
}

// Classify a ViaLoad reject. `load` is the terminal cir.load
// that broke findAllocaRoot; `loadResult` is its result value. Increments the
// parent ViaLoad counter AND both orthogonal sub-partition counters (shape and
// PTA-resolvability), and returns the finer shape reason + a message carrying
// the PTA verdict (harvestable from per-site records). Σ(shape) == Σ(pta) ==
// parent ViaLoad (behavior-neutral).
static DmdtSourceReject classifyViaLoad(cir::LoadOp load,
                                        mlir::Value loadResult,
                                        PointsToAnalysisFor ptaFor) {
  ++NumDMDTRejectedSourceViaLoad; // parent bucket unchanged

  // Dimension A: static shape of the loaded slot.
  ViaLoadShape shape = classifyViaLoadShape(load.getAddr());
  cir::OptRejectReason reason;
  llvm::StringRef shapeDesc;
  switch (shape) {
  case ViaLoadShape::RefLocal:
    ++NumDMDTViaLoadRefLocal;
    reason = cir::OptRejectReason::DmdtSourceViaLoadRefLocal;
    shapeDesc = "reference local bound to a local alloca (single store)";
    break;
  case ViaLoadShape::RefParam:
    ++NumDMDTViaLoadRefParam;
    reason = cir::OptRejectReason::DmdtSourceViaLoadRefParam;
    shapeDesc =
        "reference parameter / function-argument spill (caller-provided)";
    break;
  case ViaLoadShape::Member:
    ++NumDMDTViaLoadMember;
    reason = cir::OptRejectReason::DmdtSourceViaLoadMember;
    shapeDesc = "member/heap/multi-store/aliased loaded slot";
    break;
  case ViaLoadShape::UnknownSlot:
    ++NumDMDTViaLoadUnknownSlot;
    reason = cir::OptRejectReason::DmdtSourceViaLoadUnknownSlot;
    shapeDesc = "unrecognized loaded slot";
    break;
  }

  // Dimension B: read-only PTA resolvability of the loaded pointer.
  bool ptaSingleton = viaLoadPtaSingletonLocal(loadResult, ptaFor(load));
  llvm::StringRef ptaTag;
  if (ptaSingleton) {
    ++NumDMDTViaLoadPtaSingletonLocal;
    ptaTag = " [pta:singleton-local]";
  } else {
    ++NumDMDTViaLoadPtaUnresolvable;
    ptaTag = " [pta:unresolvable]";
  }

  return {reason, ("dead-moved-from-dtor: rejected: move source is a loaded "
                   "reference/pointer (" +
                   shapeDesc + ")" + ptaTag)
                      .str()};
}

static DmdtSourceReject classifySourceNotAlloca(mlir::Value v,
                                                PointsToAnalysisFor ptaFor) {
  // Passing through a get_member means the source denotes a class subobject
  // (which has its OWN destructor); if the chain never roots at an alloca the
  // base is non-local, so eliding that subobject's dtor would be UNSOUND. This
  // dominates the terminal classification below.
  bool sawSubobject = false;
  for (unsigned i = 0; i < 8; ++i) {
    mlir::Operation *def = v.getDefiningOp();
    if (!def) {
      // Block argument / function parameter: the object lives in another frame.
      if (sawSubobject) {
        ++NumDMDTRejectedSourceSubobject;
        return {cir::OptRejectReason::DmdtSourceSubobjectOfNonLocal,
                "dead-moved-from-dtor: rejected: move source is a get_member "
                "subobject (own dtor) of a non-local (block-argument) base"};
      }
      ++NumDMDTRejectedSourceNonLocalArg;
      return {cir::OptRejectReason::DmdtSourceNonLocalArg,
              "dead-moved-from-dtor: rejected: move source is a block argument "
              "/ function parameter (non-local), not a local alloca"};
    }
    if (mlir::isa<cir::GetMemberOp>(def))
      sawSubobject = true;
    if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::BaseClassAddrOp>(def)) {
      v = def->getOperand(0);
      continue;
    }
    // Non-walkable terminal. Subobject-of-non-local dominates (unsound).
    if (sawSubobject) {
      ++NumDMDTRejectedSourceSubobject;
      return {cir::OptRejectReason::DmdtSourceSubobjectOfNonLocal,
              "dead-moved-from-dtor: rejected: move source is a get_member "
              "subobject (own dtor) of a non-local base"};
    }
    if (mlir::isa<cir::CallOp, cir::TryCallOp>(def)) {
      ++NumDMDTRejectedSourceViaCallResult;
      return {cir::OptRejectReason::DmdtSourceViaCallResult,
              "dead-moved-from-dtor: rejected: move source is a call result "
              "(e.g. std::move/forward or an accessor), not a local alloca"};
    }
    if (auto load = mlir::dyn_cast<cir::LoadOp>(def))
      // ViaLoad: sub-classify by referent shape AND PTA resolvability.
      return classifyViaLoad(load, v, ptaFor);
    ++NumDMDTRejectedSourceUnknownOp;
    return {cir::OptRejectReason::DmdtSourceUnknownOp,
            "dead-moved-from-dtor: rejected: move source terminates at an "
            "unmodeled defining op, not a local alloca"};
  }
  // Ran out of hops before reaching an alloca or a terminal.
  ++NumDMDTRejectedSourceChaseLimit;
  return {cir::OptRejectReason::DmdtSourceChaseLimit,
          "dead-moved-from-dtor: rejected: move-source root walk hit the hop "
          "cap before reaching a local alloca"};
}

void DeadMovedFromDtorPass::eliminateDeadMovedFromDtors(
    PointsToAnalysisFor ptaFor) {
  mlir::Operation *op = getOperation();

  // Collect all move constructor calls. A cir.obj.init says itself which
  // kind of construction its call is.
  llvm::SmallVector<cir::CallOp> moveCalls;
  op->walk([&](cir::CallOp call) {
    if (auto init = mlir::dyn_cast<cir::ObjInitOp>(call->getParentOp())) {
      if (init.getKind() == cir::ObjInitKind::Move)
        moveCalls.push_back(call);
      return;
    }
    if (isMoveConstructor(call))
      moveCalls.push_back(call);
  });

  if (moveCalls.empty())
    return;

  // For each move constructor call, check if the source's destructor can be
  // eliminated. The approach:
  //   - Enumerate ALL uses of the source pointer
  //   - Classify each as: ctor, move-ctor (this one), dtor, lifetime, or other
  //   - "Other" uses that come BEFORE the move are allowed (the object is
  //     still valid -- this handles cross-function patterns where the object
  //     is used via method calls, passed by reference, etc. before being moved)
  //   - "Other" uses that come AFTER the move are unexpected and block
  //     the optimization
  //   - If there are no unexpected post-move uses, and there ARE dtor uses,
  //     the destructor can be eliminated
  //   - Additionally, the move constructor must dominate all candidate
  //     destructors to ensure the move always executes before the dtor
  //     (handles conditional moves).
  llvm::SmallVector<mlir::Operation *> dtorsToErase;
  llvm::SmallPtrSet<mlir::Operation *, 4> dtorsAlreadyClaimed;

  // Cache mlir::DominanceInfo per FuncOp -- it walks the CFG once to build
  // the dominator tree, so we want to reuse it across moves in the same
  // function. We construct it lazily so functions with no eligible move
  // constructors don't pay the cost.
  llvm::DenseMap<cir::FuncOp, std::unique_ptr<mlir::DominanceInfo>> domCache;
  auto getDom = [&](cir::FuncOp func) -> mlir::DominanceInfo & {
    auto &slot = domCache[func];
    if (!slot)
      slot = std::make_unique<mlir::DominanceInfo>(func);
    return *slot;
  };

  // NOTE: rejection remarks below MUST go through
  // cir::emitOptimizationRemarkMissed (which adds the [CIR-PASS-MISSED:...]
  // prefix). The CIRPassRemarkHandler installed by CIRGenAction silently drops
  // those by default unless -Rpass-missed=cir-dead-moved-from-dtor is passed.
  // A bare
  // op-attached emitRemark serializes the entire move call op into stderr
  // (Operation::emitRemark + shouldPrintOpOnDiagnostic), which on real
  // workloads (e.g. gRPC) produces hundreds of MB of output and OOMs the
  // compiler.
  for (auto moveCall : moveCalls) {
    mlir::Operation *moveSite = cir::objectSite(moveCall);

    // The source pointer is operand 1 (operand 0 is the destination/this).
    if (moveCall->getNumOperands() < 2) {
      ++NumDMDTRejectedMoveCallShape;
      cir::emitOptimizationRemarkMissed(
          moveCall, "cir-dead-moved-from-dtor",
          cir::OptRejectReason::DmdtMoveCallShape,
          "dead-moved-from-dtor: rejected: move call has <2 operands");
      continue;
    }

    mlir::Value srcPtr = moveCall->getOperand(1);

    // If the source is produced by an identity /
    // forwarding call (std::move/forward/addressof/...), chase through it to
    // the forwarded argument. The forwarded call result itself only feeds the
    // move ctor; the object's ctor/dtor uses live on the argument value. We
    // therefore re-root the ENTIRE analysis below (alloca-root gate, use
    // enumeration, dtor match) onto `srcRoot`. For a non-identity call result
    // (e.g. an accessor returning a reference into another object) this is a
    // no-op (dmdtIdentityHops == 0) and the source stays rejected as
    // ViaCallResult, as before. Bounded chase limit caps compile-time.
    unsigned dmdtIdentityHops = 0;
    mlir::Value srcRoot =
        stripIdentityForwardingCalls(srcPtr, *symTable, dmdtIdentityHops);
    if (dmdtIdentityHops) {
      ++NumDMDTSourceIdentityCallWalked;
      // Per-site analysis record so the evaluate-only harvest can count the
      // identity-call fraction of the ViaCallResult bucket independently of
      // build drift (loc-only; does not pollute the applied/reject tallies).
      cir::emitOptimizationRemarkAnalysis(
          moveCall, "cir-dead-moved-from-dtor",
          "dead-moved-from-dtor: move source chased through "
          "identity/forwarding "
          "call (std::move/forward/addressof/...)");
    }

    // The source pointer must ultimately point to a known local object so we
    // can enumerate all of its uses. We accept these shapes of source:
    //
    //   (a) Direct alloca:                %src = cir.alloca ...
    //   (b) Member-field of an alloca:    %src = cir.get_member %a[idx] ...
    //   (c) Cast of an alloca:            %src = cir.cast %a ...
    //   (d) Identity/forwarding call:     %src = cir.call @std::move(%a) ...
    //       (re-rooted onto %a above via stripIdentityForwardingCalls).
    //
    // Cases (b) and (c) are sound because cir.get_member and cir.cast are
    // pure pointer derivations with no side effects -- the SSA value still
    // identifies a stable subobject of a local stack region, and walking
    // srcRoot.getUses() still enumerates every use of *that exact pointer
    // value*.  Note: candidate destructors must use the same SSA value as
    // the move (so their record type matches), which limits the optimization
    // to patterns where codegen reused the same get_member/cast for both
    // the move and the dtor (or where the dtor is on the alloca itself with
    // no derivation -- not handled here, since the types wouldn't match).
    if (!findAllocaRoot(srcRoot)) {
      // Sub-classify the terminal that broke the alloca-root walk; the
      // ViaLoad terminal is further split by referent shape + PTA resolvability
      // classifySourceNotAlloca bumps the appropriate counters itself.
      // Classify on `srcRoot` so the identity/forwarding-call
      // re-rooting above is reflected in the reject bucket.
      DmdtSourceReject rej = classifySourceNotAlloca(srcRoot, ptaFor);
      cir::emitOptimizationRemarkMissed(moveCall, "cir-dead-moved-from-dtor",
                                        rej.reason, rej.message);
      continue;
    }

    auto moveFuncOp = moveCall.getDirectCallee(*symTable);
    if (!moveFuncOp) {
      ++NumDMDTRejectedMoveCallShape;
      cir::emitOptimizationRemarkMissed(
          moveCall, "cir-dead-moved-from-dtor",
          cir::OptRejectReason::DmdtMoveCallShape,
          "dead-moved-from-dtor: rejected: move callee could not be resolved");
      continue;
    }

    auto enclosingFunc = moveCall->getParentOfType<cir::FuncOp>();
    if (!enclosingFunc) {
      ++NumDMDTRejectedMoveCallShape;
      cir::emitOptimizationRemarkMissed(
          moveCall, "cir-dead-moved-from-dtor",
          cir::OptRejectReason::DmdtMoveNotInFunc,
          "dead-moved-from-dtor: rejected: move is not enclosed by a "
          "cir.func");
      continue;
    }

    // Classify all uses of the source pointer.
    // Uses BEFORE the move are allowed (the object is still valid).
    // Uses AFTER the move (other than destructors and lifetime markers)
    // are unexpected and block the optimization.
    llvm::SmallVector<cir::CallOp> candidateDtors;
    bool hasUnexpectedUse = false;

    for (auto &use : srcRoot.getUses()) {
      auto *user = use.getOwner();

      // Skip lifetime markers -- they're metadata.
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;

      // Skip the move call itself.
      if (user == moveCall.getOperation() || user == moveSite)
        continue;

      // A cir.obj.init or cir.obj.destroy names the object only to say what
      // its body does; the calls in the body are the uses classified here.
      if (mlir::isa<cir::ObjInitOp, cir::ObjDestroyOp>(user))
        continue;

      // Handle both cir.call and cir.try_call uniformly.
      bool isCallLike = mlir::isa<cir::CallOp, cir::TryCallOp>(user);
      if (!isCallLike) {
        // Non-call-like use (load, store, get_member, cast, ...). Accept it
        // only if it (and any derived pointers it produces) cannot let
        // post-move code observe moved-from state. The shared helper
        // requires:
        //   (a) the use is non-escaping (consumes the pointer as an
        //       address, not as a value being captured elsewhere),
        //   (b) it strictly precedes the move, and
        //   (c) for derived-pointer producers (get_member/cast), all
        //       transitive uses of the derived pointer satisfy (a)-(c) too.
        // To reuse the helper uniformly, wrap `user`'s OpOperand in a
        // single-element check by checking it directly.
        if (!isNonEscapingPointerUse(use) ||
            !effectivelyPrecedes(user, moveSite)) {
          ++NumDMDTRejectedNonCallUse;
          cir::emitOptimizationRemarkMissed(
              moveCall, "cir-dead-moved-from-dtor",
              cir::OptRejectReason::DmdtNonCallUse,
              "dead-moved-from-dtor: rejected: source has non-call-like use "
              "(e.g. load, store, cast)");
          hasUnexpectedUse = true;
          break;
        }
        if (mlir::isa<cir::GetMemberOp, cir::CastOp, cir::BaseClassAddrOp>(
                user)) {
          llvm::SmallPtrSet<mlir::Value, 4> seen;
          if (user->getNumResults() != 1 ||
              !allUsesSafeBeforeMove(user->getResult(0), moveSite, seen,
                                     /*depth=*/0)) {
            ++NumDMDTRejectedNonCallUse;
            cir::emitOptimizationRemarkMissed(
                moveCall, "cir-dead-moved-from-dtor",
                cir::OptRejectReason::DmdtDerivedUseAfterMove,
                "dead-moved-from-dtor: rejected: source has non-call-like "
                "derived-pointer use whose subsequent uses extend past the "
                "move");
            hasUnexpectedUse = true;
            break;
          }
        }
        continue;
      }

      // Is it a constructor? A constructor that runs BEFORE the move built
      // the object being moved from, and is harmless. One that runs AFTER it
      // re-establishes a live object at the same address (placement new, an
      // explicit re-init), and the destructor that follows belongs to *that*
      // object -- eliding it leaks whatever the new object owns. Nothing in
      // the IR distinguishes the two, so require the ordering explicitly, the
      // same way every other use category below is checked.
      if (isAnyConstructor(user, *symTable)) {
        if (effectivelyPrecedes(cir::objectSite(user), moveSite))
          continue;
        ++NumDMDTRejectedCtorAfterMove;
        cir::emitOptimizationRemarkMissed(
            moveCall, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtCtorAfterMove,
            "dead-moved-from-dtor: rejected: source is constructed again "
            "after the move, re-establishing a live object");
        hasUnexpectedUse = true;
        break;
      }

      // Is it a destructor for the same record type? A cir.obj.destroy names
      // its destructor.
      auto destroy = mlir::dyn_cast<cir::ObjDestroyOp>(user->getParentOp());
      if (destroy ? destroy.getDtor().has_value()
                  : isAnyDestructor(user, *symTable)) {
        auto dtorFuncOp =
            destroy ? symTable->lookup<cir::FuncOp>(*destroy.getDtor())
                    : getCalleeFunc(user, *symTable);
        if (dtorFuncOp && isSameRecordType(moveFuncOp, dtorFuncOp)) {
          // Verify first operand is the (re-rooted) source.
          mlir::Value firstArg;
          if (auto c = mlir::dyn_cast<cir::CallOp>(user))
            firstArg = c->getNumOperands() >= 1 ? c->getOperand(0) : nullptr;
          else if (auto tc = mlir::dyn_cast<cir::TryCallOp>(user))
            firstArg = tc->getNumOperands() >= 1 ? tc->getOperand(0) : nullptr;

          if (firstArg == srcRoot) {
            // Only cir.call dtors can be erased (TryCallOp is a terminator).
            if (auto dtorCall = mlir::dyn_cast<cir::CallOp>(user))
              candidateDtors.push_back(dtorCall);
            continue;
          }
        }
      }

      // The identity/forwarding call
      // (std::move/forward/addressof/...) that produced the ORIGINAL move
      // source, now seen as a use of the re-rooted `srcRoot`. It is an allowed
      // pre-move use only if (a) it strictly precedes the move and (b) its
      // result (the forwarded rvalue-ref/pointer) never escapes past the move
      // -- i.e. every use of that result is the move ctor itself or strictly
      // precedes it. Otherwise post-move code could observe the moved-from
      // object through the forwarded reference (unsound). Guarded so the common
      // dmdtIdentityHops == 0 case (no such call use) is byte-identical to the
      // pre-2C behavior.
      if (dmdtIdentityHops && identityForwardArgIndex(user, *symTable) ==
                                  static_cast<int>(use.getOperandNumber())) {
        bool safe = user->getNumResults() == 1 &&
                    effectivelyPrecedes(cir::objectSite(user), moveSite);
        if (safe) {
          for (auto &ru : user->getResult(0).getUses()) {
            mlir::Operation *rowner = ru.getOwner();
            if (rowner == moveCall.getOperation())
              continue;
            if (!effectivelyPrecedes(cir::objectSite(rowner), moveSite)) {
              safe = false;
              break;
            }
          }
        }
        if (!safe) {
          ++NumDMDTRejectedUseAfterMove;
          cir::emitOptimizationRemarkMissed(
              moveCall, "cir-dead-moved-from-dtor",
              cir::OptRejectReason::DmdtUseAfterMove,
              "dead-moved-from-dtor: rejected: forwarded move source "
              "(std::move/forward/...) result may be observed after the move");
          hasUnexpectedUse = true;
          break;
        }
        continue;
      }

      // This is a non-ctor, non-dtor use. Check if it comes BEFORE
      // the move constructor. Uses before the move are safe -- the
      // object is still in a valid state. Only uses AFTER the move
      // (other than dtors) are problematic because they observe the
      // moved-from state.
      if (!effectivelyPrecedes(cir::objectSite(user), moveSite)) {
        // The use does not come strictly before the move. It could be
        // after the move, or in an unrelated branch. Conservatively
        // treat it as an unexpected use.
        ++NumDMDTRejectedUseAfterMove;
        cir::emitOptimizationRemarkMissed(
            moveCall, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtUseAfterMove,
            "dead-moved-from-dtor: rejected: source has non-ctor/non-dtor "
            "use that does not strictly precede the move (use-after-move "
            "suspected)");
        hasUnexpectedUse = true;
        break;
      }
      // Use is before the move -- safe, continue checking other uses.
    }

    if (hasUnexpectedUse)
      continue;
    if (ClDmdtRejectEscaped && !candidateDtors.empty()) {
      PointsToAnalysis &pta = ptaFor(moveCall.getOperation());
      if (pta.didBailOut() || !pta.hasEvidenceFor(srcRoot) ||
          pta.escaped(srcRoot)) {
        ++NumDMDTRejectedSourceEscaped;
        cir::emitOptimizationRemarkMissed(
            moveCall, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtSourceEscaped,
            "dead-moved-from-dtor: rejected: the source's address may have "
            "escaped before the move");
        continue;
      }
    }
    if (candidateDtors.empty()) {
      ++NumDMDTRejectedNoMatchingDtor;
      cir::emitOptimizationRemarkMissed(
          moveCall, "cir-dead-moved-from-dtor",
          cir::OptRejectReason::DmdtNoMatchingDtor,
          "dead-moved-from-dtor: rejected: no matching destructor of the "
          "source found");
      continue;
    }

    // Filter the candidate destructors to those that the move effectively
    // dominates. In structured CIR, this means the move must unconditionally
    // execute before the destructor on every path that reaches the dtor.
    // Dtors that the move does NOT dominate are typically on early-exit
    // paths (e.g. an `if (cond) { dtor(src); return; }` block reached
    // before the move would have executed) — those dtors are correct as-is
    // and must be left alone, since their source isn't in a moved-from
    // state when they run.
    //
    // Crucially, the presence of an un-dominated dtor does NOT block
    // elimination of the other (dominated) dtors: each dtor is independent.
    mlir::DominanceInfo &dom = getDom(enclosingFunc);
    llvm::SmallVector<cir::CallOp> dominatedDtors;
    bool sawUndominated = false;
    bool sawCleanupPromotion = false;
    bool sawCleanupRegion = false;
    for (auto dtor : candidateDtors) {
      // P0 safety: a dtor in a cleanup region runs only on the unwind path,
      // and that path can be entered from a throwing op that precedes the
      // move -- the move-ctor is itself a `cir.call exception` inside the
      // enclosing cir.cleanup.scope body. On that path the source was never
      // moved from, so its dtor must run. This is the intra-procedural mirror
      // of the same check on the IPA path below.
      //
      // Until 22.x introduced cir.cleanup.scope this was covered implicitly:
      // effectivelyDominates refused to promote across a cir.try, so a dtor
      // under a synthetic-cleanup try was never reachable here. Promotion
      // across a cleanup.scope *body* is legitimate (it is the normal path),
      // so the guard now has to be explicit.
      if (isInCleanupRegion(cir::objectSite(dtor), moveSite)) {
        ++NumDMDTRejectedCleanupRegion;
        sawCleanupRegion = true;
        cir::emitOptimizationRemarkMissed(
            dtor, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtCleanupRegion,
            "dead-moved-from-dtor: rejected: destructor is in a cleanup "
            "region reachable before the move (cleanup-region safety)");
        continue;
      }
      if (effectivelyDominates(moveSite, cir::objectSite(dtor), dom,
                               &sawCleanupPromotion)) {
        dominatedDtors.push_back(dtor);
      } else {
        sawUndominated = true;
      }
    }

    if (dominatedDtors.empty() && sawCleanupRegion)
      continue; // already reported under the cleanup-region bucket.
    if (dominatedDtors.empty()) {
      // Attribute the rejection to the cleanup-region rule when that is what
      // stopped the walk, so the cost of that gate is visible in the census
      // rather than hidden inside the generic not-dominated bucket.
      if (sawCleanupPromotion) {
        ++NumDMDTRejectedCleanupPromotion;
        cir::emitOptimizationRemarkMissed(
            moveCall, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtCleanupPromotion,
            "dead-moved-from-dtor: rejected: move runs only on the unwind "
            "path (cir.scope cleanup region), so it cannot be promoted past "
            "its scope to dominate a normal-path destructor");
        continue;
      }
      ++NumDMDTRejectedNotDominated;
      cir::emitOptimizationRemarkMissed(
          moveCall, "cir-dead-moved-from-dtor",
          cir::OptRejectReason::DmdtNotDominated,
          "dead-moved-from-dtor: rejected: move does not effectively "
          "dominate any candidate destructor (move may be conditional, or "
          "all destructors may be on early-exit paths)");
      continue;
    }
    if (sawUndominated) {
      cir::emitOptimizationRemarkAnalysis(
          moveCall, "cir-dead-moved-from-dtor",
          "dead-moved-from-dtor: partial: some candidate destructors are "
          "on early-exit paths and were skipped; eliminating only the "
          "dominated ones");
    }

    // Soundness gate. Everything above establishes that the
    // destructor runs on a moved-from object; none of it establishes that
    // running it is unnecessary. Prove that separately, from the move ctor's
    // and the destructor's own bodies, or leave the destructor alone.
    //
    // Each candidate dtor is checked against the dtor function it actually
    // calls: they all match the move's record type (isSameRecordType above),
    // so in practice this is one proof, memoized.
    llvm::SmallVector<cir::CallOp> provenDtors;
    MovedFromProof worstProof = MovedFromProof::NoOp;
    for (auto dtor : dominatedDtors) {
      cir::FuncOp dtorFuncOp = getCalleeFunc(dtor.getOperation(), *symTable);
      MovedFromProof proof = provenNoOpAfterMove(moveFuncOp, dtorFuncOp);
      if (proof == MovedFromProof::NoOp) {
        provenDtors.push_back(dtor);
        continue;
      }
      // MoveCtorNotVisible is the more specific diagnosis; prefer reporting it.
      if (proof == MovedFromProof::MoveCtorNotVisible)
        worstProof = MovedFromProof::MoveCtorNotVisible;
      else if (worstProof == MovedFromProof::NoOp)
        worstProof = MovedFromProof::NotProven;
    }
    if (provenDtors.empty()) {
      if (worstProof == MovedFromProof::MoveCtorNotVisible) {
        ++NumDMDTRejectedMoveCtorNotVisible;
        cir::emitOptimizationRemarkMissed(
            moveCall, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtMoveCtorNotVisible,
            "dead-moved-from-dtor: rejected: the move constructor has no body "
            "in this translation unit, so the moved-from state -- and whether "
            "destroying it is a no-op -- is unknowable");
      } else {
        ++NumDMDTRejectedDtorNotProvenNoOp;
        cir::emitOptimizationRemarkMissed(
            moveCall, "cir-dead-moved-from-dtor",
            cir::OptRejectReason::DmdtMovedFromDtorNotProvenNoOp,
            "dead-moved-from-dtor: rejected: could not prove that destroying "
            "the moved-from source has no effect");
      }
      continue;
    }
    dominatedDtors = std::move(provenDtors);

    // Per-candidate applied counter: this move-ctor
    // candidate reached the elimination stage with at least one dominated
    // dtor. Combined with the reject buckets above this gives, per candidate,
    // exactly one of {MoveCallShape, one of the source-not-alloca sub-reasons,
    // NonCallUse, UseAfterMove, NoMatchingDtor, CleanupRegion,
    // CleanupPromotion, NotDominated, Applied}. NumDMDTRemoved below stays a
    // per-dtor transform tally (a candidate can drop several dtors).
    ++NumDMDTApplied;

    // Safe to eliminate the dominated dtors. Each one is on a path where
    // the move definitely executed first.
    for (auto dtor : dominatedDtors) {
      if (dtorsAlreadyClaimed.insert(cir::objectSite(dtor)).second) {
        ++NumDMDTRemoved;
        dtorsToErase.push_back(cir::objectSite(dtor));
        cir::emitOptimizationRemark(dtor, "cir-dead-moved-from-dtor",
                                    "eliminated dead moved-from destructor");
      }
    }
  }

  // Erase collected destructors. This is the only IR-mutating step of the
  // intra-procedural dead-moved-from-dtor path; evaluate-only
  // (-fclangir-opt-evaluate-only) skips it so the IR is left byte-identical
  // while the NumDMDTApplied/NumDMDTRemoved counters and applied remarks above
  // still report what would have fired.
  if (!evaluateOnly)
    for (auto dtor : dtorsToErase)
      dtor->erase();
}

//===----------------------------------------------------------------------===//
// Interprocedural analysis (IPA) for dead-moved-from-dtor.
//
// V1 algorithm:
//
//   isParamAlwaysMoved(func, paramIdx):
//     Look at the block argument %arg = func.entry.getArgument(paramIdx).
//     Walk all uses of %arg through the indirect-arg alloca pattern that
//     CIR uses for pass-by-value parameters:
//
//        %slot = cir.alloca ...
//        cir.store %arg, %slot
//        ... uses of %slot ...
//
//     The "true" parameter pointer for our analysis is the alloca slot
//     (because all later uses go through %slot). We classify uses of %slot:
//       - move-ctor with %slot as source operand 1: candidate "consume" use
//       - dtor of %slot: harmless (it would no-op after move)
//       - lifetime markers: ignored
//       - non-escaping pointer use STRICTLY BEFORE the candidate move:
//         allowed (object is still valid)
//       - any other use: REJECT (param escapes / not always moved)
//
//     Then verify the candidate move effectively dominates any potential
//     exit path. We reuse `effectivelyDominates(moveOp, returnOp, dom)`
//     for each cir.return / cir.yield-to-function in the function. If the
//     move dominates EVERY exit, the parameter is "always moved".
//
//   At the caller: when iterating over a srcPtr's uses (or as an extra
//   pass over all calls in the function), if a call passes the local
//   alloca to callee param `i` and the callee's summary says
//   alwaysMovedParams[i], then treat the call site as the move site for
//   the dtor-elimination pass: find dtors that the call effectively
//   dominates and elide them.
//
// V2 (implemented here):
//   - Transitive callee summaries: callee forwards the param to another
//     callee whose summary says alwaysMovedParams[idx]=true. Recursion
//     guard via dtorAnalyzingFuncs (mutual recursion conservatively
//     rejected). See isTransitiveMovingCall in isParamAlwaysMoved.
//
// V3+ TODO:
//   - Multi-block control-flow merge: if every successor of a branch
//     eventually moves the param, accept it.
//   - Sub-object moves: param's field is moved (currently we only accept
//     the param-as-source pattern; field moves would require tracking
//     get_member chains).
//===----------------------------------------------------------------------===//

// Find all "exit" operations in a function body. These are cir.return ops
// (function exits) and any cir.unreachable terminators. Yield ops to
// regions inside the function body (cir.scope etc.) are NOT exits.
static void collectFuncExits(cir::FuncOp func,
                             llvm::SmallVectorImpl<mlir::Operation *> &out) {
  func.walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::ReturnOp>(op)) {
      // A cir.return at any nesting level inside the func is a function
      // exit (CIR allows early returns nested inside scopes).
      out.push_back(op);
    }
  });
}

// V2 abstract interpretation: walk a region and propagate a small
// abstract state forward through structured CIR.
//
//   reachable: is fall-through to this point dynamically possible?
//   moved:    are we guaranteed past at least one move on every path?
//
// At each cir.return we record the (reachable, moved) pair so the caller
// can decide whether the exit is "covered". Unreachable cir.returns are
// just dead code and don't constrain coverage at all.
//
// Soundness rules:
//   - cir.scope: body executes once, fall-through propagates.
//   - cir.if: join then/else fall-through; if else missing the else path
//     is the input state.
//   - cir.switch: join the fall-through of every case region that can
//     leave the switch via cir.break / cir.yield. If no case can fall
//     through, the post-switch state is unreachable.
//   - Loops / cir.try / unrecognized region ops: recurse so inner
//     cir.returns get analyzed, but conservatively report fall-through
//     as the input state (we cannot prove the body executed).
struct MovedState {
  bool reachable;
  bool moved;
  static MovedState unreachable() { return {false, true}; }
  // Join two abstract states meeting at the same program point.
  // reachable: ANY path reaches => reachable.
  // moved:     ALL reaching paths are moved.
  static MovedState join(MovedState a, MovedState b) {
    if (!a.reachable)
      return b;
    if (!b.reachable)
      return a;
    return {true, a.moved && b.moved};
  }
};

struct MovedExitInfo {
  bool reachable = false;
  bool moved = true; // joined over all reaching paths
};

static MovedState propagateMovedRegion(
    mlir::Region &region,
    const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet,
    MovedState entryState,
    llvm::DenseMap<mlir::Operation *, MovedExitInfo> &exitInfo);

static MovedState propagateMovedBlock(
    mlir::Block &block, const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet,
    MovedState entryState,
    llvm::DenseMap<mlir::Operation *, MovedExitInfo> &exitInfo) {
  MovedState s = entryState;
  for (mlir::Operation &op : block) {
    if (!s.reachable)
      return s;

    // Move site: mark moved, continue.
    if (moveSet.contains(&op)) {
      s.moved = true;
      continue;
    }

    // cir.return: record exit state, stop propagating.
    if (mlir::isa<cir::ReturnOp>(&op)) {
      auto &info = exitInfo[&op];
      if (!info.reachable) {
        info.reachable = true;
        info.moved = s.moved;
      } else {
        info.moved = info.moved && s.moved;
      }
      return MovedState::unreachable();
    }

    // cir.unreachable / cir.break / cir.continue: terminate this path
    // without falling through.
    if (mlir::isa<cir::UnreachableOp, cir::BreakOp, cir::ContinueOp>(&op))
      return MovedState::unreachable();

    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(&op)) {
      s = propagateMovedRegion(scope.getScopeRegion(), moveSet, s, exitInfo);
      continue;
    }

    if (auto ifOp = mlir::dyn_cast<cir::IfOp>(&op)) {
      MovedState thenOut =
          propagateMovedRegion(ifOp.getThenRegion(), moveSet, s, exitInfo);
      MovedState elseOut = s; // missing-else path is identity
      if (!ifOp.getElseRegion().empty())
        elseOut =
            propagateMovedRegion(ifOp.getElseRegion(), moveSet, s, exitInfo);
      s = MovedState::join(thenOut, elseOut);
      continue;
    }

    if (auto sw = mlir::dyn_cast<cir::SwitchOp>(&op)) {
      // Walk each case region; collect fall-through outputs from cases
      // that can leave the switch via cir.yield or cir.break.
      MovedState joined = MovedState::unreachable();
      bool hasDefault = false;
      for (mlir::Region &caseReg : sw->getRegions()) {
        for (mlir::Operation &innerOp : caseReg.getOps()) {
          auto caseOp = mlir::dyn_cast<cir::CaseOp>(&innerOp);
          if (!caseOp || caseOp.getCaseRegion().empty())
            continue;
          if (caseOp.getKind() == cir::CaseOpKind::Default)
            hasDefault = true;
          MovedState caseOut = propagateMovedRegion(caseOp.getCaseRegion(),
                                                    moveSet, s, exitInfo);
          // C-style switches don't use case-region fall-through directly:
          // both cir.yield (implicit fall-through to next case) and
          // cir.break (exit switch -> after switch) leave control AT
          // SOMEWHERE outside the case body. The conservative join is to
          // treat any case body that doesn't end in a non-fall-through
          // terminator (cir.return / cir.unreachable / cir.continue) as
          // contributing to the post-switch state.
          if (caseOp.getCaseRegion().hasOneBlock()) {
            mlir::Operation *term =
                caseOp.getCaseRegion().front().getTerminator();
            if (term &&
                !mlir::isa<cir::ReturnOp, cir::UnreachableOp, cir::ContinueOp>(
                    term)) {
              joined = MovedState::join(joined, caseOut);
            }
          }
        }
      }
      // If there's no default case, an unmatched switch value falls
      // through to post-switch with the input state (no case body ran).
      // Joining the input state ensures we don't wrongly conclude that
      // every path through the switch executed a move.
      if (!hasDefault)
        joined = MovedState::join(joined, s);
      s = joined;
      continue;
    }

    // Region-bearing op we don't model precisely (loops, try, ...).
    // Recurse into inner regions with a conservative entry state so
    // cir.returns inside them get visited; but propagate fall-through as
    // the input state (can't prove the body executed).
    if (op.getNumRegions() > 0) {
      for (mlir::Region &r : op.getRegions())
        (void)propagateMovedRegion(r, moveSet, s, exitInfo);
      continue;
    }
  }
  return s;
}

static MovedState propagateMovedRegion(
    mlir::Region &region,
    const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet,
    MovedState entryState,
    llvm::DenseMap<mlir::Operation *, MovedExitInfo> &exitInfo) {
  if (region.empty())
    return entryState;
  // Single-block path is the common CIR shape we model precisely.
  MovedState out =
      propagateMovedBlock(region.front(), moveSet, entryState, exitInfo);
  if (region.getBlocks().size() > 1) {
    // Conservatively visit additional blocks; we don't model the inter-
    // block CFG here, so any cir.returns inside are pessimistically
    // treated as reachable from a not-moved entry.
    MovedState pess = {true, false};
    for (mlir::Block &b : llvm::drop_begin(region.getBlocks()))
      (void)propagateMovedBlock(b, moveSet, pess, exitInfo);
    // Region fall-through is unknown; report unreachable so caller's
    // join clamps conservatively (any post-region cir.return without
    // an alternative dominator will fail the dominance fallback too).
    return MovedState::unreachable();
  }
  return out;
}

// Look up the underlying alloca slot for a function's pass-by-value
// parameter at `paramIdx`. CIR materializes such parameters as:
//
//   %slot = cir.alloca ...
//   cir.store %argN, %slot
//
// or, if the parameter is already passed indirectly (the common case for
// non-trivially-copyable types), the parameter IS the pointer to the
// slot (i.e. the block argument is itself the address).
//
// Returns the alloca op (the slot) or nullptr if we can't find it.
static cir::AllocaOp findParamSlot(cir::FuncOp func, unsigned paramIdx) {
  auto &body = func.getBody();
  if (body.empty())
    return {};
  auto &entry = body.front();
  if (paramIdx >= entry.getNumArguments())
    return {};
  mlir::Value param = entry.getArgument(paramIdx);

  // Case A: param is already a pointer (indirect arg). Find a load+store
  // that materializes it into a local alloca: `cir.store %param, %slot`.
  auto paramTy = param.getType();
  if (mlir::isa<cir::PointerType>(paramTy)) {
    // Find the unique alloca that the param is stored into immediately.
    cir::AllocaOp slot;
    for (auto *user : param.getUsers()) {
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getValue() == param) {
          if (auto a = store.getAddr().getDefiningOp<cir::AllocaOp>()) {
            if (slot) // multiple matches — bail.
              return {};
            slot = a;
          }
        }
      }
    }
    return slot;
  }

  // Case B: param is a value type — find its materialization alloca.
  for (auto *user : param.getUsers()) {
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getValue() == param)
        return store.getAddr().getDefiningOp<cir::AllocaOp>();
    }
  }
  return {};
}

//===----------------------------------------------------------------------===//
// Moved-from-state soundness proof.
//
// See the block comment on MovedFromProof in DeadMovedFromDtor.h for the shape
// this recognizes and why it is deliberately narrow. Everything below is a
// one-directional prover: it answers "yes, provably a no-op" or "don't know",
// and "don't know" always means the destructor stays.
//===----------------------------------------------------------------------===//

namespace {
// A member of the object, named by the subobject that holds it (its record
// type and its byte offset in the object) and by its index in that record. The
// index alone is ambiguous: a derived record and each of its bases number
// their members independently, and a base can occur at several offsets.
using MemberKey = std::tuple<mlir::Type, uint64_t, uint64_t>;

// What a move constructor leaves behind in its SOURCE object.
struct ClearedSourceState {
  // Members the move ctor unconditionally stores a null/zero constant into.
  // Destroying such a member is a no-op iff the destructor's use of it is
  // guarded by a null test.
  llvm::SmallDenseSet<MemberKey, 4> nulledMembers;
  // Members the move ctor move-constructs out of, mapped to the move ctor it
  // used. The member's own moved-from state is then proven recursively.
  llvm::SmallDenseMap<MemberKey, mlir::Operation *, 4> movedMembers;
  // Set when the source object escapes the move ctor in a way we cannot model
  // (it could be written back through an alias), which invalidates everything
  // above.
  bool sourceEscapes = false;
};
} // namespace

// Bound on how deep the destructor-body walk and the member recursion go.
static constexpr unsigned kMovedFromProofDepthLimit = 8;

static bool isDtorFunc(cir::FuncOp func) {
  auto sm = func.getCxxSpecialMember();
  return sm && mlir::isa<cir::CXXDtorAttr>(*sm);
}

static bool isMoveCtorFunc(cir::FuncOp func) {
  auto sm = func.getCxxSpecialMember();
  if (!sm)
    return false;
  auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*sm);
  return ctor && ctor.getCtorKind() == cir::CtorKind::Move;
}

// Do these two cxx_special_member attributes describe the same special member
// of the same record, ignoring which structor variant each one is? Whole-
// attribute equality will not do: `#cir.cxx_ctor` / `#cir.cxx_dtor` carry the
// variant explicitly (`complete` on C1/D1, `base` on C2/D2), which is the very
// thing that differs across the forwarder hop below.
static bool sameSpecialMemberModuloVariant(mlir::Attribute self,
                                           mlir::Attribute next) {
  if (auto selfCtor = mlir::dyn_cast<cir::CXXCtorAttr>(self)) {
    auto nextCtor = mlir::dyn_cast<cir::CXXCtorAttr>(next);
    return nextCtor && selfCtor.getType() == nextCtor.getType() &&
           selfCtor.getCtorKind() == nextCtor.getCtorKind();
  }
  if (auto selfDtor = mlir::dyn_cast<cir::CXXDtorAttr>(self)) {
    auto nextDtor = mlir::dyn_cast<cir::CXXDtorAttr>(next);
    return nextDtor && selfDtor.getType() == nextDtor.getType();
  }
  return false;
}

// Itanium emits the complete-object special members (C1/D1) as thin
// forwarders to the base-object ones (C2/D2), which hold the actual member
// initialization / teardown. Any body analysis has to make that hop or it sees
// nothing but a single opaque call. Recognize the forwarder shape
// conservatively: the body is allocas / parameter shuffling plus exactly one
// call, and that call goes to a function carrying the same
// cxx_special_member attribute (same kind, same record type) in a different
// structor variant.
static cir::FuncOp resolveSpecialMemberBody(cir::FuncOp func,
                                            mlir::SymbolTable &symTable) {
  for (unsigned hop = 0; hop < 4; ++hop) {
    if (func.isDeclaration() || func.getBody().empty())
      return func;

    cir::FuncOp callee;
    unsigned numCalls = 0;
    bool sawOther = false;
    func.getBody().walk([&](mlir::Operation *op) {
      auto load = mlir::dyn_cast<cir::LoadOp>(op);
      auto store = mlir::dyn_cast<cir::StoreOp>(op);
      if ((load && (load.getIsVolatile() || load.getMemOrder())) ||
          (store && (store.getIsVolatile() || store.getMemOrder()))) {
        sawOther = true;
        return;
      }
      if (mlir::isa<cir::AllocaOp, cir::StoreOp, cir::LoadOp, cir::CastOp,
                    cir::ConstantOp, cir::GetMemberOp, cir::BaseClassAddrOp,
                    cir::ReturnOp>(op))
        return;
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        ++numCalls;
        callee = getCalleeFunc(call, symTable);
        return;
      }
      sawOther = true;
    });
    if (sawOther || numCalls != 1 || !callee || callee == func)
      return func;

    auto self = func.getCxxSpecialMember();
    auto next = callee.getCxxSpecialMember();
    if (!self || !next || !sameSpecialMemberModuloVariant(*self, *next))
      return func;
    func = callee;
  }
  return func;
}

namespace {
// The subobject a pointer into the object points to: its record type and its
// byte offset in the object.
struct SubobjectRef {
  mlir::Type record;
  uint64_t offset;
};
} // namespace

// Pointers into the object, each with the subobject it points to. The
// subobject is unknown after a cast to a type other than the record's own.
using ObjectPointers =
    llvm::SmallDenseMap<mlir::Value, std::optional<SubobjectRef>, 8>;

static std::optional<SubobjectRef> recordAtOffset(mlir::Value ptr,
                                                  uint64_t offset) {
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(ptr.getType());
  if (!ptrTy || !mlir::isa<cir::RecordType>(ptrTy.getPointee()))
    return std::nullopt;
  return SubobjectRef{ptrTy.getPointee(), offset};
}

// The SSA values denoting "the object at parameter `paramIdx`" inside `func`:
// every load from the parameter's slot, plus casts and base-class addresses of
// those. Returns false if the slot cannot be identified at all.
static bool collectParamPointerValues(cir::FuncOp func, unsigned paramIdx,
                                      ObjectPointers &out) {
  cir::AllocaOp slot = findParamSlot(func, paramIdx);
  if (!slot)
    return false;
  llvm::SmallVector<mlir::Value, 4> worklist;
  for (auto *user : slot.getResult().getUsers()) {
    auto load = mlir::dyn_cast<cir::LoadOp>(user);
    if (!load || (load.getIsVolatile() || load.getMemOrder()))
      continue;
    mlir::Value v = load.getResult();
    if (out.try_emplace(v, recordAtOffset(v, 0)).second)
      worklist.push_back(v);
  }
  while (!worklist.empty()) {
    mlir::Value v = worklist.pop_back_val();
    std::optional<SubobjectRef> ref = out.lookup(v);
    for (auto *user : v.getUsers()) {
      if (!mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(user) ||
          user->getNumResults() != 1)
        continue;
      mlir::Value result = user->getResult(0);
      std::optional<SubobjectRef> resultRef;
      if (ref) {
        if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(user)) {
          resultRef = recordAtOffset(
              result, ref->offset + base.getOffset().getZExtValue());
        } else if (auto same = recordAtOffset(result, ref->offset);
                   same && same->record == ref->record) {
          resultRef = same;
        }
      }
      if (out.try_emplace(result, resultRef).second)
        worklist.push_back(result);
    }
  }
  return !out.empty();
}

// The member `gm` addresses, if its base is one of `ptrs` with a known
// subobject. Members of a union share storage, so none of them is named.
static std::optional<MemberKey> memberKeyOf(cir::GetMemberOp gm,
                                            const ObjectPointers &ptrs) {
  auto it = ptrs.find(gm.getAddr());
  if (it == ptrs.end() || !it->second)
    return std::nullopt;
  auto record = mlir::cast<cir::RecordType>(it->second->record);
  if (record.isUnion())
    return std::nullopt;
  return MemberKey{it->second->record, it->second->offset, gm.getIndex()};
}

// A constant that is a null pointer or an all-zero integer -- the two shapes a
// "cleared" scalar member takes.
static bool isZeroConstant(mlir::Value v) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return false;
  if (cst.isNullPtr())
    return true;
  if (auto intAttr = mlir::dyn_cast<cir::IntAttr>(cst.getValue()))
    return intAttr.getValue().isZero();
  return false;
}

// True iff `op` executes on every normal return from the function: it sits
// directly in the function's entry block, not inside any nested region, and no
// operation before it holds a nested return or goto that can leave first.
static bool runsOnEveryReturn(mlir::Operation *op, cir::FuncOp func) {
  mlir::Block &entry = func.getBody().front();
  if (op->getBlock() != &entry)
    return false;
  for (mlir::Operation &prev : entry) {
    if (&prev == op)
      return true;
    mlir::WalkResult exits = prev.walk([](mlir::Operation *inner) {
      return mlir::isa<cir::ReturnOp, cir::GotoOp>(inner)
                 ? mlir::WalkResult::interrupt()
                 : mlir::WalkResult::advance();
    });
    if (exits.wasInterrupted())
      return false;
  }
  return false;
}

// Step 2 of the proof: what does `moveCtor` leave in its source?
static ClearedSourceState computeClearedSourceState(cir::FuncOp moveCtor,
                                                    mlir::SymbolTable &symTable,
                                                    unsigned srcParamIdx) {
  ClearedSourceState state;
  ObjectPointers srcPtrs;
  if (!collectParamPointerValues(moveCtor, srcParamIdx, srcPtrs)) {
    state.sourceEscapes = true;
    return state;
  }

  // Per member: every store seen, and whether an unconditional zero store was
  // seen. A member is "nulled" only if every store to it is a zero store AND
  // at least one of them runs unconditionally.
  llvm::SmallDenseSet<MemberKey, 4> nonZeroStored;
  llvm::SmallDenseSet<MemberKey, 4> unconditionallyZeroed;
  llvm::SmallDenseSet<MemberKey, 4> unmodelled;

  for (auto &entry : srcPtrs) {
    mlir::Value srcPtr = entry.first;
    for (auto &use : srcPtr.getUses()) {
      mlir::Operation *user = use.getOwner();
      // Transparent casts are already in srcPtrs.
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(user))
        continue;
      // A store OF the source's address keeps it: code after the move can
      // give the source a live value again through the copy.
      auto gm = mlir::dyn_cast<cir::GetMemberOp>(user);
      if (!gm) {
        // The whole source object reached something we do not model; it could
        // be written back through an alias. Give up on the entire state.
        state.sourceEscapes = true;
        return state;
      }
      std::optional<MemberKey> key = memberKeyOf(gm, srcPtrs);
      if (!key) {
        // A member that cannot be named may share storage with one that can
        // (a union member, or a member reached through a cast). Anything but
        // a plain read of it makes the whole state unknown.
        for (mlir::Operation *memberUser : gm.getResult().getUsers()) {
          auto load = mlir::dyn_cast<cir::LoadOp>(memberUser);
          if (!load || (load.getIsVolatile() || load.getMemOrder())) {
            state.sourceEscapes = true;
            return state;
          }
        }
        continue;
      }
      for (auto &memberUse : gm.getResult().getUses()) {
        mlir::Operation *memberUser = memberUse.getOwner();
        if (auto load = mlir::dyn_cast<cir::LoadOp>(memberUser)) {
          if ((load.getIsVolatile() || load.getMemOrder()))
            unmodelled.insert(*key);
          continue;
        }
        if (auto store = mlir::dyn_cast<cir::StoreOp>(memberUser)) {
          if (store.getAddr() != gm.getResult() ||
              (store.getIsVolatile() || store.getMemOrder())) {
            unmodelled.insert(*key);
            continue;
          }
          if (!isZeroConstant(store.getValue())) {
            nonZeroStored.insert(*key);
            continue;
          }
          if (runsOnEveryReturn(store, moveCtor))
            unconditionallyZeroed.insert(*key);
          continue;
        }
        // The member's address passed as the SOURCE of a move ctor: this is
        // the member-wise move that a defaulted move ctor generates.
        if (auto call = mlir::dyn_cast<cir::CallOp>(memberUser)) {
          cir::FuncOp callee = getCalleeFunc(call, symTable);
          if (callee && isMoveCtorFunc(callee) &&
              memberUse.getOperandNumber() == 1 &&
              runsOnEveryReturn(call, moveCtor)) {
            state.movedMembers[*key] = callee.getOperation();
            continue;
          }
        }
        unmodelled.insert(*key);
      }
    }
  }

  for (const MemberKey &key : unconditionallyZeroed)
    if (!nonZeroStored.contains(key) && !unmodelled.contains(key))
      state.nulledMembers.insert(key);
  for (const MemberKey &key : unmodelled)
    state.movedMembers.erase(key);
  return state;
}

// Strip value-preserving casts so a member load can be recognized through the
// bitcast CIRGen inserts on the way to a null test.
static mlir::Value stripValueCasts(mlir::Value v) {
  for (unsigned i = 0; i < 4; ++i) {
    auto cast = v.getDefiningOp<cir::CastOp>();
    if (!cast)
      break;
    switch (cast.getKind()) {
    case cir::CastKind::bitcast:
    case cir::CastKind::address_space:
      v = cast.getSrc();
      continue;
    default:
      return v;
    }
  }
  return v;
}

// Recognize `load(get_member(this, i))` and return the member it reads.
static std::optional<MemberKey>
matchMemberLoad(mlir::Value v, const ObjectPointers &thisPtrs) {
  auto load = mlir::dyn_cast_if_present<cir::LoadOp>(
      stripValueCasts(v).getDefiningOp());
  if (!load || (load.getIsVolatile() || load.getMemOrder()))
    return std::nullopt;
  auto gm = load.getAddr().getDefiningOp<cir::GetMemberOp>();
  if (!gm)
    return std::nullopt;
  return memberKeyOf(gm, thisPtrs);
}

// Recognize a boolean condition that tests one of `this`'s members against
// null/zero. Returns (member, true if the condition is "member is
// NON-null"). CIRGen produces both `cir.cast ptr_to_bool` (from `if (p)`) and
// `cir.cmp ne/eq` (from `p != nullptr`, and from the implicit null check
// `delete p` emits).
static std::optional<std::pair<MemberKey, bool>>
matchMemberNullTest(mlir::Value cond, const ObjectPointers &thisPtrs,
                    unsigned depth = 0) {
  if (depth > 4)
    return std::nullopt;
  mlir::Operation *def = cond.getDefiningOp();
  if (!def)
    return std::nullopt;

  if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
    if (cast.getKind() != cir::CastKind::ptr_to_bool &&
        cast.getKind() != cir::CastKind::int_to_bool)
      return std::nullopt;
    if (auto key = matchMemberLoad(cast.getSrc(), thisPtrs))
      return std::make_pair(*key, /*testsNonNull=*/true);
    return std::nullopt;
  }

  if (auto cmp = mlir::dyn_cast<cir::CmpOp>(def)) {
    bool isNe = cmp.getKind() == cir::CmpOpKind::ne;
    if (!isNe && cmp.getKind() != cir::CmpOpKind::eq)
      return std::nullopt;
    mlir::Value other;
    if (isZeroConstant(stripValueCasts(cmp.getRhs())))
      other = cmp.getLhs();
    else if (isZeroConstant(stripValueCasts(cmp.getLhs())))
      other = cmp.getRhs();
    else
      return std::nullopt;
    if (auto key = matchMemberLoad(other, thisPtrs))
      return std::make_pair(*key, /*testsNonNull=*/isNe);
    return std::nullopt;
  }

  if (auto unary = mlir::dyn_cast<cir::UnaryOp>(def)) {
    if (unary.getKind() != cir::UnaryOpKind::Not)
      return std::nullopt;
    auto inner = matchMemberNullTest(unary.getInput(), thisPtrs, depth + 1);
    if (!inner)
      return std::nullopt;
    return std::make_pair(inner->first, !inner->second);
  }

  return std::nullopt;
}

// Does this store write only to storage that is dead the moment the
// destructor returns -- a local of the destructor itself, or a member of the
// object being destroyed? Such a store has no observable effect, so removing
// the whole destructor does not lose it.
static bool storeIsToDeadStorage(cir::StoreOp store, cir::FuncOp dtor,
                                 const ObjectPointers &thisPtrs) {
  mlir::Value addr = store.getAddr();
  for (unsigned i = 0; i < kMovedFromProofDepthLimit; ++i) {
    if (thisPtrs.contains(addr))
      return true;
    mlir::Operation *def = addr.getDefiningOp();
    if (!def)
      return false;
    if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(def))
      return alloca->getParentOfType<cir::FuncOp>() == dtor;
    if (mlir::isa<cir::GetMemberOp, cir::CastOp, cir::BaseClassAddrOp>(def)) {
      addr = def->getOperand(0);
      continue;
    }
    return false;
  }
  return false;
}

// Step 3 of the proof: is every operation in this destructor region provably
// without effect, given what the move ctor left in the source? Free function
// rather than a member because ClearedSourceState is TU-local; it calls back
// into the pass only for the member-type recursion.
static bool dtorRegionIsNoOp(DeadMovedFromDtorPass &pass,
                             mlir::SymbolTable &symTable, mlir::Region &region,
                             cir::FuncOp dtor,
                             const ClearedSourceState &cleared,
                             const ObjectPointers &thisPtrs, unsigned depth) {
  if (depth > kMovedFromProofDepthLimit)
    return false;
  // Multi-block regions mean unstructured control flow; the "this branch is
  // not taken" reasoning below does not hold there.
  if (!region.empty() && !region.hasOneBlock())
    return false;

  for (mlir::Block &block : region) {
    for (mlir::Operation &op : block) {
      // Pure address/value computation and terminators: no effect.
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::GetMemberOp,
                    cir::BaseClassAddrOp, cir::CmpOp, cir::UnaryOp, cir::BinOp,
                    cir::CastOp, cir::ReturnOp, cir::YieldOp,
                    cir::LifetimeStartOp, cir::LifetimeEndOp>(&op))
        continue;

      if (auto load = mlir::dyn_cast<cir::LoadOp>(&op)) {
        if ((load.getIsVolatile() || load.getMemOrder()))
          return false;
        continue;
      }

      if (auto store = mlir::dyn_cast<cir::StoreOp>(&op)) {
        if ((store.getIsVolatile() || store.getMemOrder()))
          return false;
        if (!storeIsToDeadStorage(store, dtor, thisPtrs))
          return false;
        continue;
      }

      // cir.scope executes its body unconditionally: recurse.
      if (auto scope = mlir::dyn_cast<cir::ScopeOp>(&op)) {
        if (!dtorRegionIsNoOp(pass, symTable, scope.getScopeRegion(), dtor,
                              cleared, thisPtrs, depth + 1))
          return false;
        continue;
      }

      // The load-bearing case: `if (member) <teardown>` where the move ctor
      // nulled `member`. The guarded branch provably does not execute, so we
      // only have to prove the OTHER branch is a no-op.
      if (auto ifOp = mlir::dyn_cast<cir::IfOp>(&op)) {
        auto test = matchMemberNullTest(ifOp.getCondition(), thisPtrs);
        if (!test || !cleared.nulledMembers.contains(test->first))
          return false;
        mlir::Region &taken =
            test->second ? ifOp.getElseRegion() : ifOp.getThenRegion();
        if (!dtorRegionIsNoOp(pass, symTable, taken, dtor, cleared, thisPtrs,
                              depth + 1))
          return false;
        continue;
      }

      // A destructor call on a member the move ctor moved out of: recurse into
      // that member's own proof.
      if (auto call = mlir::dyn_cast<cir::CallOp>(&op)) {
        cir::FuncOp callee = getCalleeFunc(call.getOperation(), symTable);
        if (!callee || !isDtorFunc(callee) || call->getNumOperands() != 1)
          return false;
        auto gm = call->getOperand(0).getDefiningOp<cir::GetMemberOp>();
        if (!gm)
          return false;
        std::optional<MemberKey> key = memberKeyOf(gm, thisPtrs);
        if (!key)
          return false;
        auto it = cleared.movedMembers.find(*key);
        if (it == cleared.movedMembers.end())
          return false;
        auto memberMoveCtor = mlir::cast<cir::FuncOp>(it->second);
        if (pass.provenNoOpAfterMove(memberMoveCtor, callee) !=
            DeadMovedFromDtorPass::MovedFromProof::NoOp)
          return false;
        continue;
      }

      // Anything else -- try_call, throw, loops, inline asm, an unrecognized
      // region op -- is not proven.
      return false;
    }
  }
  return true;
}

// `name` with a leading `std::` and any inline ABI namespace (`std::__ndk1::`,
// `std::__1::`) removed, or an empty string if it is not in namespace std.
static llvm::StringRef stripStdNamespace(llvm::StringRef name) {
  if (!name.consume_front("std::"))
    return {};
  if (name.starts_with("__")) {
    size_t sep = name.find("::");
    if (sep == llvm::StringRef::npos)
      return {};
    name = name.drop_front(sep + 2);
  }
  return name;
}

// The second template argument of `unique_ptr<T, D>` is `std::default_delete`.
// A moved-from unique_ptr still destroys its deleter, so only a deleter with
// nothing to destroy keeps the whole destruction a no-op.
static bool hasDefaultDeleter(llvm::StringRef args) {
  int depth = 0;
  for (size_t i = 0, e = args.size(); i != e; ++i) {
    char c = args[i];
    if (c == '<' || c == '(' || c == '[')
      ++depth;
    else if (c == '>' || c == ')' || c == ']')
      --depth;
    else if (c == ',' && depth == 0)
      return stripStdNamespace(args.drop_front(i + 1).ltrim())
          .starts_with("default_delete<");
  }
  return false;
}

// The move constructor and the destructor of one of the record types
// ClDmdtStdSmartPtrs names. Matched on the record's qualified name: a program
// may not declare its own types in namespace std.
static bool isStdSmartPointerMove(cir::FuncOp moveCtorFunc,
                                  cir::FuncOp dtorFunc) {
  auto moveSM = moveCtorFunc.getCxxSpecialMember();
  auto dtorSM = dtorFunc.getCxxSpecialMember();
  if (!moveSM || !dtorSM)
    return false;
  auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*moveSM);
  auto dtor = mlir::dyn_cast<cir::CXXDtorAttr>(*dtorSM);
  if (!ctor || !dtor || ctor.getCtorKind() != cir::CtorKind::Move ||
      ctor.getType() != dtor.getType())
    return false;
  auto rec = mlir::dyn_cast<cir::RecordType>(dtor.getType());
  if (!rec || !rec.getName())
    return false;
  llvm::StringRef name = stripStdNamespace(rec.getName().getValue());
  if (name.consume_front("unique_ptr<"))
    return hasDefaultDeleter(name);
  return name.starts_with("shared_ptr<") || name.starts_with("weak_ptr<");
}

DeadMovedFromDtorPass::MovedFromProof
DeadMovedFromDtorPass::provenNoOpAfterMove(cir::FuncOp moveCtorFunc,
                                           cir::FuncOp dtorFunc) {
  if (!moveCtorFunc || !dtorFunc)
    return MovedFromProof::NotProven;

  auto key =
      std::make_pair(moveCtorFunc.getOperation(), dtorFunc.getOperation());
  auto cached = movedFromProofCache.find(key);
  if (cached != movedFromProofCache.end())
    return cached->second;
  // Recursion through a self-referential member type: refuse rather than
  // assume.
  if (!movedFromProofInProgress.insert(key).second)
    return MovedFromProof::NotProven;
  auto finish = [&](MovedFromProof result) {
    movedFromProofInProgress.erase(key);
    movedFromProofCache[key] = result;
    return result;
  };

  if (ClDmdtStdSmartPtrs && isStdSmartPointerMove(moveCtorFunc, dtorFunc))
    return finish(MovedFromProof::NoOp);

  cir::FuncOp moveBody = resolveSpecialMemberBody(moveCtorFunc, *symTable);
  cir::FuncOp dtorBody = resolveSpecialMemberBody(dtorFunc, *symTable);

  // No move-ctor body in this TU: the moved-from state is simply unknowable.
  // This is the bucket that swallows most of the pass's former fires, because
  // the move constructor of every out-of-line or non-inline type lives
  // elsewhere.
  if (moveBody.isDeclaration() || moveBody.getBody().empty())
    return finish(MovedFromProof::MoveCtorNotVisible);
  // No dtor body: we cannot inspect what it would do.
  if (dtorBody.isDeclaration() || dtorBody.getBody().empty())
    return finish(MovedFromProof::NotProven);

  // The move ctor's source is parameter 1 (parameter 0 is `this`).
  if (moveBody.getBody().front().getNumArguments() < 2)
    return finish(MovedFromProof::NotProven);
  ClearedSourceState cleared =
      computeClearedSourceState(moveBody, *symTable, /*srcParamIdx=*/1);
  if (cleared.sourceEscapes)
    return finish(MovedFromProof::NotProven);

  ObjectPointers thisPtrs;
  if (!collectParamPointerValues(dtorBody, /*paramIdx=*/0, thisPtrs))
    return finish(MovedFromProof::NotProven);

  if (!dtorRegionIsNoOp(*this, *symTable, dtorBody.getBody(), dtorBody, cleared,
                        thisPtrs, /*depth=*/0))
    return finish(MovedFromProof::NotProven);
  return finish(MovedFromProof::NoOp);
}

DeadMovedFromDtorPass::MovedFromProof
DeadMovedFromDtorPass::provenNoOpForDtorRecord(cir::FuncOp dtorFunc) {
  if (!dtorFunc)
    return MovedFromProof::NotProven;
  auto sm = dtorFunc.getCxxSpecialMember();
  if (!sm)
    return MovedFromProof::NotProven;
  auto dtorAttr = mlir::dyn_cast<cir::CXXDtorAttr>(*sm);
  if (!dtorAttr)
    return MovedFromProof::NotProven;

  if (!moveCtorsByRecordBuilt) {
    moveCtorsByRecordBuilt = true;
    theModule.walk([&](cir::FuncOp func) {
      if (func.isDeclaration() || func.getBody().empty())
        return;
      auto funcSM = func.getCxxSpecialMember();
      if (!funcSM)
        return;
      auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*funcSM);
      if (!ctor || ctor.getCtorKind() != cir::CtorKind::Move)
        return;
      moveCtorsByRecord[ctor.getType()].push_back(func.getOperation());
    });
  }

  auto it = moveCtorsByRecord.find(dtorAttr.getType());
  if (it == moveCtorsByRecord.end() || it->second.empty())
    return MovedFromProof::MoveCtorNotVisible;

  MovedFromProof worst = MovedFromProof::NoOp;
  for (mlir::Operation *ctorOp : it->second) {
    MovedFromProof proof =
        provenNoOpAfterMove(mlir::cast<cir::FuncOp>(ctorOp), dtorFunc);
    if (proof == MovedFromProof::NoOp)
      continue;
    if (proof == MovedFromProof::MoveCtorNotVisible)
      return MovedFromProof::MoveCtorNotVisible;
    worst = MovedFromProof::NotProven;
  }
  return worst;
}

// V2 structural-guard helpers (from the conditional-moves V2 commit).
//
// Goal: given a set `moveSet` of move-ctor sites for the parameter inside
// `func`, decide whether *every* dynamic execution path from the function
// entry to a target op (typically a cir.return) passes through at least one
// move in `moveSet`.
//
// We do this with structural recursion over CIR's region tree. In
// structured CIR, regions inside cir.if / cir.switch / cir.ternary have a
// single entry and a single yield-style exit, so the question reduces to
// "does executing the region guarantee a move?". This complements the
// dataflow propagateMovedRegion / MovedExitInfo pair above: structural
// recursion handles cir.ternary precisely (which the dataflow walker
// currently treats as an opaque region-bearing op).
//
// Used as an additional fallback at the per-exit coverage check below.

// Forward declarations so the helpers can recurse.
static bool
regionAlwaysMoves(mlir::Region &region,
                  const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet);
static bool
opAlwaysExecutesMove(mlir::Operation *op,
                     const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet);

// Returns true if executing `op` always executes some move in moveSet on
// every dynamic execution that enters it.
//
// Handled cases:
//   - op is itself a move site.
//   - op is cir.scope: the body executes unconditionally; recurse.
//   - op is cir.if: both then and else regions must always move; an empty
//     else region (single-arm if) means "no move on the else path" -> false.
//   - op is cir.ternary: both true and false regions must always move.
//   - op is cir.switch: must have a default case AND every case region must
//     always move (otherwise some unmatched value would skip the moves).
// Anything else (cir.for, cir.while, cir.do_while, cir.try, ...) is
// conservatively treated as "may not execute move" (loops may iterate zero
// times; try is exception-control which we don't model here).
static bool
opAlwaysExecutesMove(mlir::Operation *op,
                     const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet) {
  if (moveSet.contains(op))
    return true;
  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op))
    return regionAlwaysMoves(scope.getScopeRegion(), moveSet);
  if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
    auto &thenR = ifOp.getThenRegion();
    auto &elseR = ifOp.getElseRegion();
    if (elseR.empty())
      return false;
    return regionAlwaysMoves(thenR, moveSet) &&
           regionAlwaysMoves(elseR, moveSet);
  }
  if (auto tern = mlir::dyn_cast<cir::TernaryOp>(op)) {
    return regionAlwaysMoves(tern.getTrueRegion(), moveSet) &&
           regionAlwaysMoves(tern.getFalseRegion(), moveSet);
  }
  if (auto sw = mlir::dyn_cast<cir::SwitchOp>(op)) {
    // Need a default case present; otherwise an unmatched value falls
    // through without any case region executing.
    llvm::SmallVector<cir::CaseOp> cases;
    sw.collectCases(cases);
    if (cases.empty())
      return false;
    bool hasDefault = false;
    for (auto c : cases) {
      if (c.getKind() == cir::CaseOpKind::Default) {
        hasDefault = true;
        break;
      }
    }
    if (!hasDefault)
      return false;
    for (auto c : cases) {
      if (!regionAlwaysMoves(c.getCaseRegion(), moveSet))
        return false;
    }
    return true;
  }
  return false;
}

// Returns true if every dynamic execution of `region` reaches its
// (yield-style) exit having executed at least one move from moveSet.
//
// Implementation: handles single-block regions structurally. If the
// region has multiple blocks (raw CFG, unusual in structured CIR outside
// of try/loop bodies), we conservatively return false. For the
// single-block case, scan the block's ops; if any op `opAlwaysExecutesMove`
// returns true for, then the region as a whole always moves.
static bool
regionAlwaysMoves(mlir::Region &region,
                  const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet) {
  if (region.empty())
    return false;
  if (!region.hasOneBlock())
    return false;
  mlir::Block &block = region.front();
  for (auto &op : block) {
    if (opAlwaysExecutesMove(&op, moveSet))
      return true;
  }
  return false;
}

// Returns true if every path from the function entry to `targetOp` passes
// through at least one move in `moveSet`. This is a structural-recursion
// generalization of "the (single) move dominates the exit" that V1 used.
//
// Algorithm: walk up from `targetOp` through the structured-region tree.
// At each level:
//   1. Consider all sibling ops in the current block that come strictly
//      before the current ancestor. If any of them `opAlwaysExecutesMove`,
//      the move-set guards `targetOp` at this level — return true.
//   2. Otherwise, ascend to the parent op. We can ascend through cir.scope,
//      cir.if, cir.switch, cir.ternary, etc. — they all share a single-entry
//      shape, so reaching the start of the current block means execution
//      arrived at the parent op's position with nothing executed in this
//      block yet.
// Stop when we hit cir.func: at that point we've exhausted all ancestors
// without finding a guarding move.
static bool
moveSetGuards(mlir::Operation *targetOp,
              const llvm::SmallPtrSetImpl<mlir::Operation *> &moveSet) {
  mlir::Operation *current = targetOp;
  while (current) {
    mlir::Block *block = current->getBlock();
    if (!block)
      return false;
    // Walk previous siblings strictly before `current` in this block.
    for (auto it = mlir::Block::iterator(current); it != block->begin();) {
      --it;
      mlir::Operation *prev = &*it;
      if (opAlwaysExecutesMove(prev, moveSet))
        return true;
    }
    mlir::Operation *parent = current->getParentOp();
    if (!parent)
      return false;
    if (mlir::isa<cir::FuncOp>(parent))
      return false;
    // Ascend through structured region-bearing ops.
    if (mlir::isa<cir::ScopeOp, cir::IfOp, cir::SwitchOp, cir::CaseOp,
                  cir::TernaryOp>(parent)) {
      current = parent;
      continue;
    }
    // Other parents (loops, try, ...) — conservative reject.
    return false;
  }
  return false;
}

// V2 helper: is parameter `paramIdx` of `func` always moved-from on every
// exit path?
//
// CIR materializes a pass-by-reference parameter (T&&, T&, by-val
// pointer-typed argument) as:
//
//   %slot = cir.alloca !cir.ptr<T>, ["m", init, const]
//   cir.store %arg, %slot
//   ... uses of %slot, typically:
//     %ptr = cir.load %slot      ; -> the parameter pointer
//     cir.call @move_ctor(%dst, %ptr)
//
// So the "tracked pointer" is %slot itself (a ptr-to-ptr) AND the loaded
// value (%ptr). We need to walk both: every use of %slot must be either
// the initial store, a load that yields the param pointer (whose uses we
// recurse into), a dtor on the param (harmless), or a benign pre-move
// use; every loaded copy of the param pointer must end up at the move-ctor
// or a benign pre-move use.
//
// V2 vs V1:
//   V1 required exactly one move-ctor consume site for the parameter,
//   which rejected legitimate multi-exit functions like:
//
//     void process(Widget&& w) {
//       if (cond) { sink_a(std::move(w)); return; }   // exit 1
//       sink_b(std::move(w));                          // exit 2
//     }
//
//   Both paths consume `w`, so the parameter IS always moved -- but V1
//   bailed at the second move site. V2 collects the FULL set of move-ctor
//   sites and verifies that every function exit is dominated by at least
//   one move site (the post-dominance invariant: every exit is
//   post-dominated by some move).
//
// Strategy:
//   1. Find the slot alloca for the parameter via findParamSlot.
//   2. Build the set of "param pointer values" reachable through loads
//      from the slot (transparent through cir.cast).
//   3. Collect ALL candidate "consume" sites: cir.call with cxx_ctor=Move
//      whose operand 1 is in the param-pointer set, OR (V2 transitive)
//      cir.call whose corresponding callee parameter summary says
//      alwaysMovedParams[idx]=true at any operand index.
//   4. Verify every OTHER use of the slot or the param-pointer values is
//      benign and precedes EVERY move site (so it cannot be a post-move
//      observation on any path).
//   5. Verify every function exit is effectively dominated by at least
//      one move site.
//
// V2 transitive: if the param is forwarded to another callee whose
// summary says alwaysMovedParams at the corresponding operand index, treat
// that call site as the consume site. This handles wrapper / forwarding
// patterns:
//
//   void inner_sink(Widget&& w) { storage.push_back(std::move(w)); }
//   void outer_sink(Widget&& w) { inner_sink(std::move(w)); }
//
// outer_sink's body has no direct move-ctor; the consume happens inside
// inner_sink. By looking up inner_sink's summary, we recognize the call
// as a guaranteed-moving consume.
//
// Returns true only if all checks pass. False means the parameter is not
// "always moved" — we must conservatively reject IPA at any caller.
bool DeadMovedFromDtorPass::isParamAlwaysMoved(cir::FuncOp func,
                                               unsigned paramIdx) {
  if (func.isDeclaration())
    return false;
  auto &body = func.getBody();
  if (body.empty())
    return false;

  cir::AllocaOp slot = findParamSlot(func, paramIdx);
  if (!slot)
    return false;
  mlir::Value slotVal = slot.getResult();

  // Collect the set of SSA values that represent "the parameter pointer"
  // (loads from the slot, possibly through transparent casts).
  llvm::SmallVector<mlir::Value, 4> paramPtrValues;
  llvm::SmallPtrSet<mlir::Value, 8> paramPtrSet;
  auto addParamPtr = [&](mlir::Value v) {
    if (paramPtrSet.insert(v).second)
      paramPtrValues.push_back(v);
  };

  // First sweep: from slot, find every load result, then transitively
  // follow casts to enumerate param-pointer SSA values.
  llvm::SmallVector<cir::LoadOp, 4> slotLoads;
  for (auto *u : slotVal.getUsers()) {
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(u))
      slotLoads.push_back(ld);
  }
  for (auto ld : slotLoads) {
    addParamPtr(ld.getResult());
    // Follow transparent casts forward.
    llvm::SmallVector<mlir::Value, 4> wl;
    wl.push_back(ld.getResult());
    while (!wl.empty()) {
      auto v = wl.pop_back_val();
      for (auto *u : v.getUsers()) {
        if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(u)) {
          if (u->getNumResults() != 1)
            continue;
          auto r = u->getResult(0);
          if (paramPtrSet.insert(r).second) {
            paramPtrValues.push_back(r);
            wl.push_back(r);
          }
        }
      }
    }
  }

  // Collect ALL candidate "consume" sites of the parameter.
  //
  // A consume site is either:
  //   (a) a direct move-ctor call at operand 1 whose source is the param
  //       (loaded from the slot, possibly through a transparent cast); OR
  //   (b) (V2 transitive) a non-special-member call whose callee summary
  //       says alwaysMovedParams[idx] = true at the operand index where
  //       the param is forwarded.
  //
  // V2 difference: keep the FULL set of consume sites (V1 required
  // exactly one). Multi-exit functions can have one consume site per
  // branch; the post-dominance check below verifies every exit is
  // covered by at least one consume.
  llvm::SmallVector<cir::CallOp, 4> moveCalls;
  llvm::SmallPtrSet<mlir::Operation *, 4> moveCallSet;
  auto isMoveCtorCall = [&](cir::CallOp call) {
    auto callee = call.getDirectCallee(*symTable);
    if (!callee)
      return false;
    auto sm = callee.getCxxSpecialMember();
    if (!sm)
      return false;
    auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*sm);
    return ctor && ctor.getCtorKind() == cir::CtorKind::Move;
  };
  auto recordMove = [&](cir::CallOp call) {
    if (moveCallSet.insert(call.getOperation()).second)
      moveCalls.push_back(call);
  };
  // V2 transitive: check whether `call` is a transitively guaranteed-
  // moving consume of the param at operand index `idx`. Looks up the
  // callee summary (recursive, with recursion guard inside
  // getOrComputeDtorSummary). Excludes special members (ctors/dtors) —
  // direct move-ctor case is handled above; treating other special
  // members as "transitive" would be wrong (non-move ctors don't move)
  // or a no-op (dtors don't move).
  auto isTransitiveMovingCall = [&](cir::CallOp call, unsigned idx) -> bool {
    auto callee = call.getDirectCallee(*symTable);
    if (!callee || callee.isDeclaration())
      return false;
    if (auto sm = callee.getCxxSpecialMember()) {
      if (mlir::isa<cir::CXXCtorAttr, cir::CXXDtorAttr>(*sm))
        return false;
    }
    const auto &summary = getOrComputeDtorSummary(callee);
    if (idx >= summary.alwaysMovedParams.size())
      return false;
    return summary.alwaysMovedParams[idx];
  };
  for (auto v : paramPtrValues) {
    for (auto &use : v.getUses()) {
      auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner());
      if (!call)
        continue;
      unsigned idx = use.getOperandNumber();
      // Direct move-ctor at operand 1.
      if (idx == 1 && isMoveCtorCall(call)) {
        recordMove(call);
        continue;
      }
      // V2 transitive: guaranteed-moving call at any operand index.
      if (isTransitiveMovingCall(call, idx)) {
        recordMove(call);
        continue;
      }
    }
  }
  if (moveCalls.empty())
    return false;

  // V2 use-after-move helper: a non-move address use is safe iff it
  // strictly precedes EVERY move site. With multiple moves on disjoint
  // branches, this rules out any path on which the use could observe the
  // moved-from state. (A use that precedes some moves but not others
  // could be sequenced after one of the moves on a different path.)
  auto precedesAllMoves = [&](mlir::Operation *useOp) {
    for (auto m : moveCalls)
      if (!effectivelyPrecedes(useOp, m.getOperation()))
        return false;
    return true;
  };

  // Verify all OTHER uses of the slot are benign.
  for (auto &use : slotVal.getUses()) {
    auto *user = use.getOwner();
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    // Initial store of param into slot.
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() == slotVal)
        continue;
    }
    // Loads — already enumerated; recurse-checked below.
    if (mlir::isa<cir::LoadOp>(user))
      continue;
    return false;
  }

  // V2: a non-move use is OK only if it is non-escaping AND strictly
  // precedes EVERY move site (so it cannot be observed as post-move on
  // any branch).
  for (auto v : paramPtrValues) {
    for (auto &use : v.getUses()) {
      auto *user = use.getOwner();
      // Skip the move sites themselves.
      if (moveCallSet.contains(user))
        continue;
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;
      // Transparent cast already enumerated.
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(user))
        continue;
      // dtor on the param (operand 0) is harmless after move.
      if (auto dc = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isAnyDestructor(dc, *symTable))
          continue;
        // Ctor on the param — conservatively reject (re-init pattern
        // is rare and complicates the analysis).
        if (isAnyConstructor(dc, *symTable))
          return false;
      }
      // Any other use must be non-escaping AND strictly precede every
      // move site.
      if (!isNonEscapingPointerUse(use))
        return false;
      if (!precedesAllMoves(user))
        return false;
      // Derived pointer producers must have all their transitive uses
      // pre-every-move too. Conservatively check against every move site
      // (allUsesSafeBeforeMove takes a single move; we re-run per move).
      if (mlir::isa<cir::GetMemberOp, cir::CastOp, cir::BaseClassAddrOp>(
              user)) {
        if (user->getNumResults() != 1)
          return false;
        for (auto m : moveCalls) {
          llvm::SmallPtrSet<mlir::Value, 4> seen;
          if (!allUsesSafeBeforeMove(user->getResult(0), m.getOperation(), seen,
                                     /*depth=*/0))
            return false;
        }
      }
    }
  }

  // V2: every function exit must be reached only via paths that go
  // through a move site. We use THREE independent coverage checks and
  // accept the exit if ANY of them succeeds (sound: each check is itself
  // sound; their union is more permissive but not less correct):
  //
  //   1. Forward abstract interpretation (propagateMovedRegion) across
  //      structured CIR (cir.scope / cir.if / cir.switch) computes, per
  //      cir.return, whether the "moved" flag is guaranteed true at that
  //      exit.
  //   2. The simple effectivelyDominates rule (V1 check generalized to
  //      "any move dominates"). Catches cases the propagation
  //      conservatively rejects (e.g. moves inside loops or unrecognized
  //      region ops where we couldn't prove the inner region ran).
  //   3. moveSetGuards: structural walk-up from the exit, checking that
  //      some sibling-or-ancestor op `opAlwaysExecutesMove` for the
  //      move set. This is the conditional-moves V2 path; it adds
  //      ternary support (cir.ternary) that the dataflow walker doesn't
  //      yet model precisely, plus an ancestor-aware reading of
  //      cir.scope / cir.if / cir.switch.
  llvm::SmallVector<mlir::Operation *> exits;
  collectFuncExits(func, exits);
  if (exits.empty())
    return false;

  // Forward propagation: walk the function body once.
  llvm::DenseMap<mlir::Operation *, MovedExitInfo> exitInfo;
  MovedState entry{/*reachable=*/true, /*moved=*/false};
  (void)propagateMovedRegion(func.getBody(), moveCallSet, entry, exitInfo);

  mlir::DominanceInfo dom(func);
  for (auto *exit : exits) {
    auto it = exitInfo.find(exit);
    // Unreachable exits don't constrain coverage.
    if (it == exitInfo.end() || !it->second.reachable)
      continue;
    if (it->second.moved)
      continue; // covered by dataflow propagation

    // Fallback 2: the simple "any move dominates this exit" check.
    bool dominated = false;
    for (auto m : moveCalls) {
      if (effectivelyDominates(m.getOperation(), exit, dom)) {
        dominated = true;
        break;
      }
    }
    if (dominated)
      continue;

    // Fallback 3: structural walk-up. Catches cir.ternary and other
    // structured patterns the dataflow walker treats opaquely.
    if (moveSetGuards(exit, moveCallSet))
      continue;

    return false;
  }
  return true;
}

const DeadMovedFromDtorPass::DtorElisionSummary &
DeadMovedFromDtorPass::getOrComputeDtorSummary(cir::FuncOp func) {
  auto it = dtorSummaryCache.find(func);
  if (it != dtorSummaryCache.end() && it->second.analyzed)
    return it->second;

  // Recursion guard: return conservative empty summary if currently
  // analyzing this function.
  if (dtorAnalyzingFuncs.contains(func)) {
    auto &summary = dtorSummaryCache[func];
    summary.analyzed = true;
    return summary;
  }

  if (func.isDeclaration() || func.getBody().empty()) {
    auto &summary = dtorSummaryCache[func];
    summary.analyzed = true;
    return summary;
  }

  // The summary describes this body, so it holds only if the call reaches this
  // body: a weak, linkonce (non-ODR) or common definition can be replaced at
  // link time by different code, and an external definition that is not
  // dso_local can be preempted by another library at load time.
  if (cir::isInterposableLinkage(func.getLinkage()) ||
      (func.getLinkage() == cir::GlobalLinkageKind::ExternalLinkage &&
       !func.getDsoLocal())) {
    ++NumDMDTRejectedIPAInterposable;
    auto &summary = dtorSummaryCache[func];
    summary.analyzed = true;
    return summary;
  }

  dtorAnalyzingFuncs.insert(func);

  unsigned numParams = func.getBody().front().getNumArguments();
  llvm::SmallVector<bool> localAlways(numParams, false);
  for (unsigned i = 0; i < numParams; ++i)
    localAlways[i] = isParamAlwaysMoved(func, i);

  dtorAnalyzingFuncs.erase(func);

  auto &summary = dtorSummaryCache[func];
  summary.alwaysMovedParams = std::move(localAlways);
  summary.analyzed = true;
  return summary;
}

void DeadMovedFromDtorPass::eliminateDtorsViaIPA() {
  mlir::Operation *op = getOperation();

  // Cache mlir::DominanceInfo per FuncOp.
  llvm::DenseMap<cir::FuncOp, std::unique_ptr<mlir::DominanceInfo>> domCache;
  auto getDom = [&](cir::FuncOp func) -> mlir::DominanceInfo & {
    auto &slot = domCache[func];
    if (!slot)
      slot = std::make_unique<mlir::DominanceInfo>(func);
    return *slot;
  };

  // For each call site, check if it passes a local alloca as an argument
  // whose corresponding callee parameter is "always moved". If so, treat
  // the call as a synthetic move and eliminate matching dtors after it.
  llvm::SmallVector<cir::CallOp> dtorsToErase;
  llvm::SmallPtrSet<mlir::Operation *, 4> dtorsAlreadyClaimed;

  // -cir-dmdt-reject-escaped holds here as on the intra-procedural path: a
  // source whose address may have escaped before the guaranteed-moving call
  // can be given a live value again through that address afterwards. The
  // gate's analysis is built the same way (per function under the PerFunction
  // strategy, else once for the module) and only when a candidate asks.
  const bool gatePerFunction =
      mlir::isa<mlir::ModuleOp>(op) && PointsToAnalysis::solvesPerFunction(op);
  std::unique_ptr<PointsToAnalysis> gatePta;
  mlir::Operation *gateAnchor = nullptr;
  // A call the summaries prove always moves from its argument keeps no copy of
  // the argument's address (isParamAlwaysMoved admits only non-escaping uses
  // of the parameter besides the move), so that call alone does not make the
  // source escape; anything before it that captures the address still does.
  auto movesWithoutCapture = [&](mlir::Operation *at, unsigned argIdx) {
    auto call = mlir::dyn_cast<cir::CallOp>(at);
    if (!call)
      return false;
    auto callee = call.getDirectCallee(*symTable);
    if (!callee)
      return false;
    auto sm = callee.getCxxSpecialMember();
    if (sm &&
        (mlir::isa<cir::CXXCtorAttr>(*sm) || mlir::isa<cir::CXXDtorAttr>(*sm)))
      return false;
    const auto &summary = getOrComputeDtorSummary(callee);
    return argIdx < summary.alwaysMovedParams.size() &&
           summary.alwaysMovedParams[argIdx];
  };
  auto gateFor = [&](mlir::Operation *at) -> PointsToAnalysis & {
    mlir::Operation *anchor = op;
    if (gatePerFunction)
      if (auto func = at->getParentOfType<cir::FuncOp>())
        anchor = func.getOperation();
    if (anchor != gateAnchor) {
      gatePta.reset();
      gatePta = std::make_unique<PointsToAnalysis>(
          anchor, symTable, kEscapeGatePrecision, movesWithoutCapture);
      gateAnchor = anchor;
      reportPointsToBailOut(*gatePta, anchor, "cir-dead-moved-from-dtor");
      reportSpecialMemberCaptures(*gatePta, "cir-dead-moved-from-dtor",
                                  &ptaCapturesReported);
    }
    return *gatePta;
  };

  op->walk([&](cir::CallOp callOp) {
    auto callee = callOp.getDirectCallee(*symTable);
    if (!callee)
      return;
    // Skip callees that are themselves move/copy/dtor — those are handled
    // by the intra-procedural pass.
    auto sm = callee.getCxxSpecialMember();
    if (sm &&
        (mlir::isa<cir::CXXCtorAttr>(*sm) || mlir::isa<cir::CXXDtorAttr>(*sm)))
      return;

    // A copy: the escape gate's analysis computes more summaries while this
    // loop runs, and the cache they go into may grow and move this one.
    const llvm::SmallVector<bool> alwaysMovedParams =
        getOrComputeDtorSummary(callee).alwaysMovedParams;
    if (alwaysMovedParams.empty())
      return;

    auto enclosingFunc = callOp->getParentOfType<cir::FuncOp>();
    if (!enclosingFunc)
      return;
    mlir::DominanceInfo &dom = getDom(enclosingFunc);

    for (auto &operand : callOp->getOpOperands()) {
      unsigned idx = operand.getOperandNumber();
      if (idx >= alwaysMovedParams.size())
        break;
      if (!alwaysMovedParams[idx])
        continue;

      mlir::Value srcPtr = operand.get();
      auto srcAlloca = findAllocaRoot(srcPtr);
      if (!srcAlloca)
        continue;

      // Determine the record type of the parameter so we can match dtor
      // calls precisely. We look at the callee's parameter type.
      // (V1: trust the caller's pointer type; we'll check the dtor
      // matches on the per-dtor pointer-type basis.)

      // Walk uses of the source pointer to find candidate dtors AFTER the
      // call that uses srcPtr as their `this` argument.
      llvm::SmallVector<cir::CallOp> candidateDtors;
      bool blocking = false;
      for (auto &use : srcPtr.getUses()) {
        auto *user = use.getOwner();
        if (user == callOp.getOperation())
          continue;
        if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
          continue;

        // Dtor candidate: cir.call to a destructor with srcPtr as operand 0.
        if (auto dtorCall = mlir::dyn_cast<cir::CallOp>(user)) {
          if (use.getOperandNumber() == 0 &&
              isAnyDestructor(dtorCall, *symTable)) {
            candidateDtors.push_back(dtorCall);
            continue;
          }
        }

        // Other uses: must strictly precede the call — otherwise the source
        // could be observed post-move.
        if (!effectivelyPrecedes(user, callOp.getOperation())) {
          blocking = true;
          break;
        }
      }
      if (blocking || candidateDtors.empty())
        continue;

      if (ClDmdtRejectEscaped) {
        PointsToAnalysis &pta = gateFor(callOp.getOperation());
        mlir::Value root = srcAlloca.getResult();
        if (pta.didBailOut() || !pta.hasEvidenceFor(root) ||
            pta.escaped(root)) {
          ++NumDMDTRejectedSourceEscaped;
          cir::emitOptimizationRemarkMissed(
              callOp, "cir-dead-moved-from-dtor",
              cir::OptRejectReason::DmdtSourceEscaped,
              "dead-moved-from-dtor: rejected (IPA): the source's address may "
              "have escaped before the guaranteed-moving call");
          continue;
        }
      }

      // Filter to dtors the call effectively dominates.
      for (auto dtor : candidateDtors) {
        bool blockedByCleanupPromotion = false;
        if (!effectivelyDominates(callOp.getOperation(), dtor.getOperation(),
                                  dom, &blockedByCleanupPromotion)) {
          // Same accounting as the intra-procedural path: a guaranteed-move
          // call that itself sits in an unwind-only cleanup region gets its
          // own bucket rather than disappearing silently.
          if (blockedByCleanupPromotion) {
            ++NumDMDTRejectedCleanupPromotion;
            cir::emitOptimizationRemarkMissed(
                dtor, "cir-dead-moved-from-dtor",
                cir::OptRejectReason::DmdtCleanupPromotion,
                "dead-moved-from-dtor: rejected: guaranteed-move call runs "
                "only on the unwind path (cir.scope cleanup region)");
          }
          continue;
        }
        // P0 safety: the "always moved" summary is computed only over normal
        // exits (cir.return). Dtors that live in a *cleanup region* run on
        // the unwind path, where the callee may have thrown *before* moving
        // its parameter, so the source object is still alive and its dtor
        // must run -- eliding the cleanup-region dtor would leak (or worse,
        // double-destruct depending on lowering). Reject any dtor whose
        // chain of enclosing regions crosses a cleanup region:
        //   - a non-try-body region of a cir.try (i.e., a handler/unwind
        //     region),
        //   - the cleanup region of a cir.scope, or
        //   - the shared cleanup region of a cir.cleanup.scope.
        // We stop walking once we reach the function or once we reach the
        // call's own enclosing region (anything above that point is shared
        // with the call and can't be a cleanup-only path).
        if (isInCleanupRegion(dtor.getOperation(), callOp.getOperation())) {
          ++NumDMDTRejectedCleanupRegion;
          cir::emitOptimizationRemarkMissed(
              dtor, "cir-dead-moved-from-dtor",
              cir::OptRejectReason::DmdtCleanupRegion,
              "dead-moved-from-dtor: rejected: dtor in different region from "
              "guaranteed-move call (cleanup-region safety)");
          continue;
        }
        // Soundness gate, the interprocedural mirror of the
        // check in eliminateDeadMovedFromDtors. The summary proves the callee
        // always moves the parameter; it says nothing about whether destroying
        // what the move left behind is a no-op.
        MovedFromProof proof = provenNoOpForDtorRecord(
            getCalleeFunc(dtor.getOperation(), *symTable));
        if (proof != MovedFromProof::NoOp) {
          if (proof == MovedFromProof::MoveCtorNotVisible) {
            ++NumDMDTRejectedMoveCtorNotVisible;
            cir::emitOptimizationRemarkMissed(
                dtor, "cir-dead-moved-from-dtor",
                cir::OptRejectReason::DmdtMoveCtorNotVisible,
                "dead-moved-from-dtor: rejected (IPA): no move constructor "
                "body for this record type in this translation unit, so the "
                "moved-from state is unknowable");
          } else {
            ++NumDMDTRejectedDtorNotProvenNoOp;
            cir::emitOptimizationRemarkMissed(
                dtor, "cir-dead-moved-from-dtor",
                cir::OptRejectReason::DmdtMovedFromDtorNotProvenNoOp,
                "dead-moved-from-dtor: rejected (IPA): could not prove that "
                "destroying the moved-from source has no effect");
          }
          continue;
        }
        if (dtorsAlreadyClaimed.insert(dtor.getOperation()).second) {
          ++NumDMDTRemovedIPA;
          dtorsToErase.push_back(dtor);
          cir::emitOptimizationRemark(
              dtor, "cir-dead-moved-from-dtor",
              "eliminated dead moved-from destructor (IPA)");
        }
      }
    }
  });

  // This is the only IR-mutating step of the interprocedural
  // dead-moved-from-dtor path; evaluate-only (-fclangir-opt-evaluate-only)
  // skips it so the IR is left byte-identical while the NumDMDTRemovedIPA
  // counter and applied remarks above still report what would have fired.
  if (!evaluateOnly)
    for (auto dtor : dtorsToErase)
      dtor->erase();
}

void DeadMovedFromDtorPass::runOnOperation() {
  ptaCapturesReported.clear();
  // NOTE: this pass does NOT read `astCtx`. Every decision it makes comes from
  // the CIR module itself: the `special_member<#cir.cxx_ctor/...>` attributes
  // on cir.func, the module symbol table, and MLIR dominance. The member is
  // kept only because the createDeadMovedFromDtorPass() overloads used by
  // CIRPasses.cpp still pass it. Asserting on it here would make
  // `cir-opt --cir-dead-moved-from-dtor` abort on every input -- the
  // table-gen'd constructor cannot supply an ASTContext -- and that is exactly
  // what used to leave this transform without IR-level tests. See
  // dead-moved-from-dtor-cleanup-region.cir.
  mlir::Operation *op = getOperation();

  // Record the current module as we go.
  if (mlir::isa<mlir::ModuleOp>(op))
    theModule = mlir::cast<mlir::ModuleOp>(op);

  // Build a symbol table once for O(1) lookups.
  mlir::SymbolTable symTableStorage(theModule);
  symTable = &symTableStorage;

  // The transform itself reasons purely about the use lists of the moved-from
  // pointer. Andersen points-to is consulted read-only, and only to
  // sub-classify rejected move sources that arrive via a load: the
  // ViaLoad census needs to know whether PTA resolves the loaded
  // pointer to a single non-escaped local. No liveness analysis is computed --
  // unlike cir-move-opt, this pass never asks whether an object is still live.
  if (enableIntra) {
    if (mlir::isa<mlir::ModuleOp>(op) &&
        PointsToAnalysis::solvesPerFunction(op)) {
      // Under the points-to PerFunction strategy, build the analysis for one
      // function when a reject in it first asks, and drop it when a reject in
      // another function does. Most functions never ask, and at most one
      // function's analysis is alive at a time, so on a whole-library module
      // this costs what the census needs rather than a solve of every function.
      std::unique_ptr<PointsToAnalysis> current;
      mlir::Operation *currentAnchor = nullptr;
      eliminateDeadMovedFromDtors(
          [&](mlir::Operation *at) -> PointsToAnalysis & {
            auto func = at->getParentOfType<cir::FuncOp>();
            mlir::Operation *anchor = func ? func.getOperation() : op;
            if (anchor != currentAnchor) {
              current.reset();
              current =
                  ClDmdtRejectEscaped
                      ? std::make_unique<PointsToAnalysis>(anchor, symTable,
                                                           kEscapeGatePrecision)
                      : std::make_unique<PointsToAnalysis>(anchor, *symTable);
              currentAnchor = anchor;
              // Built because a reject in this function asked, so a bail-out
              // here colours what the census reports: say so, on the function.
              reportPointsToBailOut(*current, anchor,
                                    "cir-dead-moved-from-dtor");
              reportSpecialMemberCaptures(*current, "cir-dead-moved-from-dtor",
                                          &ptaCapturesReported);
            }
            return *current;
          });
    } else {
      std::optional<PointsToAnalysis> gatePta;
      if (ClDmdtRejectEscaped)
        gatePta.emplace(op, symTable, kEscapeGatePrecision);
      auto &pta = gatePta ? *gatePta : getAnalysis<PointsToAnalysis>();
      reportPointsToBailOut(pta, op, "cir-dead-moved-from-dtor");
      reportSpecialMemberCaptures(pta, "cir-dead-moved-from-dtor",
                                  &ptaCapturesReported);
      eliminateDeadMovedFromDtors(
          [&](mlir::Operation *) -> PointsToAnalysis & { return pta; });
    }
  }

  // Interprocedural elimination: opt-in via
  // `-fclangir-dead-moved-from-dtor-ipa`. Runs after the intra-procedural
  // elimination so that dtors removed there don't interfere with IPA
  // bookkeeping.
  if (enableIPA) {
    eliminateDtorsViaIPA();
    dtorSummaryCache.clear();
    dtorAnalyzingFuncs.clear();
  }
}

void DeadMovedFromDtorPass::setASTContext(clang::ASTContext *astCtx) {
  this->astCtx = astCtx;
}

std::unique_ptr<Pass> mlir::createDeadMovedFromDtorPass() {
  return std::make_unique<DeadMovedFromDtorPass>();
}

std::unique_ptr<Pass>
mlir::createDeadMovedFromDtorPass(clang::ASTContext *astCtx) {
  auto pass = std::make_unique<DeadMovedFromDtorPass>();
  pass->setASTContext(astCtx);
  return std::move(pass);
}

std::unique_ptr<Pass>
mlir::createDeadMovedFromDtorPass(clang::ASTContext *astCtx, bool enableIntra,
                                  bool enableIPA, bool evaluateOnly) {
  auto pass = std::make_unique<DeadMovedFromDtorPass>();
  pass->setASTContext(astCtx);
  pass->setEnableIntra(enableIntra);
  pass->setEnableIPA(enableIPA);
  pass->setEvaluateOnly(evaluateOnly);
  return std::move(pass);
}

// -fclangir-opt-evaluate-only aggregate contributor.
// Applied is the per-candidate NumDMDTApplied (the NumDMDTRemoved{,IPA}
// counters tally removed destructors, not candidates).
//
// That distinction is real, and it used to make the interprocedural half of
// this pass INVISIBLE to the opportunity harvest. NumDMDTApplied is bumped only
// on the intra-procedural path; an IPA elimination bumps NumDMDTRemovedIPA and
// nothing else, and neither Removed counter reached the aggregate at all. So a
// translation unit where IPA erased destructors reported `applied: 0` -- and an
// opts-vs-opts-ipa comparison run through the harvest concluded, wrongly, that
// IPA was worth nothing. On the pass's own IPA fixture: 7 destructors erased,
// aggregate applied 0.
//
// Both go in `detectors`, not `applied`: they count a different unit (erased
// destructors, not candidates), and `applied + Sigma(rejects) == candidates`
// has to keep holding. Detectors are visible and excluded from the totals,
// which is exactly what a different-unit tally needs.
void cir::collectDeadMovedFromDtorAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-dead-moved-from-dtor";
  agg.applied = NumDMDTApplied.getValue();
  cir::addOptReject(agg, NumDMDTRejectedSourceViaCallResult,
                    cir::OptRejectReason::DmdtSourceViaCallResult);
  // ViaLoad: ONE reject site increments three counters: the
  // parent, one shape bucket, and one PTA-resolvability bucket, with
  // Σ(shape) == Σ(pta) == parent. The old code said "do NOT add the children to
  // the parent" and then registered all three through addOptReject(), which is
  // the array the consumer sums by category -- so every ViaLoad site was
  // counted three times, and with contradictory categories (the parent is
  // Addressable, both cross-cuts Fundamental). On one app that inflated the
  // pass's reject total from 165,797 to 343,675, a factor of 2.07.
  //
  // Only the SHAPE buckets go in `rejects`: classifyViaLoad() hands the shape
  // reason to the per-site record, so those are what partition the per-site
  // stream, and `rejects` is supposed to be exactly that partition. The parent
  // reason is never emitted per-site at all -- it existed only here. It and the
  // PTA cross-cut move to `detectors`, the channel that exists for counts that
  // are not rejections and are excluded from the totals.
  cir::addOptReject(agg, NumDMDTViaLoadRefLocal,
                    cir::OptRejectReason::DmdtSourceViaLoadRefLocal);
  cir::addOptReject(agg, NumDMDTViaLoadRefParam,
                    cir::OptRejectReason::DmdtSourceViaLoadRefParam);
  cir::addOptReject(agg, NumDMDTViaLoadMember,
                    cir::OptRejectReason::DmdtSourceViaLoadMember);
  cir::addOptReject(agg, NumDMDTViaLoadUnknownSlot,
                    cir::OptRejectReason::DmdtSourceViaLoadUnknownSlot);
  cir::addOptDetector(agg, NumDMDTRejectedSourceViaLoad,
                      cir::OptRejectReason::DmdtSourceViaLoad);
  cir::addOptDetector(agg, NumDMDTViaLoadPtaSingletonLocal,
                      cir::OptRejectReason::DmdtViaLoadPtaSingletonLocal);
  cir::addOptDetector(agg, NumDMDTViaLoadPtaUnresolvable,
                      cir::OptRejectReason::DmdtViaLoadPtaUnresolvable);
  cir::addOptDetector(agg, NumDMDTRemoved,
                      cir::OptRejectReason::DmdtRemovedDtors);
  cir::addOptDetector(agg, NumDMDTRemovedIPA,
                      cir::OptRejectReason::DmdtRemovedDtorsIPA);
  cir::addOptReject(agg, NumDMDTRejectedSourceSubobject,
                    cir::OptRejectReason::DmdtSourceSubobjectOfNonLocal);
  cir::addOptReject(agg, NumDMDTRejectedSourceNonLocalArg,
                    cir::OptRejectReason::DmdtSourceNonLocalArg);
  cir::addOptReject(agg, NumDMDTRejectedSourceChaseLimit,
                    cir::OptRejectReason::DmdtSourceChaseLimit);
  cir::addOptReject(agg, NumDMDTRejectedSourceUnknownOp,
                    cir::OptRejectReason::DmdtSourceUnknownOp);
  cir::addOptReject(agg, NumDMDTRejectedNonCallUse,
                    cir::OptRejectReason::DmdtNonCallUse);
  cir::addOptReject(agg, NumDMDTRejectedUseAfterMove,
                    cir::OptRejectReason::DmdtUseAfterMove);
  cir::addOptReject(agg, NumDMDTRejectedNoMatchingDtor,
                    cir::OptRejectReason::DmdtNoMatchingDtor);
  cir::addOptReject(agg, NumDMDTRejectedNotDominated,
                    cir::OptRejectReason::DmdtNotDominated);
  cir::addOptReject(agg, NumDMDTRejectedCleanupRegion,
                    cir::OptRejectReason::DmdtCleanupRegion);
  cir::addOptReject(agg, NumDMDTRejectedMoveCallShape,
                    cir::OptRejectReason::DmdtMoveCallShape);
  cir::addOptReject(agg, NumDMDTRejectedCleanupPromotion,
                    cir::OptRejectReason::DmdtCleanupPromotion);
  cir::addOptReject(agg, NumDMDTRejectedCtorAfterMove,
                    cir::OptRejectReason::DmdtCtorAfterMove);
  // Only under the option, so the aggregate document is unchanged without it.
  if (ClDmdtRejectEscaped)
    cir::addOptReject(agg, NumDMDTRejectedSourceEscaped,
                      cir::OptRejectReason::DmdtSourceEscaped);
  cir::addOptReject(agg, NumDMDTRejectedMoveCtorNotVisible,
                    cir::OptRejectReason::DmdtMoveCtorNotVisible);
  cir::addOptReject(agg, NumDMDTRejectedDtorNotProvenNoOp,
                    cir::OptRejectReason::DmdtMovedFromDtorNotProvenNoOp);
  out.push_back(std::move(agg));
}
