//===- MoveSemanticsUtils.cpp - shared move-semantics reasoning ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MoveSemanticsUtils.h"
#include "mlir/IR/Dominance.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/SmallPtrSet.h"

using namespace cir;
using namespace mlir;

namespace cir {

// Helper to find the enclosing operation at a given nesting level.
// For structured CIR, an operation inside a cir.scope/cir.if/cir.loop
// effectively executes at the position of its enclosing structured op
// in the parent region. This function walks up the parent chain to find
// the ancestor operation that is a direct child of `targetBlock`.
mlir::Operation *getAncestorInBlock(mlir::Operation *op,
                                    mlir::Block *targetBlock) {
  while (op) {
    if (op->getBlock() == targetBlock)
      return op;
    // Walk up through parent regions.
    auto *parentOp = op->getParentOp();
    if (!parentOp)
      return nullptr;
    op = parentOp;
  }
  return nullptr;
}

// Check if moveOp "effectively dominates" dtorOp in structured CIR.
//
// Semantics: "move effectively dominates dtor" means that on every dynamic
// execution path that reaches dtor, the move executes first. If this holds,
// then erasing the dtor is safe because the source is always in a moved-from
// state when the dtor would have run.
//
// Algorithm:
//
//   Walk moveOp up through its parent chain, considering at each step the
//   "current ancestor". A given ancestor `A` of `moveOp` represents `moveOp`
//   for dominance purposes IFF every dynamic execution that enters `A` also
//   executes `moveOp`. This is true exactly when the chain from moveOp up to
//   `A` only crosses cir::ScopeOp boundaries (which always execute their
//   body once) or cir::CleanupScopeOp *body* boundaries (likewise the normal
//   path), or when we never crossed any region boundary at all.
//
//   At each ancestor `A`, ask MLIR's DominanceInfo whether `A` properly
//   dominates `dtorOp`. The first "yes" wins. If we hit a non-ScopeOp
//   region-bearing parent (cir::IfOp, cir::ForOp, cir::WhileOp,
//   cir::DoWhileOp, cir::SwitchOp, cir::TryOp, etc.), promotion is unsafe
//   and we stop -- the move only conditionally/iteratively executes relative
//   to anything outside that region. Hitting cir::FuncOp also stops the
//   walk (we've exhausted all promotable parents).
//
// MLIR's properlyDominates handles the dtor side: if dtor is nested inside
// cir.if/cir.scope/etc. while the move (or its promoted ancestor) is in a
// surrounding region, MLIR walks dtor up to find its ancestor in the move's
// region and checks block-level CFG dominance there. This naturally rejects
// cases where the dtor is on a different control-flow path than the move
// (e.g. an early-exit dtor reached *before* the move was reached).
//
// Examples handled correctly:
//   - move at function-body level + dtor at function-body level (same block):
//     immediate isBeforeInBlock via DominanceInfo.
//   - move at function-body level + dtor in a different block reached only
//     through the move's block: block-level CFG dominance.
//   - move inside a cir.scope + dtor at function-body level after the scope:
//     promote move to the cir.scope op, then DominanceInfo confirms.
//   - move and dtor both inside a loop body / common cir.scope: walking up
//     finds a common ancestor block and DominanceInfo confirms ordering
//     (within an iteration, move-then-dtor is unconditional).
//   - move at function-body level + dtor inside a sibling cir.scope/cir.if
//     that runs *before* the move (e.g. early-return path): DominanceInfo
//     correctly returns false because the dtor's enclosing scope precedes
//     the move in the same block.
//   - move inside cir.if/cir.for/...: returns false once promotion hits the
//     conditional/loop op, because the move does not unconditionally execute.
//   - move inside a cir.cleanup.scope's *body*: promotable, because the body is
//     the normal path (only the sibling `cleanup` region is unwind-only).
//   - move inside a cir.scope's or a cir.cleanup.scope's `cleanup` region:
//     returns false, because that region runs only on exception unwind (see the
//     cleanup-region note in the body).
//
// `blockedByCleanupRegion`, when non-null, is set to true if the walk stopped
// specifically because promotion would have escaped a cleanup region. Callers
// use it to attribute the rejection to its own reason/counter instead of the
// generic "not dominated" bucket.
bool effectivelyDominates(mlir::Operation *moveOp, mlir::Operation *dtorOp,
                          mlir::DominanceInfo &dom,
                          bool *blockedByCleanupRegion) {
  mlir::Operation *current = moveOp;
  while (current) {
    if (dom.properlyDominates(current, dtorOp,
                              /*enclosingOpOk=*/true))
      return true;

    mlir::Operation *parentOp = current->getParentOp();
    if (!parentOp)
      return false;
    // FuncOp boundary: no further promotion possible, and we already failed
    // dominance at the function-body-block level above.
    if (mlir::isa<cir::FuncOp>(parentOp))
      return false;
    // cir.scope is unconditional, and so is the *body* of a cir.cleanup.scope
    // (it is the normal path; only its `cleanup` region is unwind-only). Any
    // other region-bearing op (cir.if, cir.for, cir.while, cir.do_while,
    // cir.switch, cir.try, ...) is conditional/iterative and breaks
    // promotability.
    //
    // ...but the `cleanup` region of either op runs solely on the
    // exception-unwind path, so a move that lives there does NOT execute on the
    // normal path and must not be promoted to the enclosing op -- doing so
    // would let an unwind-only move authorise eliding a normal-path destructor,
    // and the source object would then never be destroyed at all.
    // isInCleanupRegion() below encodes the same rule for the interprocedural
    // path; the other two cleanup-region shapes it knows about (a non-body
    // region of cir.try, and the cleanup region of `cir.call exception`)
    // already stop the walk here because neither parent op is a cir.scope or a
    // cir.cleanup.scope.
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(parentOp)) {
      if (current->getParentRegion() == &scope.getCleanupRegion()) {
        if (blockedByCleanupRegion)
          *blockedByCleanupRegion = true;
        return false;
      }
    } else if (auto cleanupScope =
                   mlir::dyn_cast<cir::CleanupScopeOp>(parentOp)) {
      if (current->getParentRegion() != &cleanupScope.getBody()) {
        if (blockedByCleanupRegion)
          *blockedByCleanupRegion = true;
        return false;
      }
    } else {
      return false;
    }
    current = parentOp;
  }
  return false;
}

// Check if opA effectively precedes opB in structured CIR execution order.
// This is more general than effectivelyDominates: it handles the case where
// opA is in a parent/outer block and opB is nested inside a child scope,
// or vice versa. Unlike effectivelyDominates, this does NOT require that
// opA unconditionally executes -- it only checks that opA's position in the
// execution order comes before opB's position.
//
// Used by the cross-function dead-moved-from-dtor optimization to verify
// that uses of the source pointer occur before the move constructor.
bool effectivelyPrecedes(mlir::Operation *opA, mlir::Operation *opB) {
  // Same block: simple ordering check.
  if (opA->getBlock() == opB->getBlock())
    return opA->isBeforeInBlock(opB);

  // Case 1: opA is deeper -- walk up from opA to find its ancestor in
  // opB's block.
  mlir::Block *blockB = opB->getBlock();
  mlir::Operation *ancestorA = getAncestorInBlock(opA, blockB);
  if (ancestorA)
    return ancestorA->isBeforeInBlock(opB);

  // Case 2: opB is deeper -- walk up from opB to find its ancestor in
  // opA's block.
  mlir::Block *blockA = opA->getBlock();
  mlir::Operation *ancestorB = getAncestorInBlock(opB, blockA);
  if (ancestorB)
    return opA->isBeforeInBlock(ancestorB);

  // Case 3: both are in different nested scopes -- find a common ancestor
  // block. Walk opA up one level at a time, and at each level, try to find
  // opB's ancestor in that block.
  mlir::Operation *currentA = opA;
  while (currentA) {
    auto *parentA = currentA->getParentOp();
    if (!parentA)
      break;
    mlir::Block *parentBlock = parentA->getBlock();
    if (!parentBlock) {
      currentA = parentA;
      continue;
    }
    mlir::Operation *ancestorBInParent = getAncestorInBlock(opB, parentBlock);
    if (ancestorBInParent)
      return parentA->isBeforeInBlock(ancestorBInParent);
    currentA = parentA;
  }

  return false;
}

// Returns true if any region on the chain of enclosing regions of `op`,
// stopping at `stop`'s enclosing region or at the function boundary
// (whichever is closer), is a "cleanup region" -- i.e. a region that runs
// only on the unwind/exception path:
//   - the `cleanup` region of a `cir.call exception` / `cir.try_call`,
//   - a non-try-body region of `cir.try` (handler / unwind region),
//   - the `cleanupRegion` of `cir.scope`,
//   - the shared `cleanup` region of `cir.cleanup.scope` (the representation
//     22.x emits for EH cleanups; it replaced the per-call cleanup regions
//     under `cir.try synthetic cleanup`).
//
// This is used by the IPA dead-moved-from-dtor pass to refuse to elide
// destructors that the caller installed for cleanup-on-throw: the IPA
// summary only tells us that the callee always moves on its *normal* exit,
// not that it moves before any potential throw, so cleanup-region dtors
// must be preserved.
bool isInCleanupRegion(mlir::Operation *op, mlir::Operation *stop) {
  mlir::Region *stopRegion = stop ? stop->getParentRegion() : nullptr;
  mlir::Region *r = op->getParentRegion();
  while (r) {
    if (r == stopRegion)
      return false;
    mlir::Operation *parentOp = r->getParentOp();
    if (!parentOp || mlir::isa<cir::FuncOp>(parentOp))
      return false;
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(parentOp)) {
      // The cleanup region of cir.scope runs only on exception unwind.
      if (r == &scope.getCleanupRegion())
        return true;
    } else if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parentOp)) {
      // Any region of cir.try other than the try body is a handler/unwind
      // region (catch handler, unwind/resume, synthetic cleanup).
      if (r != &tryOp.getTryRegion())
        return true;
    } else if (auto cleanupScope =
                   mlir::dyn_cast<cir::CleanupScopeOp>(parentOp)) {
      // The shared `cleanup` region of cir.cleanup.scope runs only on unwind.
      if (r == &cleanupScope.getCleanup())
        return true;
    } else if (auto callOp = mlir::dyn_cast<cir::CallOp>(parentOp)) {
      // The cleanup region of `cir.call exception` runs only on unwind.
      if (r == &callOp.getCleanup())
        return true;
    }
    r = parentOp->getParentRegion();
  }
  return false;
}

// Helper to get the direct callee from either CallOp or TryCallOp.
mlir::Operation *objectSite(mlir::Operation *op) {
  mlir::Operation *parent = op->getParentOp();
  if (auto init = mlir::dyn_cast_or_null<cir::ObjInitOp>(parent))
    return isObjInitCall(init, op) ? parent : op;
  if (mlir::isa_and_nonnull<cir::ObjDestroyOp>(parent))
    return parent;
  return op;
}

bool isObjInitCall(cir::ObjInitOp init, mlir::Operation *op) {
  auto call = mlir::dyn_cast<cir::CallOp>(op);
  return call && init.getCtorAttr() &&
         init.getCtorAttr() == call.getCalleeAttr();
}

bool isObjectOpOperand(mlir::OpOperand &use) {
  return mlir::isa<cir::ObjInitOp, cir::ObjDestroyOp>(use.getOwner());
}

bool isObjectOpOverhead(mlir::Operation *op) {
  if (mlir::isa<cir::ObjInitOp, cir::ObjDestroyOp>(op))
    return true;
  return mlir::isa<cir::YieldOp>(op) &&
         mlir::isa_and_nonnull<cir::ObjInitOp, cir::ObjDestroyOp>(
             op->getParentOp());
}

cir::FuncOp getCalleeFunc(mlir::Operation *op, mlir::SymbolTable &symTable) {
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return call.getDirectCallee(symTable);
  if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(op))
    return tryCall.getDirectCallee(symTable);
  return {};
}

// Helper to check special_member attribute on a callee obtained from any
// call-like op.
std::optional<mlir::Attribute>
getCalleeSpecialMember(mlir::Operation *op, mlir::SymbolTable &symTable) {
  auto func = getCalleeFunc(op, symTable);
  if (!func)
    return std::nullopt;
  return func.getCxxSpecialMember();
}

// Check if a call-like op (CallOp or TryCallOp) is a constructor.
bool isAnyConstructor(mlir::Operation *op, mlir::SymbolTable &symTable) {
  auto sm = getCalleeSpecialMember(op, symTable);
  if (!sm)
    return false;
  return mlir::isa<cir::CXXCtorAttr>(*sm);
}

// Check if a call-like op is a destructor.
bool isAnyDestructor(mlir::Operation *op, mlir::SymbolTable &symTable) {
  auto sm = getCalleeSpecialMember(op, symTable);
  if (!sm)
    return false;
  return mlir::isa<cir::CXXDtorAttr>(*sm);
}

// Walk back through cir.cast / cir.get_member chains to find the alloca root
// of a pointer SSA value. Returns the alloca op, or nullptr if the chain does
// not terminate at one (e.g. the source is a load result, a function call
// result, or a function argument).
//
// Why these ops are safe to walk through:
//   - cir.get_member: deterministic field-address derivation from a base
//     pointer. The resulting pointer denotes a stable subobject.
//   - cir.cast: the address-space / bitcast / base-class-addr family of
//     casts produce a different-typed but identity-preserving pointer to
//     the same memory.
// Both are pure pointer arithmetic on top of the underlying alloca.
cir::AllocaOp findAllocaRoot(mlir::Value v) {
  // Bound the walk to defend against pathological IR.
  for (unsigned i = 0; i < 8; ++i) {
    mlir::Operation *def = v.getDefiningOp();
    if (!def)
      return {};
    if (auto a = mlir::dyn_cast<cir::AllocaOp>(def))
      return a;
    if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::BaseClassAddrOp>(def)) {
      v = def->getOperand(0);
      continue;
    }
    return {};
  }
  return {};
}

// Returns true if `use` is a "non-escaping" use of a pointer SSA value: the
// op consumes the value as an *address* (something to read/write/derive
// from), not as a *value* (something to store, return, yield, ...).
//
// This is the key distinction the dead-moved-from-dtor analysis hinges on:
//   - cir.load %p:                   p is read as an address. Safe.
//   - cir.store %v, %p:              p is the addr operand. Safe.
//   - cir.store %p, %someplace:      p is the *value* being stored elsewhere
//                                    -- this captures the address into a new
//                                    location, an escape. Unsafe.
//   - cir.get_member %p[...]:        p is the base address. Safe (the result
//                                    is a derived pointer, recursed elsewhere).
//   - cir.cast %p:                   same as above.
//
// For ops we don't recognize, we conservatively treat the use as escaping.
bool isNonEscapingPointerUse(mlir::OpOperand &use) {
  mlir::Operation *user = use.getOwner();
  unsigned idx = use.getOperandNumber();
  if (mlir::isa<cir::LoadOp>(user))
    return true; // single addr operand
  if (auto store = mlir::dyn_cast<cir::StoreOp>(user))
    return idx == 1; // operand 0 = value (escape), operand 1 = addr (safe)
  if (mlir::isa<cir::GetMemberOp>(user))
    return idx == 0; // base address operand
  if (mlir::isa<cir::CastOp>(user))
    return idx == 0; // source operand
  if (mlir::isa<cir::BaseClassAddrOp>(user))
    return idx == 0; // derived pointer operand (upcast)
  if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
    return true;
  // libc-style mem ops: write-only / copy-out semantics, the pointer is
  // consumed as an address (not captured into a value). The auto-init
  // zero-fill / array-initialization patterns codegen these for
  // `int arr[N];` etc. and they should not block dead-moved-from-dtor.
  //   - cir.libc.memset   dst (op 0), val (op 1), len (op 2)
  //   - cir.libc.memcpy   dst (op 0), src (op 1), len (op 2)
  //   - cir.libc.memmove  dst (op 0), src (op 1), len (op 2)
  // The `len` operand is an integer (not a pointer), so it can't be the
  // pointer use we're classifying -- but guard with idx anyway.
  if (mlir::isa<cir::MemSetOp>(user))
    return idx == 0; // dst is the only pointer operand
  if (mlir::isa<cir::MemCpyOp, cir::MemMoveOp>(user))
    return idx == 0 || idx == 1; // dst or src
  // Conservative default: we don't know the op semantics; treat as escape.
  return false;
}

// Returns true if every direct and transitive use of `v` is safe relative to
// `moveCall`. A "safe" use is one that cannot let post-move code observe the
// moved-from state of the source memory:
//   - Lifetime markers: skipped (metadata only).
//   - Non-escaping address uses (load/store-as-addr/get_member/cast) that
//     strictly precede the move: accepted. Their results, if any, are
//     either pre-move snapshots (load) or derived pointers we recurse into.
//   - cir.get_member / cir.cast: we recurse into the derived pointer and
//     require *all* of its uses to also be safe (so the derived pointer
//     doesn't itself escape past the move).
//
// Anything else (an escaping use, a use that doesn't precede the move, or a
// derived pointer whose own uses extend past the move) is unsafe.
bool allUsesSafeBeforeMove(mlir::Value v, mlir::Operation *moveCall,
                           llvm::SmallPtrSetImpl<mlir::Value> &visited,
                           unsigned depth) {
  // Recursion guard: realistic chains are very shallow (typically <= 2
  // levels). 8 is well over what we'd ever see; if we hit it, bail.
  if (depth > 8)
    return false;
  if (!visited.insert(v).second)
    return true;

  for (auto &use : v.getUses()) {
    auto *user = use.getOwner();

    // The move call itself shouldn't be a use of a *derived* pointer (its
    // operand is the original srcPtr), but be defensive at depth 0.
    if (user == moveCall)
      continue;

    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;

    // Reject escaping uses outright (e.g., `cir.store %v, %addr` where v is
    // our pointer being captured into another memory location).
    if (!isNonEscapingPointerUse(use))
      return false;

    // The address use must strictly precede the move so its effects are
    // guaranteed to have happened before any moved-from state exists.
    if (!effectivelyPrecedes(user, moveCall))
      return false;

    // For ops that produce a derived pointer, the result might outlive the
    // operation itself via subsequent uses; recurse to ensure the derived
    // pointer's uses also all precede the move.
    if (mlir::isa<cir::GetMemberOp, cir::CastOp, cir::BaseClassAddrOp>(user)) {
      if (user->getNumResults() != 1)
        return false;
      if (!allUsesSafeBeforeMove(user->getResult(0), moveCall, visited,
                                 depth + 1))
        return false;
    }
  }
  return true;
}

} // namespace cir
