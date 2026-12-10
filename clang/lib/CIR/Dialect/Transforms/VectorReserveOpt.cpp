//===- VectorReserveOpt.cpp - Eliminate capacity checks after reserve
//------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "VectorReserveOpt.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/Basic/OperatorKinds.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/Statistic.h"

#define DEBUG_TYPE "cir-vector-reserve-opt"
// NOTE: counters are ALWAYS_ENABLED_STATISTIC (not plain
// STATISTIC) so they keep counting on the shipping/release (NDEBUG) toolchain
// where plain STATISTIC is a no-op. The opportunity-analysis pipeline
// serializes these aggregates, so they must survive on release.
//
// Scope note: this pass implements TWO transforms —
// capacity-check-elimination and reserve auto-insert. BOTH transforms are now
// fully instrumented: every candidate bumps exactly one
// ALWAYS_ENABLED_STATISTIC counter (an applied XOR one per-reason reject) and
// routes its applied/missed remark through the canonical
// cir::emitOptimizationRemark{,Missed} helpers with an OptRejectReason so the
// [fundamental]/[addressable] marker is emitted. See CIRPassRemarks.h for the
// reason->category table.
ALWAYS_ENABLED_STATISTIC(
    NumVRCapacityChecksEliminated,
    "vector-reserve-opt: capacity checks eliminated (straight-line)");
ALWAYS_ENABLED_STATISTIC(
    NumVRCapacityChecksEliminatedInLoop,
    "vector-reserve-opt: capacity checks eliminated inside provably-safe "
    "for-loops");
ALWAYS_ENABLED_STATISTIC(
    NumVRRejectedInitialSizeUnknown,
    "vector-reserve-opt: rejected — vector initial size unknown when "
    "reserve() was called");
ALWAYS_ENABLED_STATISTIC(
    NumVRRejectedPushExceedsReserve,
    "vector-reserve-opt: rejected — observed push count exceeds the "
    "reserve() argument");
ALWAYS_ENABLED_STATISTIC(
    NumVRRejectedCapacityInvalidated,
    "vector-reserve-opt: rejected — vector capacity invalidated by an "
    "intervening op");
ALWAYS_ENABLED_STATISTIC(
    NumVRReserveInserted,
    "vector-reserve-opt: reserve(N) auto-inserted before a push_back loop "
    "(applied)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedNoReserveFunc,
    "vector-reserve-opt: auto-reserve rejected — reserve() not "
    "instantiated in this TU");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedNoSizeFunc,
    "vector-reserve-opt: auto-reserve rejected — source vector::size() "
    "not instantiated in this TU (range_for/size_bound)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedTripUnknown,
    "vector-reserve-opt: auto-reserve rejected — trip count not known at "
    "loop entry (opaque bound)");
// Split the fundamental sub-reasons out of the opaque-bound
// trip-count bucket above.
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedSelfGrowth,
    "vector-reserve-opt: auto-reserve rejected — loop iterates/bounds over "
    "the push-target vector itself (self-growth)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedNonCanonicalIV,
    "vector-reserve-opt: auto-reserve rejected — non-canonical induction "
    "variable (not count-up from 0 by 1)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedNotEmpty,
    "vector-reserve-opt: auto-reserve rejected — vector not provably "
    "empty at loop entry");
// The retired NumVRAutoReserveRejectedConditionalPush lumped
// three distinct push shapes; split into per-shape counters so the
// fundamental/addressable split is exact.
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedPushAcrossLoops,
    "vector-reserve-opt: auto-reserve rejected — push_back to this vector "
    "spread across multiple loops (addressable: reserve sum of trips)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedMultiPush,
    "vector-reserve-opt: auto-reserve rejected — more than one push_back per "
    "iteration (addressable: reserve k*N)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedNotOncePerIter,
    "vector-reserve-opt: auto-reserve rejected — push_back not once per "
    "iteration (nested loop, switch, user try/catch, or outside loop body)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedNestedLoop,
    "vector-reserve-opt: auto-reserve rejected — push_back loop is nested "
    "inside another loop");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedOtherRealloc,
    "vector-reserve-opt: auto-reserve rejected — another reallocating op "
    "(insert/resize/assign/reserve) on the vector in the loop");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedCountMaterialize,
    "vector-reserve-opt: auto-reserve rejected — could not materialize "
    "the reserve count expression");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedBelowThreshold,
    "vector-reserve-opt: auto-reserve rejected — constant trip count "
    "below min-N threshold");
ALWAYS_ENABLED_STATISTIC(
    NumVRReserveInsertedUpperBound,
    "vector-reserve-opt: reserve(N) auto-inserted as an UPPER BOUND "
    "before a loop with a conditional push_back (applied)");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedUpperBoundCap,
    "vector-reserve-opt: conditional-push auto-reserve rejected — "
    "constant trip count above the upper-bound cap");
ALWAYS_ENABLED_STATISTIC(
    NumVRAutoReserveRejectedUpperBoundInvariant,
    "vector-reserve-opt: conditional-push auto-reserve rejected — runtime "
    "invariant bound (unbounded over-reservation)");
// Container widening beyond std::vector.
ALWAYS_ENABLED_STATISTIC(
    NumVRHashContainerCandidates,
    "vector-reserve-opt: rejected — hash container (F14) reserve()+insert; "
    "reserve prevents a rehash, not a regrow (different transform)");
ALWAYS_ENABLED_STATISTIC(
    NumVRRejectedShapeUnsupported,
    "vector-reserve-opt: rejected — push within reserved capacity, but the "
    "container's push_back body is not a rewritable capacity-check if");
ALWAYS_ENABLED_STATISTIC(
    NumVRRejectedGrowthCalleeUnrecognized,
    "vector-reserve-opt: rejected — capacity-check if found but its slow-path "
    "callee is not a known growth function");

/// Minimum constant trip count worth auto-reserving. Tiny loops don't justify
/// a reserve() call. Only applied to the `const` class (the only one with a
/// statically-known N here).
static constexpr int64_t kAutoReserveMinConstN = 4;

/// Upper-bound (conditional-push) auto-reserve is a MEMORY heuristic: reserve
/// the trip count N as an upper bound (reserve >= actual pushes is always
/// correct; the only cost is over-reservation when few iterations push). For a
/// compile-time-constant N we cap the element count so a large const loop that
/// rarely pushes cannot force a huge speculative allocation. range_for /
/// size_bound are always allowed (N tracks a source container that already
/// holds N elements). A runtime invariant bound is rejected (over-reservation
/// is unbounded at compile time). Cap is in ELEMENTS (not bytes).
static constexpr int64_t kAutoReserveUpperBoundConstCap = 4096;

/// Check if a DeclContext is a namespace with the given name at the
/// translation-unit level (handles inline namespaces).
static bool isInNamespaceNamed(const clang::DeclContext *DC,
                               llvm::StringRef nsName) {
  if (!DC || !DC->isNamespace())
    return false;
  const auto *ND = clang::cast<clang::NamespaceDecl>(DC);
  if (ND->isInline())
    return isInNamespaceNamed(ND->getParent(), nsName);
  if (!ND->getParent()->getRedeclContext()->isTranslationUnit())
    return false;
  const clang::IdentifierInfo *II = ND->getIdentifier();
  return II && II->getName() == nsName;
}

/// Classify a record decl into a container family this pass knows about.
///
/// This was widened beyond std::vector. The families differ in
/// ways that MATTER for correctness, so they are classified rather than
/// lumped into one boolean:
///
///   * Sequence containers with a `reserve(n)` that guarantees `capacity >= n`
///     and a `push_back`/`emplace_back` whose slow path only runs when that
///     capacity is exhausted. For these, "reserve(N) then <=N pushes on a
///     provably-empty vector" makes the per-push capacity branch dead. That is
///     the whole premise of the pass, and it holds identically for
///     std::vector, llvm::SmallVector, folly::fbvector and folly::small_vector.
///
///   * Hash containers (folly::F14*). `reserve(n)` there prevents a REHASH,
///     and insert/emplace must hash and probe regardless — there is no dead
///     capacity branch. Recognized ONLY so the population can be counted and
///     rejected explicitly; never transformed. See VrContainerHashNotSequence.
///
/// `basic_string` is deliberately NOT included: its growth entry points
/// (`__grow_by_and_replace`, `__grow_by_without_replace`) are shared with
/// append/replace/resize, so a "no-grow" clone of push_back would be reachable
/// from paths this pass has not proven anything about. The string idiom needs
/// handling on its own terms.
enum class ContainerFlavor {
  StdVector,
  LlvmSmallVector,
  FollyFbVector,
  FollySmallVector,
  FollyF14, // hash container: counted, never transformed.
};

/// True for the families whose capacity branch this pass may eliminate.
static bool isSequenceFlavor(ContainerFlavor f) {
  return f != ContainerFlavor::FollyF14;
}

static std::optional<ContainerFlavor>
classifyContainerFlavor(cir::ASTRecordDeclInterface recordDecl) {
  if (!recordDecl)
    return std::nullopt;

  llvm::StringRef className = recordDecl.getName();

  const clang::RecordDecl *rawDecl = recordDecl.getRawDecl();
  if (!rawDecl)
    return std::nullopt;

  // std::vector — but NOT std::vector<bool>.
  //
  // The bit-packed specialization stores proxy references over words, so its
  // push_back/emplace_back has no ordinary "is there room?" branch guarding a
  // growth call, and there is nothing for this pass to elide. Rejecting it
  // HERE rather than letting it fail later at clone time matters for two
  // reasons (found by an audit, which caught exactly three of these in one
  // `collectArray<bool>`):
  //
  //   * it stops `cir.vector_capacity_guaranteed` being stamped on a call we
  //     cannot reason about. Nothing consumes that attribute today, so this is
  //     not a miscompile — but it is a trap primed for whoever starts.
  //   * it keeps the counters honest. Reaching the clone step and failing
  //     books the site as VrContainerShapeUnsupported, which is classified
  //     *addressable* ("a current implementation limit we could lift").
  //     vector<bool> is not liftable — it is a different data structure — so
  //     counting it there overstates the addressable pool.
  if (recordDecl.isInStdNamespace() && className == "vector") {
    if (const auto *spec =
            clang::dyn_cast<clang::ClassTemplateSpecializationDecl>(rawDecl)) {
      const auto &args = spec->getTemplateArgs();
      if (args.size() > 0 &&
          args[0].getKind() == clang::TemplateArgument::Type &&
          args[0].getAsType()->isBooleanType())
        return std::nullopt;
    }
    return ContainerFlavor::StdVector;
  }

  const clang::DeclContext *dc = rawDecl->getDeclContext();

  // llvm::SmallVector / SmallVectorImpl / SmallVectorTemplateBase
  if (className == "SmallVector" || className == "SmallVectorImpl" ||
      className == "SmallVectorTemplateBase") {
    if (isInNamespaceNamed(dc, "llvm"))
      return ContainerFlavor::LlvmSmallVector;
    return std::nullopt;
  }

  if (!isInNamespaceNamed(dc, "folly"))
    return std::nullopt;

  // folly::fbvector — push_back/emplace_back are shaped exactly like
  // std::vector's: `if (e_ != z_) { construct } else { emplace_back_aux(...)
  // }`.
  if (className == "fbvector")
    return ContainerFlavor::FollyFbVector;

  // folly::small_vector — inline storage, then a heap growth check. The bound
  // is still "reserve(n) => capacity >= n", but the BODY shape differs; see
  // isGrowthInThenBranch/createNoCheckClone.
  if (className == "small_vector")
    return ContainerFlavor::FollySmallVector;

  // folly F14 hash containers.
  if (className.starts_with("F14") &&
      (className.ends_with("Map") || className.ends_with("Set")))
    return ContainerFlavor::FollyF14;

  return std::nullopt;
}

/// Check if a record decl is a sequence container whose capacity check this
/// pass may eliminate. Hash containers deliberately return false here — they
/// are handled (and rejected) on the counting path only.
static bool isVectorLikeRecord(cir::ASTRecordDeclInterface recordDecl) {
  auto flavor = classifyContainerFlavor(recordDecl);
  return flavor && isSequenceFlavor(*flavor);
}

/// Check if the call's callee is a method of a vector-like container.
bool VectorReserveOptPass::isStdVectorMethod(cir::CallOp call) {
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      calleeFunc.getAstAttr());
  if (!methodDecl)
    return false;

  return isVectorLikeRecord(methodDecl.getParent());
}

/// Check if the call is a vector-like constructor (default or otherwise).
static bool isVectorLikeConstructor(cir::CallOp call,
                                    mlir::SymbolTable &symTable,
                                    bool &isDefault) {
  auto calleeFunc = call.getDirectCallee(symTable);
  if (!calleeFunc)
    return false;

  auto ctorDecl =
      mlir::dyn_cast_if_present<cir::ASTCXXConstructorDeclInterface>(
          calleeFunc.getAstAttr());
  if (!ctorDecl)
    return false;

  auto methodDecl =
      mlir::cast<cir::ASTCXXMethodDeclInterface>(calleeFunc.getAstAttr());
  auto recordDecl = methodDecl.getParent();
  if (!isVectorLikeRecord(recordDecl))
    return false;

  isDefault = ctorDecl.isDefaultConstructor();
  return true;
}

/// Check if the call is a vector-like destructor.
static bool isVectorLikeDestructor(cir::CallOp call,
                                   mlir::SymbolTable &symTable) {
  auto calleeFunc = call.getDirectCallee(symTable);
  if (!calleeFunc)
    return false;

  auto dtorDecl = mlir::dyn_cast_if_present<cir::ASTCXXDestructorDeclInterface>(
      calleeFunc.getAstAttr());
  if (!dtorDecl)
    return false;

  auto methodDecl =
      mlir::cast<cir::ASTCXXMethodDeclInterface>(calleeFunc.getAstAttr());
  return isVectorLikeRecord(methodDecl.getParent());
}

/// Classify a call as a known vector method.
VectorReserveOptPass::VectorMethodKind
VectorReserveOptPass::classifyCall(cir::CallOp call) {
  // Check for constructor/destructor first (they don't have AST call expr
  // attributes with isMemberCallTo).
  bool isDefaultCtor = false;
  if (isVectorLikeConstructor(call, *symTable, isDefaultCtor))
    return isDefaultCtor ? VectorMethodKind::DefaultConstructor
                         : VectorMethodKind::Invalidating;
  if (isVectorLikeDestructor(call, *symTable))
    return VectorMethodKind::Destructor;

  auto astAttr = call.getAstAttr();
  if (!astAttr)
    return VectorMethodKind::Unknown;

  if (!isStdVectorMethod(call))
    return VectorMethodKind::Unknown;

  if (astAttr.isMemberCallTo("reserve"))
    return VectorMethodKind::Reserve;
  if (astAttr.isMemberCallTo("push_back"))
    return VectorMethodKind::PushBack;
  if (astAttr.isMemberCallTo("emplace_back"))
    return VectorMethodKind::EmplaceBack;
  if (astAttr.isMemberCallTo("clear"))
    return VectorMethodKind::Clear;
  if (astAttr.isMemberCallTo("pop_back"))
    return VectorMethodKind::PopBack;

  // Invalidating methods.
  if (astAttr.isMemberCallTo("insert") || astAttr.isMemberCallTo("erase") ||
      astAttr.isMemberCallTo("resize") ||
      astAttr.isMemberCallTo("shrink_to_fit") ||
      astAttr.isMemberCallTo("swap") || astAttr.isMemberCallTo("assign"))
    return VectorMethodKind::Invalidating;

  // Read-only methods that do not modify capacity.
  if (astAttr.isMemberCallTo("size") || astAttr.isMemberCallTo("capacity") ||
      astAttr.isMemberCallTo("empty") || astAttr.isMemberCallTo("data") ||
      astAttr.isMemberCallTo("begin") || astAttr.isMemberCallTo("end") ||
      astAttr.isMemberCallTo("front") || astAttr.isMemberCallTo("back") ||
      astAttr.isMemberCallTo("at") || astAttr.isMemberCallTo("operator[]"))
    return VectorMethodKind::ReadOnly;

  return VectorMethodKind::Unknown;
}

/// Resolve the 'this' pointer of a vector method call to a vector alloca.
/// Returns null if the pointer cannot be uniquely resolved.
mlir::Value VectorReserveOptPass::resolveVectorAlloca(cir::CallOp call,
                                                      PointsToAnalysis &pta) {
  if (call.getNumOperands() == 0)
    return nullptr;

  mlir::Value thisPtr = call.getOperand(0);
  auto it = pta.valPointsTo.find(thisPtr);
  if (it == pta.valPointsTo.end())
    return nullptr;

  const auto &pointsTo = it->second;

  // Must be a singleton set pointing to a known alloca (not unknown).
  if (pointsTo.size() != 1)
    return nullptr;

  mlir::Value target = *pointsTo.begin();
  if (target == pta.unknown())
    return nullptr;

  // We don't check pta.escaped() here because PTA's flow-insensitive escape
  // analysis marks any alloca passed to a method call (like push_back) as
  // escaped. Instead, we rely on the knownLocalConstruction flag in
  // VectorCapacityState to ensure we only optimize locally default-constructed
  // vectors.

  return target;
}

/// Try to extract a constant integer value from an mlir::Value.
std::optional<int64_t> VectorReserveOptPass::getConstantInt(mlir::Value val) {
  if (!val)
    return std::nullopt;

  auto defOp = val.getDefiningOp();
  if (!defOp)
    return std::nullopt;

  if (auto constOp = mlir::dyn_cast<cir::ConstantOp>(defOp)) {
    if (auto intAttr = mlir::dyn_cast<cir::IntAttr>(constOp.getValue())) {
      return intAttr.getValue().getSExtValue();
    }
  }

  // Also try to look through a load from an alloca that was stored with a
  // constant. This is common for loop bounds like `int n = 10; ... i < n`.
  // For simplicity, skip this for now and rely on SSA value identity.

  return std::nullopt;
}

/// Try to trace a value back to the alloca it was loaded from.
/// Returns the alloca Value if the value is a load from a unique alloca.
/// Looks through casts (e.g., int-to-size_t conversions) to find the
/// underlying load.
static mlir::Value traceToAlloca(mlir::Value val, PointsToAnalysis &pta) {
  if (!val)
    return nullptr;

  // Look through casts to find the underlying value.
  mlir::Value current = val;
  for (int depth = 0; depth < 4; ++depth) {
    auto defOp = current.getDefiningOp();
    if (!defOp)
      return nullptr;

    if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(defOp)) {
      mlir::Value addr = loadOp.getAddr();
      auto it = pta.valPointsTo.find(addr);
      if (it != pta.valPointsTo.end() && it->second.size() == 1) {
        mlir::Value target = *it->second.begin();
        if (target != pta.unknown())
          return target;
      }
      // Even without PTA, the load address itself might be an alloca.
      if (addr.getDefiningOp() &&
          mlir::isa<cir::AllocaOp>(addr.getDefiningOp()))
        return addr;
      return nullptr;
    }

    // Look through integral casts (e.g., int -> size_t).
    if (auto castOp = mlir::dyn_cast<cir::CastOp>(defOp)) {
      if (castOp.getKind() == cir::CastKind::integral) {
        current = castOp.getSrc();
        continue;
      }
    }

    return nullptr;
  }

  return nullptr;
}

/// Check if two values represent the same underlying storage
/// (same SSA value, or both load from the same alloca).
static bool isSameValue(mlir::Value a, mlir::Value b, PointsToAnalysis &pta) {
  if (a == b)
    return true;

  // Check if both values are loads from the same alloca.
  mlir::Value allocaA = traceToAlloca(a, pta);
  mlir::Value allocaB = traceToAlloca(b, pta);
  if (allocaA && allocaB && allocaA == allocaB)
    return true;

  return false;
}

/// Get the reserve amount from a reserve call.
/// The reserve amount is the second argument (after 'this').
static mlir::Value getReserveArg(cir::CallOp call) {
  // reserve(this, n) -> n is operand 1.
  if (call.getNumOperands() >= 2)
    return call.getOperand(1);
  return nullptr;
}

/// Check if a call might modify a tracked vector through aliasing.
static bool callMayModifyVector(cir::CallOp call, mlir::Value vectorAlloca,
                                PointsToAnalysis &pta) {
  // If the call takes the vector pointer (or an alias) as an argument,
  // it may modify the vector.
  for (auto operand : call.getOperands()) {
    // A clamped set no longer names its members, so `contains` answering false
    // means "we threw the names away", not "the vector is not among them".
    if (pta.valSetClamped(operand))
      return true;
    // Same for no answer at all. A POINTER operand the analysis never reasoned
    // about -- because it surrendered on this function, or on the module --
    // may be the vector; `contains` on the empty set it hands back says only
    // that nothing was proven. Restricted to pointers because a scalar
    // argument (`reserve(this, n)`) has no points-to entry and never will, and
    // cannot alias the vector either.
    if (mlir::isa<cir::PointerType>(operand.getType()) &&
        !pta.hasEvidenceFor(operand))
      return true;
    auto it = pta.valPointsTo.find(operand);
    if (it == pta.valPointsTo.end())
      continue;
    if (it->second.contains(vectorAlloca))
      return true;
    // The callee can also reach the vector through memory the operand points
    // to: a lambda closure that captured the vector by reference is passed as
    // `this`, and only the closure's field holds the vector's address. Walk
    // what the pointed-to objects may hold, transitively.
    llvm::SmallVector<mlir::Value> work(it->second.begin(), it->second.end());
    llvm::SmallPtrSet<void *, 16> seen;
    while (!work.empty()) {
      mlir::Value obj = work.pop_back_val();
      if (!seen.insert(obj.getAsOpaquePointer()).second)
        continue;
      if (obj == vectorAlloca || pta.memSetClamped(obj))
        return true;
      auto memIt = pta.memPointsTo.find(obj);
      if (memIt != pta.memPointsTo.end())
        work.append(memIt->second.begin(), memIt->second.end());
    }
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Phase 1: auto-insert reserve(N) before push_back loops (helpers).
//
// Candidate identification (the trip classifier: const / invariant /
// range_for / size_bound, empty-at-entry, self-growth exclusion) drives the
// auto-insert transform. The per-reason ALWAYS_ENABLED_STATISTIC counters +
// categorized missed remarks (surfaced app-wide via
// -fclangir-opt-evaluate-only) size the opportunity that this transform
// captures. All correctness gates from the design memo are enforced before any
// IR is mutated.
//===----------------------------------------------------------------------===//

/// Resolve a value to the alloca it ultimately refers to, looking through
/// cir.cast and cir.base_class_addr (derived-to-base). Syntactic (no PTA).
static cir::AllocaOp getUnderlyingAllocaSyn(mlir::Value val) {
  for (int depth = 0; depth < 4 && val; ++depth) {
    if (auto alloca = val.getDefiningOp<cir::AllocaOp>())
      return alloca;
    if (auto bca = val.getDefiningOp<cir::BaseClassAddrOp>()) {
      val = bca.getDerivedAddr();
      continue;
    }
    if (auto cast = val.getDefiningOp<cir::CastOp>()) {
      val = cast.getSrc();
      continue;
    }
    break;
  }
  return {};
}

/// Look through cir.cast chains to the underlying value.
static mlir::Value stripCastsV(mlir::Value v) {
  while (v)
    if (auto c = v.getDefiningOp<cir::CastOp>())
      v = c.getSrc();
    else
      break;
  return v;
}

/// call.getAstAttr().isMemberCallTo(name) convenience.
static bool isCallToMemberName(cir::CallOp call, llvm::StringRef name) {
  auto attr = call.getAstAttr();
  return attr && attr.isMemberCallTo(name);
}

/// Check if a call resolves to an overloaded operator of the given kind.
static bool isOverloadedOperatorCallV(cir::CallOp call,
                                      mlir::SymbolTable &symTable,
                                      clang::OverloadedOperatorKind opKind) {
  auto calleeFunc = call.getDirectCallee(symTable);
  if (!calleeFunc)
    return false;
  auto fnDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      calleeFunc.getAstAttr());
  if (!fnDecl || !fnDecl.isOverloadedOperator())
    return false;
  return fnDecl.getDeclName().getCXXOverloadedOperator() == opKind;
}

/// True iff `op` is nested inside a CIR loop.
static cir::LoopOpInterface getEnclosingLoopV(mlir::Operation *op) {
  return op->getParentOfType<cir::LoopOpInterface>();
}

/// True iff `op` is contained (transitively) within `loop`'s regions.
static bool loopContainsV(cir::LoopOpInterface loop, mlir::Operation *op) {
  mlir::Operation *loopOp = loop.getOperation();
  for (mlir::Operation *p = op; p; p = p->getParentOp())
    if (p == loopOp)
      return true;
  return false;
}

/// True iff SSA value `v` is defined outside all of `loop`'s regions (i.e.
/// available at loop entry).
static bool isDefinedOutsideLoopV(mlir::Value v, cir::LoopOpInterface loop) {
  mlir::Operation *loopOp = loop.getOperation();
  mlir::Region *defRegion = nullptr;
  if (mlir::Operation *def = v.getDefiningOp())
    defRegion = def->getParentRegion();
  else if (auto ba = mlir::dyn_cast<mlir::BlockArgument>(v))
    defRegion = ba.getOwner()->getParent();
  if (!defRegion)
    return false;
  for (mlir::Region *r = defRegion; r; r = r->getParentRegion())
    if (r->getParentOp() == loopOp)
      return false;
  return true;
}

/// True iff a cir.store inside `loop` writes to the same alloca as `addr`.
/// Conservative: unresolved addr -> true (blocks an invariant classification).
static bool hasStoreInsideLoopV(mlir::Value addr, cir::LoopOpInterface loop) {
  auto myAlloca = getUnderlyingAllocaSyn(addr);
  if (!myAlloca)
    return true;
  bool found = false;
  loop->walk([&](cir::StoreOp st) {
    if (found)
      return;
    if (auto a = getUnderlyingAllocaSyn(st.getAddr()))
      if (a.getOperation() == myAlloca.getOperation())
        found = true;
  });
  return found;
}

/// Self-growth safety resolver: determine whether the source/sized container
/// `v` is a DIFFERENT object from the push-target local alloca `target`.
///
/// Returns:
///   +1  definitely distinct  -> safe to treat as range_for / size_bound.
///    0  definitely the same   -> self-growth hazard, reject.
///   -1  cannot determine      -> reject (fail safe).
///
/// Follows cir.cast / cir.base_class_addr (via getUnderlyingAllocaSyn, which is
/// cast-aware), member/element/stride sub-object accessors (cir.get_member,
/// cir.get_runtime_member, cir.get_element, cir.ptr_stride), and a single
/// uniquely-stored pointer-slot hop (e.g. `__range1` holding `&src`, or a
/// reference param spilled to a `.addr` slot). A chain that terminates at a
/// function/region BlockArgument is definitively distinct from `target`,
/// because `target` is a freshly default-constructed local whose storage cannot
/// alias a pointer that entered the frame from outside.
///
/// Sub-object rule (the range-for-over-member fix): `target` is gated to be a
/// WHOLE fresh local vector alloca, so it can never itself be a member/element
/// of another object. Hence a container reached via a member/element/stride
/// accessor is distinct from `target` unless its BASE resolves to the target
/// alloca (conservatively treated as self-growth). E.g. `this->member`,
/// `this->a.b`, `obj.field`, a base-class member — all distinct from a fresh
/// local. Anything we cannot resolve to a concrete alloca / block argument /
/// sub-object base yields -1 so the caller rejects rather than guessing.
static int containerVsTarget(mlir::Value v, cir::AllocaOp target,
                             int depth = 0) {
  if (!v || !target || depth > 8)
    return -1;
  if (auto a = getUnderlyingAllocaSyn(v))
    return a.getOperation() == target.getOperation() ? 0 : +1;
  mlir::Value s = stripCastsV(v);
  if (mlir::isa<mlir::BlockArgument>(s))
    return +1; // an incoming argument is distinct from a fresh local.
  mlir::Operation *def = s.getDefiningOp();
  if (!def)
    return -1;
  // Derived-to-base pointer adjustment: recurse on the derived address (a base
  // subobject of `derived` is distinct from the target unless `derived` is).
  if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(def))
    return containerVsTarget(bca.getDerivedAddr(), target, depth + 1);
  // Sub-object accessors: recurse on the base object. The container is a
  // member/element of `base`; it is distinct from the (whole-object) target
  // unless `base` is itself the target.
  if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(def))
    return containerVsTarget(gm.getAddr(), target, depth + 1);
  if (auto grm = mlir::dyn_cast<cir::GetRuntimeMemberOp>(def))
    return containerVsTarget(grm.getAddr(), target, depth + 1);
  if (auto ge = mlir::dyn_cast<cir::GetElementOp>(def))
    return containerVsTarget(ge.getBase(), target, depth + 1);
  if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(def))
    return containerVsTarget(ps.getBase(), target, depth + 1);
  // Pointer-slot hop: a load from a slot written exactly once.
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    auto addrAlloca = getUnderlyingAllocaSyn(ld.getAddr());
    if (!addrAlloca)
      return -1;
    cir::StoreOp uniqueStore;
    unsigned n = 0;
    for (mlir::Operation *u : addrAlloca.getOperation()->getUsers())
      if (auto st = mlir::dyn_cast<cir::StoreOp>(u))
        if (auto a = getUnderlyingAllocaSyn(st.getAddr()))
          if (a.getOperation() == addrAlloca.getOperation()) {
            uniqueStore = st;
            ++n;
          }
    if (n == 1 && uniqueStore)
      return containerVsTarget(uniqueStore.getValue(), target, depth + 1);
  }
  return -1;
}

/// True iff the iterator stored at `iterAlloca` is advanced inside `loop`.
static bool isIterAdvancedInLoopV(cir::AllocaOp iterAlloca,
                                  cir::LoopOpInterface loop) {
  mlir::Operation *loopOp = loop.getOperation();
  bool advanced = false;
  loop->walk([&](cir::StoreOp st) {
    if (advanced)
      return;
    auto a = getUnderlyingAllocaSyn(stripCastsV(st.getAddr()));
    if (!a || a.getOperation() != iterAlloca.getOperation())
      return;
    if (auto call = st.getValue().getDefiningOp<cir::CallOp>())
      if (isCallToMemberName(call, "end") || isCallToMemberName(call, "begin"))
        return; // end/begin re-init, not an advance
    advanced = true;
  });
  if (advanced)
    return true;
  for (mlir::Operation *u : iterAlloca.getOperation()->getUsers()) {
    if (advanced)
      break;
    auto call = mlir::dyn_cast<cir::CallOp>(u);
    if (!call || call.getNumOperands() == 0)
      continue;
    auto a = getUnderlyingAllocaSyn(call.getOperand(0));
    if (!a || a.getOperation() != iterAlloca.getOperation())
      continue;
    for (mlir::Operation *p = call.getOperation(); p; p = p->getParentOp())
      if (p == loopOp) {
        advanced = true;
        break;
      }
  }
  return advanced;
}

/// If `iterAlloca` (the loop's end/comparison iterator) was initialized from a
/// begin()/end() call, return that call (through cast store addresses). The
/// initializing store may live before the loop (range-for hoists end() into
/// __end1) or inside the cond region (explicit begin()..end() loop). Sets
/// `derived` true iff such an init was found.
static cir::CallOp endInitCall(cir::AllocaOp iterAlloca,
                               cir::LoopOpInterface loop, bool &derived) {
  derived = false;
  mlir::Operation *scope = loop.getOperation()->getParentOp();
  if (!scope)
    scope = loop.getOperation();
  cir::CallOp result;
  scope->walk([&](cir::StoreOp st) {
    if (derived)
      return;
    auto a = getUnderlyingAllocaSyn(stripCastsV(st.getAddr()));
    if (!a || a.getOperation() != iterAlloca.getOperation())
      return;
    auto call = st.getValue().getDefiningOp<cir::CallOp>();
    if (!call || call.getNumOperands() == 0)
      return;
    if (isCallToMemberName(call, "end") || isCallToMemberName(call, "begin")) {
      derived = true;
      result = call;
    }
  });
  return result;
}

/// Safely compare a named-decl interface's name to `expected`. NamedDecl::
/// getName() asserts unless the DeclarationName is a plain identifier, so guard
/// against operators / constructors / destructors / conversion functions (whose
/// names are NOT identifiers) before comparing.
template <typename NamedIface>
static bool declNameIs(NamedIface iface, llvm::StringRef expected) {
  if (!iface)
    return false;
  clang::DeclarationName dn = iface.getDeclName();
  return dn.isIdentifier() && iface.getName() == expected;
}

/// Get the container RecordDecl for a container-method call (via the callee's
/// method decl parent), together with its family. Returns nullptr if the
/// callee is not a method of a container this pass knows about.
///
/// This used to hard-code `std::vector`, which meant the
/// auto-reserve half recognized strictly less than the capacity-elision half
/// (the latter already carried llvm::SmallVector via isVectorLikeRecord). Both
/// halves now go through classifyContainerFlavor.
static const clang::RecordDecl *
getSequenceContainerRecordDecl(cir::CallOp call, mlir::SymbolTable &symTable,
                               ContainerFlavor *flavorOut = nullptr) {
  auto calleeFunc = call.getDirectCallee(symTable);
  if (!calleeFunc)
    return nullptr;
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      calleeFunc.getAstAttr());
  if (!methodDecl)
    return nullptr;
  auto rec = methodDecl.getParent();
  if (!rec)
    return nullptr;
  auto flavor = classifyContainerFlavor(rec);
  if (!flavor || !isSequenceFlavor(*flavor))
    return nullptr;
  if (flavorOut)
    *flavorOut = *flavor;
  return rec.getRawDecl();
}

void VectorReserveOptPass::buildVectorMethodMaps() {
  reserveFuncMap.clear();
  sizeFuncMap.clear();
  theModule.walk([&](cir::FuncOp fn) {
    auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
        fn.getAstAttr());
    if (!methodDecl)
      return;
    auto rec = methodDecl.getParent();
    if (!rec)
      return;
    // Was std::vector-only, so auto-reserve could never
    // materialize a reserve() call for any other container family.
    auto flavor = classifyContainerFlavor(rec);
    if (!flavor || !isSequenceFlavor(*flavor))
      return;
    const clang::RecordDecl *rd = rec.getRawDecl();
    if (!rd)
      return;
    if (declNameIs(methodDecl, "reserve")) {
      // Prefer a definition over a mere declaration if both appear.
      auto it = reserveFuncMap.find(rd);
      if (it == reserveFuncMap.end() || it->second.isDeclaration())
        reserveFuncMap[rd] = fn;
    } else if (declNameIs(methodDecl, "size")) {
      auto it = sizeFuncMap.find(rd);
      if (it == sizeFuncMap.end() || it->second.isDeclaration())
        sizeFuncMap[rd] = fn;
    }
  });
}

/// Verify the loop is a canonical count-up over induction var `ivAddr`: it is
/// initialized to constant 0 before the loop and incremented by exactly 1 in
/// the step region. This makes the integer-cmp trip count `i < bound` equal to
/// `bound` (soundness: reserve(bound) >= actual push count). Non-canonical
/// forms (non-zero init, non-unit step, no step region) are conservatively
/// rejected so we never under-reserve. Not needed for range_for (begin..end
/// iterates exactly size() times regardless of numeric init/step).
static bool isCanonicalCountUpLoop(cir::LoopOpInterface loop,
                                   mlir::Value ivAddr) {
  auto ivAlloca = getUnderlyingAllocaSyn(ivAddr);
  if (!ivAlloca)
    return false;

  // init: a store of constant 0 to ivAlloca before (outside) the loop.
  bool initZero = false;
  mlir::Operation *scope = loop.getOperation()->getParentOp();
  if (!scope)
    return false;
  scope->walk([&](cir::StoreOp st) {
    if (initZero)
      return;
    if (loopContainsV(loop, st.getOperation()))
      return; // must dominate the loop, i.e. be outside it.
    auto a = getUnderlyingAllocaSyn(stripCastsV(st.getAddr()));
    if (!a || a.getOperation() != ivAlloca.getOperation())
      return;
    if (auto c = st.getValue().getDefiningOp<cir::ConstantOp>())
      if (auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue()))
        if (ia.getValue().getSExtValue() == 0)
          initZero = true;
  });
  if (!initZero)
    return false;

  // step: a +1 update to ivAlloca in the step region.
  mlir::Region *step = loop.maybeGetStep();
  if (!step)
    return false;
  bool unitInc = false;
  step->walk([&](cir::StoreOp st) {
    if (unitInc)
      return;
    auto a = getUnderlyingAllocaSyn(stripCastsV(st.getAddr()));
    if (!a || a.getOperation() != ivAlloca.getOperation())
      return;
    mlir::Value v = st.getValue();
    if (auto u = v.getDefiningOp<cir::UnaryOp>()) {
      if (u.getKind() == cir::UnaryOpKind::Inc)
        unitInc = true;
    } else if (auto b = v.getDefiningOp<cir::BinOp>()) {
      if (b.getKind() == cir::BinOpKind::Add)
        if (auto c = b.getRhs().getDefiningOp<cir::ConstantOp>())
          if (auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue()))
            if (ia.getValue().getSExtValue() == 1)
              unitInc = true;
    }
  });
  return unitInc;
}

VectorReserveOptPass::AutoReserveTripInfo
VectorReserveOptPass::classifyTripCount(cir::LoopOpInterface loop,
                                        cir::AllocaOp targetAlloca) {
  AutoReserveTripInfo info;
  mlir::Region &cond = loop.getCond();

  // (A) Iterator-comparison loops (range_for): condition is an operator!=/==
  // call between a begin/current iterator (advanced) and an invariant end.
  bool matchedRangeFor = false;
  cond.walk([&](cir::CallOp c) {
    if (matchedRangeFor)
      return;
    bool isCmpOperator =
        isOverloadedOperatorCallV(c, *symTable, clang::OO_ExclaimEqual) ||
        isOverloadedOperatorCallV(c, *symTable, clang::OO_EqualEqual);
    if (!isCmpOperator || c.getNumOperands() < 2)
      return;
    auto itA = getUnderlyingAllocaSyn(c.getOperand(0));
    auto itB = getUnderlyingAllocaSyn(c.getOperand(1));
    if (!itA || !itB)
      return;
    bool advA = isIterAdvancedInLoopV(itA, loop);
    bool advB = isIterAdvancedInLoopV(itB, loop);
    cir::AllocaOp endIter;
    if (advA && !advB)
      endIter = itB;
    else if (advB && !advA)
      endIter = itA;
    else
      return;
    bool derivedFromEndCall = false;
    cir::CallOp initCall = endInitCall(endIter, loop, derivedFromEndCall);
    bool endIsInvariant =
        derivedFromEndCall || isDefinedOutsideLoopV(endIter.getResult(), loop);
    if (!endIsInvariant)
      return;
    // Materialization: N = source.size(). Need (1) a size() callee for the
    // container's record and (2) a dominating container "this" pointer. The
    // begin()/end() init call is hoisted before the loop for range-for, so its
    // operand(0) dominates; only accept that case.
    if (!initCall || initCall.getNumOperands() == 0)
      return;
    if (initCall->getBlock() == nullptr)
      return;
    // The init call must be lexically outside the loop to dominate it.
    if (loopContainsV(loop, initCall.getOperation()))
      return;
    // Self-growth safety (fail closed): the iterated source container MUST be a
    // provably-different object from the push target. containerVsTarget returns
    // +1 only when definitely distinct; 0 (self-growth) or -1 (unresolvable)
    // both reject. Record self-growth (0) as its own
    // fundamental sub-reason; -1 falls through to the opaque-bound bucket.
    if (int cvt = containerVsTarget(initCall.getOperand(0), targetAlloca);
        cvt != +1) {
      if (cvt == 0)
        info.selfGrowth = true;
      return;
    }
    const clang::RecordDecl *rd =
        getSequenceContainerRecordDecl(initCall, *symTable);
    if (!rd)
      return;
    auto sizeIt = sizeFuncMap.find(rd);
    if (sizeIt == sizeFuncMap.end()) {
      // Positively matched a range_for over a distinct std::vector source, but
      // its size() is not instantiated in this TU -> cannot materialize N.
      info.sizeNotInstantiated = true;
      return;
    }
    info.kind = AutoReserveTripInfo::RangeFor;
    info.sizeCallee = sizeIt->second;
    info.containerThis = initCall.getOperand(0);
    matchedRangeFor = true;
  });
  if (info.kind != AutoReserveTripInfo::Unknown)
    return info;

  // (B) Integer cir.cmp loops: const / size_bound / invariant.
  cond.walk([&](cir::CmpOp cmp) {
    if (info.kind != AutoReserveTripInfo::Unknown)
      return;
    if (cmp.getKind() != cir::CmpOpKind::lt)
      return; // only i < bound is a safe trip count (see existing analysis).
    mlir::Value ops[2] = {cmp.getLhs(), cmp.getRhs()};
    for (int i = 0; i < 2; ++i) {
      mlir::Value bound = stripCastsV(ops[i]);
      mlir::Value other = stripCastsV(ops[1 - i]);

      mlir::Value ivAddr;
      if (auto ld = other.getDefiningOp<cir::LoadOp>())
        if (hasStoreInsideLoopV(ld.getAddr(), loop))
          ivAddr = ld.getAddr();
      if (!ivAddr)
        continue;

      // All integer-cmp classes assume `i` counts up from 0 by 1, so that the
      // trip count of `i < bound` equals `bound`. Reject otherwise (never
      // under-reserve). Record this as its own fundamental
      // sub-reason (a positively-recognized IV loop that just isn't canonical),
      // distinct from a genuinely opaque bound.
      if (!isCanonicalCountUpLoop(loop, ivAddr)) {
        info.nonCanonicalIV = true;
        continue;
      }

      // const bound.
      if (auto cst = bound.getDefiningOp<cir::ConstantOp>()) {
        if (auto ia = mlir::dyn_cast<cir::IntAttr>(cst.getValue())) {
          info.kind = AutoReserveTripInfo::Const;
          info.constVal = ia.getValue().getSExtValue();
          return;
        }
      }
      // size_bound: bound is c.size() on an invariant container != target.
      if (auto call = bound.getDefiningOp<cir::CallOp>()) {
        if (isCallToMemberName(call, "size") && call.getNumOperands() > 0) {
          mlir::Value container = call.getOperand(0);
          bool invariantContainer = false;
          mlir::Value reloadAddr;
          if (auto ld = container.getDefiningOp<cir::LoadOp>()) {
            invariantContainer = isDefinedOutsideLoopV(ld.getAddr(), loop) &&
                                 !hasStoreInsideLoopV(ld.getAddr(), loop);
            reloadAddr = ld.getAddr();
          } else {
            invariantContainer = isDefinedOutsideLoopV(container, loop);
          }
          // Self-growth safety (fail closed): the sized container must be a
          // provably-different object from the push target (+1); self-growth
          // (0) or unresolvable (-1) reject. Record
          // self-growth (0) as its own fundamental sub-reason.
          int cvt = containerVsTarget(container, targetAlloca);
          if (cvt == 0)
            info.selfGrowth = true;
          bool distinct = cvt == +1;
          if (invariantContainer && distinct) {
            const clang::RecordDecl *rd =
                getSequenceContainerRecordDecl(call, *symTable);
            auto sizeIt = rd ? sizeFuncMap.find(rd) : sizeFuncMap.end();
            if (rd && sizeIt != sizeFuncMap.end()) {
              info.kind = AutoReserveTripInfo::SizeBound;
              info.sizeCallee = sizeIt->second;
              info.containerAddr = reloadAddr; // null -> use containerThis
              info.containerThis = reloadAddr ? mlir::Value() : container;
              return;
            }
            if (rd) {
              // Positively matched `i < container.size()` on a distinct
              // std::vector, but its size() is not instantiated in this TU.
              info.sizeNotInstantiated = true;
            }
          }
          continue;
        }
      }
      // invariant bound: load of an addr defined outside & not stored inside,
      // or a value defined outside the loop. Restricted to UNSIGNED bounds:
      // a signed bound may be negative, in which case the loop runs 0 times but
      // reserve(bound-as-size_type) would request a huge allocation (memory
      // pessimization + spurious bad_alloc). Unsigned bounds are always >= 0
      // and equal the exact trip count for `i < n`.
      auto isUnsignedInt = [](mlir::Value v) {
        auto it = mlir::dyn_cast<cir::IntType>(v.getType());
        return it && it.isUnsigned();
      };
      if (auto ld = bound.getDefiningOp<cir::LoadOp>()) {
        if (isDefinedOutsideLoopV(ld.getAddr(), loop) &&
            !hasStoreInsideLoopV(ld.getAddr(), loop) && isUnsignedInt(bound)) {
          info.kind = AutoReserveTripInfo::Invariant;
          info.invariantAddr = ld.getAddr();
          return;
        }
        continue;
      }
      if (isDefinedOutsideLoopV(bound, loop) && isUnsignedInt(bound)) {
        info.kind = AutoReserveTripInfo::Invariant;
        info.invariantVal = bound;
        return;
      }
    }
  });
  return info;
}

void VectorReserveOptPass::insertAutoReserves(PointsToAnalysis &pta) {
  buildVectorMethodMaps();

  // Collect per-function candidates, then mutate IR after the walk so we don't
  // invalidate iterators.
  struct Candidate {
    cir::AllocaOp vectorAlloca;
    const clang::RecordDecl *recordDecl;
    cir::LoopOpInterface loop;
    cir::CallOp pushCall; // the single in-loop push_back/emplace_back.
    AutoReserveTripInfo trip;
    bool upperBound = false; // conditional push -> reserve N as an upper bound.
  };

  theModule.walk([&](cir::FuncOp func) {
    if (func.isDeclaration())
      return;

    // Per-alloca bookkeeping.
    llvm::DenseMap<mlir::Operation *, const clang::RecordDecl *> allocaRecord;
    llvm::DenseSet<mlir::Operation *> defaultConstructed;
    llvm::DenseSet<mlir::Operation *> ctorWithArgs;
    llvm::DenseSet<mlir::Operation *> hasReserve;
    // In-loop push_backs per alloca, and their enclosing loops.
    llvm::DenseMap<mlir::Operation *, llvm::SmallVector<cir::CallOp, 2>>
        inLoopPushes;
    llvm::DenseMap<mlir::Operation *, llvm::SmallPtrSet<mlir::Operation *, 2>>
        enclosingLoops;
    // Mutating member calls (for empty-at-entry) and any reallocating op.
    llvm::DenseMap<mlir::Operation *, llvm::SmallVector<mlir::Operation *, 4>>
        mutatingCalls;

    func.walk([&](cir::CallOp call) {
      const clang::RecordDecl *rd =
          getSequenceContainerRecordDecl(call, *symTable);
      if (!rd)
        return;
      if (call.getNumOperands() == 0)
        return;
      auto thisAlloca = getUnderlyingAllocaSyn(call.getOperand(0));
      if (!thisAlloca)
        return;
      mlir::Operation *a = thisAlloca.getOperation();
      allocaRecord[a] = rd;

      // Constructors.
      bool isDefaultCtor = false;
      if (isVectorLikeConstructor(call, *symTable, isDefaultCtor)) {
        if (isDefaultCtor)
          defaultConstructed.insert(a);
        else
          ctorWithArgs.insert(a);
        return;
      }

      bool isMutating = isCallToMemberName(call, "push_back") ||
                        isCallToMemberName(call, "emplace_back") ||
                        isCallToMemberName(call, "insert") ||
                        isCallToMemberName(call, "resize") ||
                        isCallToMemberName(call, "assign");
      if (isMutating)
        mutatingCalls[a].push_back(call.getOperation());

      if (isCallToMemberName(call, "reserve")) {
        hasReserve.insert(a);
      } else if (isCallToMemberName(call, "push_back") ||
                 isCallToMemberName(call, "emplace_back")) {
        if (auto loop = getEnclosingLoopV(call.getOperation())) {
          inLoopPushes[a].push_back(call);
          enclosingLoops[a].insert(loop.getOperation());
        }
      }
    });

    llvm::SmallVector<Candidate> candidates;
    for (auto &kv : inLoopPushes) {
      mlir::Operation *a = kv.first;
      auto &pushes = kv.second;
      if (pushes.empty() || hasReserve.count(a))
        continue;

      // Gate: std::vector only (already ensured), fresh default construction.
      if (!defaultConstructed.count(a) || ctorWithArgs.count(a)) {
        ++NumVRAutoReserveRejectedNotEmpty;
        cir::emitOptimizationRemarkMissed(
            pushes.front(), "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveNotEmptyAtEntry,
            "auto-reserve: vector not provably empty at loop entry (no fresh "
            "default construction)");
        continue;
      }

      // Gate: single enclosing loop, single push to this vector in it.
      if (enclosingLoops[a].size() != 1) {
        ++NumVRAutoReserveRejectedPushAcrossLoops;
        cir::emitOptimizationRemarkMissed(
            pushes.front(), "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReservePushAcrossMultipleLoops,
            "auto-reserve: push_back to this vector spread across multiple "
            "loops");
        continue;
      }
      auto loop = mlir::cast<cir::LoopOpInterface>(*enclosingLoops[a].begin());

      // Gate: the candidate loop must not itself be nested inside another loop
      // (the push would run outer*inner times, so reserve(inner-trip) would
      // under-count and the capacity-check elimination would be unsound).
      if (getEnclosingLoopV(loop.getOperation())) {
        ++NumVRAutoReserveRejectedNestedLoop;
        cir::emitOptimizationRemarkMissed(
            pushes.front(), "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveNestedLoop,
            "auto-reserve: push_back loop is nested inside another loop");
        continue;
      }

      if (pushes.size() != 1) {
        // More than one push to this vector inside the loop: trip count no
        // longer equals the reserve amount. Conservatively reject for v1.
        ++NumVRAutoReserveRejectedMultiPush;
        cir::emitOptimizationRemarkMissed(
            pushes.front(), "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveMultiplePushPerIter,
            "auto-reserve: more than one push_back per iteration");
        continue;
      }
      cir::CallOp pushCall = pushes.front();

      // Gate: push must be unconditional (exactly once per iteration). Walk
      // from the push up to the loop body; only cir.scope, an EH-cleanup
      // wrapper's normal-path region (compiler-generated exception unwinding
      // around a throwing push_back), or the loop itself may intervene. Any
      // cir.if / cir.ternary / nested loop / user try => conditional.
      //
      // The EH-wrapper transparency is essential in real (exceptions-on)
      // builds, where a potentially-throwing push_back is always wrapped so
      // the target vector is unwound if it throws. Two representations exist:
      //   - 22.x and later: `cir.cleanup.scope { ... } cleanup { ... }`, one
      //     shared cleanup per scope. The `body` region is the normal path.
      //   - older: `cir.try synthetic cleanup { cir.call exception ... }`,
      //     with the try body as the normal path.
      // Either wrapper's normal-path region runs unconditionally (the push
      // executes exactly once per iteration on the normal path), so it does
      // NOT make the push conditional. The unwind-only region never is.
      // Classify the push's control context between it and the loop:
      //  - transparent:  cir.scope, a cir.cleanup.scope body, and a SYNTHETIC
      //                  cleanup cir.try body.
      //  - conditional:  cir.if / cir.ternary (filter pattern) -> eligible for
      //                  an UPPER-BOUND reserve (Diff #2), gated later by trip
      //                  class / cap.
      //  - hard reject:  nested loop, user try/catch, switch, an unwind-only
      //                  cleanup region, or push not in the loop body region.
      bool conditional = false;
      bool hardReject = false;
      for (mlir::Operation *child = pushCall.getOperation(),
                           *p = child->getParentOp();
           p && p != loop.getOperation(); child = p, p = p->getParentOp()) {
        if (mlir::isa<cir::ScopeOp>(p))
          continue;
        if (auto cleanupScope = mlir::dyn_cast<cir::CleanupScopeOp>(p)) {
          if (child->getParentRegion() == &cleanupScope.getBody())
            continue;        // cleanup.scope body: the normal path, runs once.
          hardReject = true; // the unwind-only cleanup region.
          break;
        }
        if (auto tryOp = mlir::dyn_cast<cir::TryOp>(p)) {
          if (tryOp.getSynthetic() &&
              child->getParentRegion() == &tryOp.getTryRegion())
            continue; // synthetic cleanup try body: runs unconditionally.
          hardReject = true; // user try/catch.
          break;
        }
        if (mlir::isa<cir::LoopOpInterface>(p)) {
          hardReject = true; // nested loop -> variable count.
          break;
        }
        if (mlir::isa<cir::IfOp>(p) || mlir::isa<cir::TernaryOp>(p)) {
          conditional = true; // filter -> upper-bound reserve.
          continue;
        }
        hardReject = true; // switch / other region-carrying op.
        break;
      }
      // The push must be in the loop body region (not cond/step).
      {
        bool inBody = false;
        loop.getBody().walk([&](mlir::Operation *op) {
          if (op == pushCall.getOperation())
            inBody = true;
        });
        if (!inBody)
          hardReject = true;
      }
      if (hardReject) {
        ++NumVRAutoReserveRejectedNotOncePerIter;
        cir::emitOptimizationRemarkMissed(
            pushCall, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveNotOncePerIteration,
            "auto-reserve: push_back not once per iteration (nested loop, "
            "switch, user try/catch, or not in loop body)");
        continue;
      }

      // Gate: no other reallocating op on v in the loop (insert/resize/assign/
      // reserve). push_back/emplace_back are the sanctioned mutators.
      bool otherRealloc = false;
      loop->walk([&](cir::CallOp c) {
        if (otherRealloc || c == pushCall)
          return;
        auto ta = getUnderlyingAllocaSyn(c.getNumOperands() ? c.getOperand(0)
                                                            : mlir::Value());
        if (!ta || ta.getOperation() != a)
          return;
        if (isCallToMemberName(c, "insert") ||
            isCallToMemberName(c, "resize") ||
            isCallToMemberName(c, "assign") ||
            isCallToMemberName(c, "reserve") ||
            isCallToMemberName(c, "push_back") ||
            isCallToMemberName(c, "emplace_back"))
          otherRealloc = true;
      });
      if (otherRealloc) {
        ++NumVRAutoReserveRejectedOtherRealloc;
        cir::emitOptimizationRemarkMissed(
            pushCall, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveOtherReallocatingOp,
            "auto-reserve: another reallocating op (insert/resize/assign/"
            "reserve) on the vector inside the loop");
        continue;
      }

      // Gate: empty at entry — no mutating member call outside the loop.
      bool emptyAtEntry = true;
      for (mlir::Operation *m : mutatingCalls[a]) {
        if (!loopContainsV(loop, m)) {
          emptyAtEntry = false;
          break;
        }
      }
      if (!emptyAtEntry) {
        ++NumVRAutoReserveRejectedNotEmpty;
        cir::emitOptimizationRemarkMissed(
            pushCall, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveNotEmptyAtEntry,
            "auto-reserve: vector mutated before the loop (not empty)");
        continue;
      }

      // Gate: reserve() must be instantiated for this vector specialization,
      // else we cannot emit a linkable call.
      const clang::RecordDecl *rd = allocaRecord[a];
      auto resIt = reserveFuncMap.find(rd);
      if (rd == nullptr || resIt == reserveFuncMap.end()) {
        ++NumVRAutoReserveRejectedNoReserveFunc;
        cir::emitOptimizationRemarkMissed(
            pushCall, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveReserveNotInstantiated,
            "auto-reserve: vector::reserve not instantiated in this TU");
        continue;
      }

      // Trip-count classification + count-materialization feasibility.
      AutoReserveTripInfo trip =
          classifyTripCount(loop, mlir::cast<cir::AllocaOp>(a));
      if (trip.kind == AutoReserveTripInfo::Unknown) {
        if (trip.sizeNotInstantiated) {
          // Symmetric with the reserve-not-instantiated diagnostic: a
          // range_for/size_bound shape matched, but the source vector's size()
          // is not instantiated in this TU, so N is unmaterializable.
          ++NumVRAutoReserveRejectedNoSizeFunc;
          cir::emitOptimizationRemarkMissed(
              pushCall, "cir-vector-reserve-opt",
              cir::OptRejectReason::VrAutoReserveSizeNotInstantiated,
              "auto-reserve: vector::size not instantiated in this TU");
        } else if (trip.selfGrowth) {
          // Recognized shape iterating/bounding over the push
          // target itself — fundamental, not a liftable opaque bound.
          ++NumVRAutoReserveRejectedSelfGrowth;
          cir::emitOptimizationRemarkMissed(
              pushCall, "cir-vector-reserve-opt",
              cir::OptRejectReason::VrAutoReserveSelfGrowth,
              "auto-reserve: loop iterates/bounds over the push-target vector "
              "itself (self-growth)");
        } else if (trip.nonCanonicalIV) {
          // Recognized IV loop but the IV is not a canonical
          // count-up from 0 by 1, so the bound is not the trip count —
          // fundamental (never under-reserve).
          ++NumVRAutoReserveRejectedNonCanonicalIV;
          cir::emitOptimizationRemarkMissed(
              pushCall, "cir-vector-reserve-opt",
              cir::OptRejectReason::VrAutoReserveNonCanonicalIV,
              "auto-reserve: non-canonical induction variable (not count-up "
              "from 0 by 1)");
        } else {
          ++NumVRAutoReserveRejectedTripUnknown;
          cir::emitOptimizationRemarkMissed(
              pushCall, "cir-vector-reserve-opt",
              cir::OptRejectReason::VrAutoReserveTripCountUnresolved,
              "auto-reserve: trip count not known at loop entry (opaque "
              "bound)");
        }
        continue;
      }
      if (trip.kind == AutoReserveTripInfo::Const &&
          trip.constVal < kAutoReserveMinConstN) {
        ++NumVRAutoReserveRejectedBelowThreshold;
        cir::emitOptimizationRemarkMissed(
            pushCall, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveBelowMinTrip,
            "auto-reserve: constant trip count below min-N threshold");
        continue;
      }

      // Diff #2: a CONDITIONAL push is only sound as an UPPER-BOUND reserve
      // (reserve = trip count N >= actual pushes). Gate the memory
      // over-reservation by trip class.
      bool upperBound = false;
      if (conditional) {
        if (trip.kind == AutoReserveTripInfo::RangeFor ||
            trip.kind == AutoReserveTripInfo::SizeBound) {
          upperBound = true; // N tracks a source container; bounded.
        } else if (trip.kind == AutoReserveTripInfo::Const) {
          if (trip.constVal > kAutoReserveUpperBoundConstCap) {
            ++NumVRAutoReserveRejectedUpperBoundCap;
            cir::emitOptimizationRemarkMissed(
                pushCall, "cir-vector-reserve-opt",
                cir::OptRejectReason::VrAutoReserveUpperBoundConstCap,
                "auto-reserve: conditional push with constant trip count above "
                "the upper-bound cap; skipping");
            continue;
          }
          upperBound = true;
        } else { // Invariant: runtime bound -> unbounded over-reservation.
          ++NumVRAutoReserveRejectedUpperBoundInvariant;
          cir::emitOptimizationRemarkMissed(
              pushCall, "cir-vector-reserve-opt",
              cir::OptRejectReason::VrAutoReserveUpperBoundInvariantN,
              "auto-reserve: conditional push with runtime invariant bound "
              "(unbounded over-reservation); skipping");
          continue;
        }
      }

      candidates.push_back(
          {mlir::cast<cir::AllocaOp>(a), rd, loop, pushCall, trip, upperBound});
    }

    // Report + mutate: for each candidate, run the applied/reject
    // classification (counters + remarks) UNCONDITIONALLY so evaluate-only
    // reports the exact would-fire set, and gate ONLY the reserve(N) IR
    // synthesis behind evaluateOnly. The count-materialization feasibility
    // below is a pure inspection of the trip info + the reserve() signature (it
    // builds no IR), so it produces the identical applied/reject decision in
    // both modes.
    for (auto &cand : candidates) {
      cir::FuncOp reserveFunc = reserveFuncMap[cand.recordDecl];
      auto fnTy = reserveFunc.getFunctionType();

      // Count-materialization feasibility (pure — no IR built): reserve() must
      // take (this, n) and the reserve-count expression must be materializable
      // for this trip class. This mirrors exactly the reachable reject points
      // of the IR-building step below (the remaining post-build null checks
      // there are defensive/unreachable given these gates pass and size() is
      // non-void), so the applied XOR reject decision is transform-independent.
      bool countMaterializable = fnTy.getNumInputs() >= 2;
      if (countMaterializable) {
        switch (cand.trip.kind) {
        case AutoReserveTripInfo::Const:
          break; // a compile-time constant is always materializable.
        case AutoReserveTripInfo::Invariant:
          countMaterializable =
              cand.trip.invariantVal || cand.trip.invariantAddr;
          break;
        case AutoReserveTripInfo::SizeBound:
        case AutoReserveTripInfo::RangeFor:
          countMaterializable =
              (cand.trip.containerThis || cand.trip.containerAddr) &&
              cand.trip.sizeCallee;
          break;
        case AutoReserveTripInfo::Unknown:
          countMaterializable = false;
          break;
        }
      }
      if (!countMaterializable) {
        ++NumVRAutoReserveRejectedCountMaterialize;
        cir::emitOptimizationRemarkMissed(
            cand.pushCall, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrAutoReserveCountMaterializeFailed,
            "auto-reserve: could not materialize the reserve count expression");
        continue;
      }

      // This candidate WILL fire: record the applied counters + remark and mark
      // the loop's push as capacity-guaranteed. These run in BOTH evaluate-only
      // and transform modes so the would-fire counts are identical; only the
      // reserve(N) synthesis below is gated by evaluateOnly.
      ++NumVRReserveInserted;
      if (cand.upperBound) {
        ++NumVRReserveInsertedUpperBound;
        cir::emitOptimizationRemark(
            cand.pushCall, "cir-vector-reserve-opt",
            "auto-inserted reserve() (upper bound; conditional push_back) "
            "before loop");
      } else {
        cir::emitOptimizationRemark(
            cand.pushCall, "cir-vector-reserve-opt",
            "auto-inserted reserve() before push_back loop");
      }

      // Compose with the elimination step: the loop now has enough capacity
      // (reserve N >= actual pushes: exactly N for an unconditional push, an
      // upper bound for a conditional one), so the per-push capacity check is
      // provably redundant.
      safeToOptimize.insert(cand.pushCall.getOperation());

      // Evaluate-only (-fclangir-opt-evaluate-only) is a dry run: stop before
      // mutating the IR. Everything above (classify + counters + remarks) has
      // already run, so the reported would-fire count matches a transform run.
      if (evaluateOnly)
        continue;

      mlir::Type thisTy = fnTy.getInput(0);
      mlir::Type sizeTy = fnTy.getInput(1);

      CIRBaseBuilderTy builder(*theModule.getContext());
      builder.setInsertionPoint(cand.loop.getOperation());
      mlir::Location loc = cand.loop.getLoc();

      // Materialize N (in sizeTy). Guaranteed to succeed given the pure
      // feasibility gate above passed.
      mlir::Value n;
      switch (cand.trip.kind) {
      case AutoReserveTripInfo::Const: {
        n = builder.getConstantInt(loc, sizeTy, cand.trip.constVal).getResult();
        break;
      }
      case AutoReserveTripInfo::Invariant: {
        mlir::Value raw = cand.trip.invariantVal;
        if (!raw && cand.trip.invariantAddr)
          raw = builder.createLoad(loc, cand.trip.invariantAddr).getResult();
        n = raw.getType() == sizeTy ? raw : builder.createIntCast(raw, sizeTy);
        break;
      }
      case AutoReserveTripInfo::SizeBound:
      case AutoReserveTripInfo::RangeFor: {
        mlir::Value containerThis = cand.trip.containerThis;
        if (!containerThis && cand.trip.containerAddr)
          containerThis =
              builder.createLoad(loc, cand.trip.containerAddr).getResult();
        auto sizeCall =
            builder.createCallOp(loc, cand.trip.sizeCallee, {containerThis});
        mlir::Value raw = sizeCall.getResult();
        n = raw.getType() == sizeTy ? raw : builder.createIntCast(raw, sizeTy);
        break;
      }
      case AutoReserveTripInfo::Unknown:
        // Unreachable: the feasibility gate above rejects Unknown. Bailing out
        // here instead would desync the applied counter from the emitted IR.
        llvm_unreachable("Unknown trip count reached the materialization step");
      }

      // Materialize the "this" pointer (the vector alloca), matching the
      // reserve() this-param type.
      mlir::Value thisPtr = cand.vectorAlloca.getResult();
      if (thisPtr.getType() != thisTy)
        thisPtr = builder.createBitcast(loc, thisPtr, thisTy);

      builder.createCallOp(loc, reserveFunc, {thisPtr, n});
    }
  });
}

/// Forward analysis over a region.
void VectorReserveOptPass::analyzeRegion(mlir::Region &region,
                                         CapacityMap &state,
                                         PointsToAnalysis &pta) {
  for (auto &block : region) {
    for (auto &op : block) {
      analyzeOp(&op, state, pta);
    }
  }
}

/// Analyze a single operation and update capacity state.
void VectorReserveOptPass::analyzeOp(mlir::Operation *op, CapacityMap &state,
                                     PointsToAnalysis &pta) {
  // Handle cir.scope: analyze the inner region.
  if (auto scopeOp = mlir::dyn_cast<cir::ScopeOp>(op)) {
    for (auto &region : scopeOp->getRegions())
      analyzeRegion(region, state, pta);
    return;
  }

  // Handle cir.if: analyze both branches and merge.
  if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
    analyzeIfElse(ifOp, state, pta);
    return;
  }

  // Handle cir.cleanup.scope: only the `body` region is on the normal path.
  // The `cleanup` region runs on unwind and never falls through to the code
  // after the scope, so folding its effects into the running state would be
  // wrong (e.g. a reserve() there would mark a vector Reserved on a path that
  // never executed it). Analyze the body; ignore the cleanup.
  if (auto cleanupScope = mlir::dyn_cast<cir::CleanupScopeOp>(op)) {
    if (!cleanupScope.getBody().empty())
      analyzeRegion(cleanupScope.getBody(), state, pta);
    return;
  }

  // Handle cir.try: conservatively invalidate all tracked vectors.
  // TryOp has try + catch regions with complex control flow (exceptions can
  // jump from try body to catch). Walking regions sequentially with mutable
  // state would under-count pushes if a catch block calls clear().
  if (mlir::isa<cir::TryOp>(op)) {
    for (auto &[alloca, capState] : state) {
      if (capState.kind != VectorCapacityState::Unknown)
        capState.invalidate();
    }
    return;
  }

  // Handle loops: cir.for, cir.while, cir.do.
  if (mlir::isa<cir::ForOp>(op) || mlir::isa<cir::WhileOp>(op) ||
      mlir::isa<cir::DoWhileOp>(op)) {
    analyzeLoop(op, state, pta);
    return;
  }

  // Handle cir.call: classify and update state.
  if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
    auto methodKind = classifyCall(call);

    if (methodKind == VectorMethodKind::Unknown) {
      // Unknown call: check if it might modify any tracked vector.
      for (auto &[alloca, capState] : state) {
        if (capState.kind == VectorCapacityState::Unknown)
          continue;
        if (callMayModifyVector(call, alloca, pta)) {
          capState.invalidate();
        }
      }
      return;
    }

    // ReadOnly and Destructor don't affect capacity state.
    if (methodKind == VectorMethodKind::ReadOnly ||
        methodKind == VectorMethodKind::Destructor)
      return;

    mlir::Value vectorAlloca = resolveVectorAlloca(call, pta);
    if (!vectorAlloca) {
      // Could not resolve the vector alloca: the call may still be on a
      // tracked vector through a pointer that aliases it (a push_back there
      // uses up reserved capacity), so invalidate every vector it may reach.
      for (auto &[alloca, capState] : state)
        if (callMayModifyVector(call, alloca, pta))
          capState.invalidate();
      return;
    }

    switch (methodKind) {
    case VectorMethodKind::DefaultConstructor: {
      // Default-constructed vector: known size=0.
      VectorCapacityState &s = state[vectorAlloca];
      s.markEmpty();
      s.knownLocalConstruction = true;
      return;
    }
    case VectorMethodKind::Reserve: {
      auto it = state.find(vectorAlloca);
      if (it == state.end())
        return;
      VectorCapacityState &capState = it->second;

      // Only set Reserved state if vector is known-empty.
      if (!capState.knownLocalConstruction) {
        ++NumVRRejectedInitialSizeUnknown;
        cir::emitOptimizationRemarkMissed(
            call, "cir-vector-reserve-opt",
            cir::OptRejectReason::VrInitialSizeUnknown,
            "vector initial size unknown, skipping");
        return;
      }
      if (capState.kind != VectorCapacityState::Empty &&
          capState.kind != VectorCapacityState::Reserved) {
        capState.invalidate();
        return;
      }
      mlir::Value reserveArg = getReserveArg(call);
      if (!reserveArg) {
        capState.invalidate();
        return;
      }
      auto constVal = getConstantInt(reserveArg);
      if (constVal && *constVal == 0) {
        // reserve(0) is a no-op.
        return;
      }
      capState.markReserved(reserveArg, constVal);
      return;
    }
    case VectorMethodKind::PushBack:
    case VectorMethodKind::EmplaceBack: {
      auto it = state.find(vectorAlloca);
      if (it == state.end())
        return;
      VectorCapacityState &capState = it->second;

      if (capState.kind == VectorCapacityState::Reserved) {
        bool safe = false;
        if (capState.reserveConstant) {
          safe = ((int64_t)capState.pushCount + 1) <= *capState.reserveConstant;
        }
        capState.pushCount++;
        if (safe) {
          ++NumVRCapacityChecksEliminated;
          safeToOptimize.insert(op);
          cir::emitOptimizationRemark(call, "cir-vector-reserve-opt",
                                      "eliminated capacity check");
        } else if (capState.reserveConstant &&
                   (int64_t)capState.pushCount > *capState.reserveConstant) {
          ++NumVRRejectedPushExceedsReserve;
          cir::emitOptimizationRemarkMissed(
              call, "cir-vector-reserve-opt",
              cir::OptRejectReason::VrPushExceedsReserve,
              "push count exceeds reserve");
          capState.kind = VectorCapacityState::Exhausted;
        }
      }
      return;
    }
    case VectorMethodKind::Clear: {
      auto it = state.find(vectorAlloca);
      if (it == state.end())
        return;
      VectorCapacityState &capState = it->second;

      // clear() sets size to 0 but preserves capacity.
      if (capState.kind == VectorCapacityState::Reserved ||
          capState.kind == VectorCapacityState::Exhausted) {
        capState.kind = VectorCapacityState::Reserved;
        capState.pushCount = 0;
      } else {
        capState.markEmpty();
      }
      return;
    }
    case VectorMethodKind::PopBack: {
      auto it = state.find(vectorAlloca);
      if (it == state.end())
        return;
      it->second.freeSlot();
      return;
    }
    case VectorMethodKind::Invalidating: {
      auto it = state.find(vectorAlloca);
      if (it == state.end())
        return;
      ++NumVRRejectedCapacityInvalidated;
      cir::emitOptimizationRemarkMissed(
          call, "cir-vector-reserve-opt",
          cir::OptRejectReason::VrCapacityInvalidated, "capacity invalidated");
      it->second.invalidate();
      return;
    }
    default:
      break;
    }
    return;
  }

  // For other operations with regions (try-catch, etc.), conservatively
  // analyze nested regions.
  for (auto &region : op->getRegions()) {
    if (!region.empty())
      analyzeRegion(region, state, pta);
  }
}

/// Analyze an if-else operation: analyze both branches independently
/// and merge states at the join point.
void VectorReserveOptPass::analyzeIfElse(cir::IfOp ifOp, CapacityMap &state,
                                         PointsToAnalysis &pta) {
  // Save state at the entry of the if.
  CapacityMap thenState = state;
  CapacityMap elseState = state;

  // Analyze the 'then' region.
  analyzeRegion(ifOp.getThenRegion(), thenState, pta);

  // Analyze the 'else' region (if present).
  bool hasElse = !ifOp.getElseRegion().empty();
  if (hasElse)
    analyzeRegion(ifOp.getElseRegion(), elseState, pta);

  // Check for returns in each branch. If a branch ends with a return,
  // its state doesn't contribute to the merge (the post-if code is
  // only reached on the non-return path).
  bool thenReturns = false;
  bool elseReturns = false;

  // Only check if the LAST operation in a block (before the terminator) is
  // a ReturnOp. Walking depth-first would find ReturnOps nested inside
  // inner ops (e.g., if(b) return;) and wrongly treat the branch as always
  // returning.
  auto checkForReturn = [](mlir::Region &region) -> bool {
    for (auto &block : region) {
      if (block.empty())
        continue;
      // Check the last op in the block (the terminator or final op).
      auto &lastOp = block.back();
      if (mlir::isa<cir::ReturnOp>(lastOp))
        return true;
    }
    return false;
  };

  thenReturns = checkForReturn(ifOp.getThenRegion());
  if (hasElse)
    elseReturns = checkForReturn(ifOp.getElseRegion());

  // Merge states.
  if (thenReturns && (elseReturns || !hasElse)) {
    // Both branches return (or only then returns and there's no else).
    // Post-if code is unreachable, keep original state.
    return;
  }

  if (thenReturns) {
    state = elseState;
    return;
  }

  if (elseReturns || !hasElse) {
    state = thenState;
    return;
  }

  // Both branches reach the join: merge with meet.
  for (auto &[alloca, thenCap] : thenState) {
    auto elseIt = elseState.find(alloca);
    if (elseIt == elseState.end()) {
      // Not tracked in else branch -> use then state.
      state[alloca] = thenCap;
    } else {
      state[alloca] = VectorCapacityState::meet(thenCap, elseIt->second);
    }
  }
  // Also include entries only in elseState.
  for (auto &[alloca, elseCap] : elseState) {
    if (thenState.find(alloca) == thenState.end())
      state[alloca] = elseCap;
  }
}

/// Analyze a loop and try to determine if push_backs are safe.
void VectorReserveOptPass::analyzeLoop(mlir::Operation *loopOp,
                                       CapacityMap &state,
                                       PointsToAnalysis &pta) {
  // Try to prove push_backs inside the loop are within reserved capacity.
  if (analyzeLoopPushBacks(loopOp, state, pta))
    return;

  // Conservatively: analyze the loop body once and invalidate any tracked
  // vector that has push_back inside the loop (since we couldn't prove safety).
  // We still walk the body to pick up any other state changes.
  CapacityMap loopState = state;

  // Walk the loop body.
  for (auto &region : loopOp->getRegions())
    analyzeRegion(region, loopState, pta);

  // After the loop, for any vector that had push_back in the body,
  // we must be conservative (unknown push count).
  for (auto &[alloca, capState] : state) {
    auto loopIt = loopState.find(alloca);
    if (loopIt != loopState.end()) {
      if (loopIt->second.pushCount > capState.pushCount) {
        // Loop body added push_backs that we couldn't prove safe.
        capState.invalidate();
      }
    }
  }
}

/// Try to analyze loop push_backs to determine if they're within reserved
/// capacity.
bool VectorReserveOptPass::analyzeLoopPushBacks(mlir::Operation *loopOp,
                                                CapacityMap &state,
                                                PointsToAnalysis &pta) {
  auto forOp = mlir::dyn_cast<cir::ForOp>(loopOp);
  if (!forOp)
    return false; // Only handle cir.for for now.

  // Check for nested loops inside the for-loop body. walk() flattens nested
  // loops, so a push_back inside a nested 10x10 loop would be counted as 10
  // instead of 100. Bail out if any nested loop is found.
  bool hasNestedLoop = false;
  forOp.getBody().walk([&](mlir::Operation *innerOp) {
    if (mlir::isa<cir::ForOp>(innerOp) || mlir::isa<cir::WhileOp>(innerOp) ||
        mlir::isa<cir::DoWhileOp>(innerOp)) {
      // innerOp is not the forOp itself since we're walking the body region.
      hasNestedLoop = true;
    }
  });
  if (hasNestedLoop)
    return false;

  // Collect push_back/emplace_back calls in the loop body.
  struct LoopPushInfo {
    mlir::Value vectorAlloca;
    cir::CallOp call;
  };
  llvm::SmallVector<LoopPushInfo> pushes;
  llvm::DenseMap<mlir::Value, unsigned> pushCountPerVector;
  bool hasInvalidating = false;

  forOp.getBody().walk([&](cir::CallOp call) {
    auto kind = classifyCall(call);
    if (kind == VectorMethodKind::PushBack ||
        kind == VectorMethodKind::EmplaceBack) {
      mlir::Value alloca = resolveVectorAlloca(call, pta);
      if (alloca) {
        pushes.push_back({alloca, call});
        pushCountPerVector[alloca]++;
      } else {
        // A push through a pointer we cannot resolve may grow any tracked
        // vector; counting it nowhere would let another push into the same
        // vector run without its capacity check.
        hasInvalidating = true;
      }
    } else if (kind == VectorMethodKind::Invalidating ||
               kind == VectorMethodKind::Reserve) {
      hasInvalidating = true;
    } else if (kind == VectorMethodKind::Unknown) {
      // Check if an unknown call modifies any tracked vector.
      for (auto &[alloca, capState] : state) {
        if (callMayModifyVector(call, alloca, pta))
          hasInvalidating = true;
      }
    }
  });

  if (pushes.empty() || hasInvalidating)
    return false;

  // Try to determine the trip count.
  // Strategy 1: Constant loop bounds.
  // Strategy 2: Same SSA value as reserve arg.

  // Extract the loop condition: look for cir.condition in the cond region.
  mlir::Value condCmpResult;
  cir::CmpOp condCmp;
  mlir::Region &condRegion = forOp.getCond();
  for (auto &op : condRegion.front()) {
    if (auto condOp = mlir::dyn_cast<cir::ConditionOp>(op)) {
      condCmpResult = condOp.getCondition();
      if (condCmpResult)
        condCmp =
            mlir::dyn_cast_or_null<cir::CmpOp>(condCmpResult.getDefiningOp());
    }
  }

  if (!condCmp)
    return false;

  // We only handle cmp(lt) conditions. cmp(ne) is unsafe because
  // decrementing loops like for(i=10; i!=0; i--) with bound=0 compute
  // totalPushes=0 instead of 10.
  auto cmpKind = condCmp.getKind();
  if (cmpKind != cir::CmpOpKind::lt)
    return false;

  mlir::Value loopBound = condCmp.getRhs();

  // For each vector with push_backs, check if optimization is safe.
  bool anyOptimized = false;
  for (auto &[vectorAlloca, pushCount] : pushCountPerVector) {
    auto it = state.find(vectorAlloca);
    if (it == state.end())
      continue;

    VectorCapacityState &capState = it->second;
    if (capState.kind != VectorCapacityState::Reserved)
      continue;

    bool safe = false;

    // Strategy 1: Both reserve arg and loop bound are constants.
    auto reserveConst = capState.reserveConstant;
    auto boundConst = getConstantInt(loopBound);

    if (reserveConst && boundConst) {
      int64_t totalPushes =
          capState.pushCount + (int64_t)pushCount * (*boundConst);
      safe = (totalPushes <= *reserveConst);
    }

    // Strategy 2: Same value for reserve arg and loop bound.
    // This handles reserve(n) + for(i=0; i<n; i++) push_back(x)
    // where n may be loaded from the same alloca in both places.
    if (!safe && pushCount == 1 && capState.pushCount == 0) {
      if (isSameValue(loopBound, capState.reserveArg, pta))
        safe = true;
    }

    if (safe) {
      // Mark all push_back/emplace_back calls for this vector as safe.
      for (auto &push : pushes) {
        if (push.vectorAlloca == vectorAlloca) {
          ++NumVRCapacityChecksEliminatedInLoop;
          safeToOptimize.insert(push.call.getOperation());
          cir::emitOptimizationRemark(push.call, "cir-vector-reserve-opt",
                                      "eliminated capacity check in loop");
        }
      }
      // Update state: after the loop, push count is incremented.
      if (reserveConst && boundConst) {
        capState.pushCount += pushCount * (*boundConst);
        if ((int64_t)capState.pushCount >= *reserveConst)
          capState.kind = VectorCapacityState::Exhausted;
      } else {
        // Same-value case: after the loop, all capacity is consumed.
        capState.kind = VectorCapacityState::Exhausted;
      }
      anyOptimized = true;
    } else {
      if (reserveConst || boundConst) {
        // We had some info but couldn't prove safety.
      }
      capState.invalidate();
    }
  }

  return anyOptimized;
}

/// Check if a callee name indicates a container growth/reallocation function.
///
/// Matched on the MANGLED name, so the substrings carry their Itanium length
/// prefixes where the bare word would be ambiguous.
///
/// The libc++ entry points were once named in this comment but never
/// actually matched — only the libstdc++ symbol was in the list. The Android
/// apps this pass is aimed at are libc++-only, so the omission meant the clone
/// step silently bailed there while the analysis counters still incremented.
static bool isVectorGrowthCallee(llvm::StringRef calleeName) {
  // std::vector — libstdc++.
  if (calleeName.contains("_M_realloc_insert") ||
      calleeName.contains("_M_realloc_append"))
    return true;
  // std::vector — libc++. Older trees call it __push_back_slow_path; current
  // ones route push_back through emplace_back -> __emplace_back_slow_path.
  if (calleeName.contains("__push_back_slow_path") ||
      calleeName.contains("__emplace_back_slow_path"))
    return true;
  // llvm::SmallVector: grow, growAndEmplaceBack.
  if (calleeName.contains("4growE") ||
      calleeName.contains("18growAndEmplaceBack"))
    return true;
  // folly::fbvector: the else-branch slow path of push_back/emplace_back.
  if (calleeName.contains("16emplace_back_aux"))
    return true;
  // folly::small_vector: makeSize / makeSizeInternal grow the heap buffer.
  if (calleeName.contains("8makeSize") ||
      calleeName.contains("16makeSizeInternal"))
    return true;
  return false;
}

/// Find the capacity check pattern in a function body (structured CIR):
///   %cmp = cir.cmp(ne, %finish, %end_of_storage)
///   cir.if %cmp {
///     // fast path: construct + increment _M_finish
///   } else {
///     // slow path: call _M_realloc_insert / grow / growAndEmplaceBack
///   }
/// Also matches the inverted pattern used by SmallVector:
///   cir.if %cmp {
///     // slow path: call grow
///   }
/// Returns the IfOp if found.
static cir::IfOp findCapacityCheckIf(cir::FuncOp funcOp) {
  cir::IfOp result;
  funcOp.walk([&](cir::IfOp ifOp) {
    if (result)
      return;

    // Pattern 1: Growth call in the else region (std::vector).
    if (!ifOp.getElseRegion().empty()) {
      ifOp.getElseRegion().walk([&](cir::CallOp call) {
        auto callee = call.getCalleeAttr();
        if (callee && isVectorGrowthCallee(callee.getValue()))
          result = ifOp;
      });
      if (result)
        return;
    }

    // Pattern 2: Growth call in the then region (SmallVector).
    // SmallVector's pattern is: if (size >= capacity) { grow(); }
    ifOp.getThenRegion().walk([&](cir::CallOp call) {
      auto callee = call.getCalleeAttr();
      if (callee && isVectorGrowthCallee(callee.getValue()))
        result = ifOp;
    });
  });
  return result;
}

/// Check if the growth call is in the then-branch (SmallVector pattern)
/// vs the else-branch (std::vector pattern).
static bool isGrowthInThenBranch(cir::IfOp ifOp) {
  bool inThen = false;
  ifOp.getThenRegion().walk([&](cir::CallOp call) {
    auto callee = call.getCalleeAttr();
    if (callee && isVectorGrowthCallee(callee.getValue()))
      inThen = true;
  });
  return inThen;
}

/// Create a no-capacity-check clone of a function.
/// For std::vector: replaces the capacity check if-else with just the
/// then-branch body (fast path), removing the realloc slow path.
/// For SmallVector: removes the entire if (the growth slow path),
/// keeping only the code after it (the fast path).
/// A clone made internal must not keep the original's COMDAT membership.
///
/// `comdat` is an inherent attribute of `cir.func`, so `clone()` copies it, and
/// the lowering then keys the group on the clone's own symbol name. That gives
/// every TU a group signed `<mangled>.nocapcheck` holding a LOCAL symbol -- and
/// lld deduplicates groups by signature alone. One TU's group wins, every other
/// TU's copy is discarded, and their local call relocations point into a
/// discarded section:
///
///   ld.lld: error: relocation refers to a discarded section:
///     .text._ZNSt6__ndk16vectorIjNS_9allocatorIjEEE9push_backERKj.nocapcheck
///
/// A local symbol cannot be redirected to the prevailing copy, which is what
/// makes this a hard error rather than a silent dedup. And it would deserve to
/// be an error either way: the clone is specialized to a *caller-side* fact
/// (this TU proved the capacity check redundant), so letting one TU's body
/// stand in for another's is not a valid deduplication in the first place.
///
/// An internal, TU-local function has no reason to be in a group at all. This
/// is what Internalize.cpp does for the same situation (single-member comdats
/// are dropped, the rest switched to NoDeduplicate).
static void dropInheritedComdat(cir::FuncOp clone) {
  clone.setComdat(false);
  clone->removeAttr("comdat_name");
}

static cir::FuncOp createNoCheckClone(cir::FuncOp original,
                                      mlir::SymbolTable &symTableRef) {
  // Find the capacity check pattern.
  cir::IfOp capCheckIf = findCapacityCheckIf(original);
  if (!capCheckIf)
    return nullptr;

  // Clone the function.
  auto clone = original.clone();

  // Give it a new name.
  std::string newName = original.getSymName().str() + ".nocapcheck";
  clone->setAttr(mlir::SymbolTable::getSymbolAttrName(),
                 mlir::StringAttr::get(original.getContext(), newName));

  // Make the clone private (internal linkage) so it's not exported.
  clone.setSymVisibility("private");
  clone.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
  dropInheritedComdat(clone);

  // Insert the clone into the module right after the original.
  symTableRef.insert(clone, mlir::Block::iterator(original->getNextNode()));

  // Find the if-op in the clone.
  cir::IfOp cloneIfOp = findCapacityCheckIf(clone);
  if (!cloneIfOp) {
    clone.erase();
    return nullptr;
  }

  bool growthInThen = isGrowthInThenBranch(cloneIfOp);

  mlir::OpBuilder builder(cloneIfOp);
  mlir::Block *parentBlock = cloneIfOp->getBlock();

  // Keep the branch that does NOT grow, and drop the growth branch.
  //
  // Three shapes, and the difference is a correctness matter, not a style one:
  //
  //  1. growth in ELSE            -- std::vector, folly::fbvector:
  //       if (e_ != z_) { construct; ++e_; } else { grow(...); }
  //     Keep the THEN body.
  //
  //  2. growth in THEN, NO else   -- llvm::SmallVector:
  //       if (size >= capacity) { grow(); }
  //       construct;                       <-- fast path follows the if
  //     Erase the whole if; the fast path is already after it.
  //
  //  3. growth in THEN, WITH else -- folly::small_vector:
  //       if (capacity == size) { makeSize(...); }
  //       else { new (heap() + size) T(...); }   <-- CONSTRUCTS THE ELEMENT
  //       incrementSize(1);
  //     Erasing the whole if here would delete the construction while still
  //     running incrementSize(1), leaving an uninitialized element and a size
  //     that claims it is live. Keep the ELSE body instead.
  //
  // Shape 3 previously fell into shape 2's "erase everything" path, which is
  // why folly::small_vector could not simply be added to the container list.
  auto moveRegionBodyOut = [&](mlir::Region &region) {
    mlir::Block &block = region.front();
    for (auto &op : llvm::make_early_inc_range(block)) {
      if (mlir::isa<cir::YieldOp>(op))
        continue;
      op.moveBefore(parentBlock, cloneIfOp->getIterator());
    }
  };

  if (growthInThen) {
    bool hasElse = !cloneIfOp.getElseRegion().empty();
    if (hasElse) {
      // Shape 3: the else branch is the non-growing path. Keep it.
      moveRegionBodyOut(cloneIfOp.getElseRegion());
    }
    // Shape 2 (no else): nothing to keep; erasing the if below is the whole
    // transform.
  } else {
    // Shape 1: the then branch is the fast path. Keep it.
    moveRegionBodyOut(cloneIfOp.getThenRegion());
  }

  // Erase the cmp that feeds the if condition (if no other uses).
  mlir::Value cond = cloneIfOp.getCondition();
  cloneIfOp.erase();

  if (cond && cond.use_empty()) {
    if (auto *defOp = cond.getDefiningOp())
      defOp->erase();
  }

  return clone;
}

/// Resolve a call chain to find the leaf function that contains the capacity
/// check. For push_back -> emplace_back, this returns emplace_back.
static cir::FuncOp findCapacityCheckFunc(cir::FuncOp callee,
                                         mlir::SymbolTable &symTableRef) {
  // Check if this function directly has the capacity check.
  if (findCapacityCheckIf(callee))
    return callee;

  // Check if it delegates to another function that has the check.
  // push_back typically just calls emplace_back.
  cir::FuncOp delegateTarget;
  callee.walk([&](cir::CallOp innerCall) {
    if (delegateTarget)
      return;
    auto innerCallee = innerCall.getDirectCallee(symTableRef);
    if (innerCallee && !innerCallee.isDeclaration()) {
      if (findCapacityCheckIf(innerCallee))
        delegateTarget = innerCallee;
    }
  });

  return delegateTarget;
}

/// Apply transformations: for each safe push_back/emplace_back call,
/// create a no-capacity-check clone and rewrite the call to use it.
void VectorReserveOptPass::transform() {
  // Cache of original func -> nocapcheck clone.
  llvm::DenseMap<mlir::Operation *, cir::FuncOp> cloneCache;

  // Also cache push_back -> push_back_nocapcheck (wrapper clones).
  llvm::DenseMap<mlir::Operation *, cir::FuncOp> wrapperCloneCache;

  for (auto *op : safeToOptimize) {
    // Annotate the call.
    op->setAttr("cir.vector_capacity_guaranteed",
                mlir::UnitAttr::get(op->getContext()));

    auto call = mlir::dyn_cast<cir::CallOp>(op);
    if (!call)
      continue;

    auto callee = call.getDirectCallee(*symTable);
    if (!callee || callee.isDeclaration())
      continue;

    // Find the function that actually has the capacity check.
    cir::FuncOp capCheckFunc = findCapacityCheckFunc(callee, *symTable);
    if (!capCheckFunc)
      continue;

    // If the callee IS the capacity check function (emplace_back called
    // directly), clone it and rewrite.
    if (callee == capCheckFunc) {
      auto it = cloneCache.find(callee.getOperation());
      cir::FuncOp clone;
      if (it != cloneCache.end()) {
        clone = it->second;
      } else {
        clone = createNoCheckClone(callee, *symTable);
        if (clone)
          cloneCache[callee.getOperation()] = clone;
      }
      if (clone) {
        call.setCallee(clone.getSymName());
      }
      continue;
    }

    // The callee (push_back) delegates to the capCheckFunc (emplace_back).
    // We need to:
    // 1. Clone emplace_back into emplace_back.nocapcheck
    // 2. Clone push_back into push_back.nocapcheck, rewriting its inner call
    //    to use emplace_back.nocapcheck
    // 3. Rewrite the outer call to use push_back.nocapcheck

    // Step 1: Clone emplace_back.
    auto emIt = cloneCache.find(capCheckFunc.getOperation());
    cir::FuncOp emClone;
    if (emIt != cloneCache.end()) {
      emClone = emIt->second;
    } else {
      emClone = createNoCheckClone(capCheckFunc, *symTable);
      if (emClone)
        cloneCache[capCheckFunc.getOperation()] = emClone;
    }
    if (!emClone)
      continue;

    // Step 2: Clone push_back and rewrite its inner call.
    auto wIt = wrapperCloneCache.find(callee.getOperation());
    cir::FuncOp pbClone;
    if (wIt != wrapperCloneCache.end()) {
      pbClone = wIt->second;
    } else {
      pbClone = callee.clone();
      std::string newName = callee.getSymName().str() + ".nocapcheck";
      pbClone->setAttr(mlir::SymbolTable::getSymbolAttrName(),
                       mlir::StringAttr::get(callee.getContext(), newName));
      pbClone.setSymVisibility("private");
      pbClone.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
      dropInheritedComdat(pbClone);
      symTable->insert(pbClone, mlir::Block::iterator(callee->getNextNode()));

      // Rewrite inner calls to the original emplace_back to use the clone.
      pbClone.walk([&](cir::CallOp innerCall) {
        auto innerCallee = innerCall.getDirectCallee(*symTable);
        if (innerCallee && innerCallee == capCheckFunc) {
          innerCall.setCallee(emClone.getSymName());
        }
      });

      wrapperCloneCache[callee.getOperation()] = pbClone;
    }

    // Step 3: Rewrite the outer call.
    call.setCalleeAttr(mlir::FlatSymbolRefAttr::get(pbClone.getContext(),
                                                    pbClone.getSymName()));
  }
}

/// Count folly F14 hash containers used in the reserve()+insert-in-a-loop
/// shape, and reject them explicitly.
///
/// These are recognized purely so the population is MEASURED
/// rather than invisible: a hash container's reserve() prevents a rehash, and
/// insert/emplace must hash and probe regardless, so there is no dead capacity
/// branch for this pass to remove. Counting them keeps "how big is the F14
/// opportunity" an answerable question without pretending this pass can take
/// it. No IR is touched on this path in either mode.
void VectorReserveOptPass::countHashContainerCandidates() {
  theModule.walk([&](cir::FuncOp func) {
    if (func.isDeclaration())
      return;

    // Allocas that had reserve() called on them, and the F14 record behind it.
    llvm::DenseSet<mlir::Operation *> reservedHash;

    func.walk([&](cir::CallOp call) {
      auto calleeFunc = call.getDirectCallee(*symTable);
      if (!calleeFunc)
        return;
      auto methodDecl =
          mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
              calleeFunc.getAstAttr());
      if (!methodDecl)
        return;
      auto flavor = classifyContainerFlavor(methodDecl.getParent());
      if (!flavor || *flavor != ContainerFlavor::FollyF14)
        return;
      if (call.getNumOperands() == 0)
        return;
      auto thisAlloca = getUnderlyingAllocaSyn(call.getOperand(0));
      if (!thisAlloca)
        return;
      if (isCallToMemberName(call, "reserve"))
        reservedHash.insert(thisAlloca.getOperation());
    });

    if (reservedHash.empty())
      return;

    // A reserved F14 with an insert/emplace inside a loop is the analogue of
    // the shape this pass matches on a vector.
    func.walk([&](cir::CallOp call) {
      if (call.getNumOperands() == 0)
        return;
      auto thisAlloca = getUnderlyingAllocaSyn(call.getOperand(0));
      if (!thisAlloca || !reservedHash.count(thisAlloca.getOperation()))
        return;
      if (!isCallToMemberName(call, "insert") &&
          !isCallToMemberName(call, "emplace") &&
          !isCallToMemberName(call, "insert_or_assign"))
        return;
      if (!getEnclosingLoopV(call.getOperation()))
        return;
      ++NumVRHashContainerCandidates;
      cir::emitOptimizationRemarkMissed(
          call, "cir-vector-reserve-opt",
          cir::OptRejectReason::VrContainerHashNotSequence,
          "hash container (F14): reserve() prevents a rehash, not a regrow — "
          "insert must hash and probe regardless, so there is no capacity "
          "branch to eliminate");
    });
  });
}

/// Report, for every push already proven to be within reserved capacity,
/// whether a no-capacity-check clone can actually be built for it.
///
/// Diagnostics only: this does NOT remove anything from safeToOptimize. The
/// capacity fact is still true whether or not we can act on it, so the
/// `cir.vector_capacity_guaranteed` annotation stays — only the clone is
/// skipped, exactly as before. What changes is that the skip is now counted
/// and given a reason instead of being silent.
///
/// This used to be implicit: transform() would call
/// findCapacityCheckFunc/createNoCheckClone and silently `continue` when they
/// failed, so a push counted as "eliminated" by the analysis could quietly not
/// be transformed at all. Two problems with that:
///   * evaluate-only never runs transform(), so the failure was invisible in
///     exactly the mode used to size the opportunity;
///   * the shortfall had no reject reason, so it could not be told apart from
///     a push the pass never considered.
///
/// Running the feasibility check HERE — unconditionally, in both modes — keeps
/// the evaluate-only identical-counters invariant intact and routes every new
/// reject through the single emitMissedRemark funnel.
void VectorReserveOptPass::classifyCloneFeasibility() {
  for (auto *op : safeToOptimize) {
    auto call = mlir::dyn_cast<cir::CallOp>(op);
    if (!call)
      continue;
    auto callee = call.getDirectCallee(*symTable);

    // A declaration-only callee is not a shortfall of this pass — there is no
    // body in this TU to clone from, and the capacity fact we proved is still
    // true and still worth annotating. Skip it silently rather than counting
    // it as a miss.
    if (!callee || callee.isDeclaration())
      continue;

    if (findCapacityCheckFunc(callee, *symTable))
      continue; // a clone can be built

    // There IS a body, and we still could not find a capacity-check `if`
    // whose slow path is a known growth callee. Separate the two causes so
    // the counts stay actionable: no matched `if` at all means the shape is
    // unsupported (e.g. libc++'s `std::__if_likely_else` lambda form, which
    // is two calls rather than a cir.if here); an `if` that exists but whose
    // slow-path callee is unknown just needs the symbol added to
    // isVectorGrowthCallee.
    bool hasAnyIf = false;
    callee.walk([&](cir::IfOp) { hasAnyIf = true; });

    if (hasAnyIf) {
      ++NumVRRejectedGrowthCalleeUnrecognized;
      cir::emitOptimizationRemarkMissed(
          call, "cir-vector-reserve-opt",
          cir::OptRejectReason::VrGrowthCalleeUnrecognized,
          "capacity-check if present but its slow-path callee is not a known "
          "growth function");
    } else {
      ++NumVRRejectedShapeUnsupported;
      cir::emitOptimizationRemarkMissed(
          call, "cir-vector-reserve-opt",
          cir::OptRejectReason::VrContainerShapeUnsupported,
          "push_back body has no capacity-check if to rewrite");
    }
  }
}

void VectorReserveOptPass::runOnOperation() {
  assert(astCtx && "Missing ASTContext, please construct with the right ctor");

  mlir::Operation *op = getOperation();

  // Record the current module.
  if (mlir::isa<mlir::ModuleOp>(op))
    theModule = mlir::cast<mlir::ModuleOp>(op);

  // Build a symbol table once for O(1) lookups.
  mlir::SymbolTable symTableStorage(theModule);
  symTable = &symTableStorage;

  // Run points-to analysis.
  auto &pta = getAnalysis<PointsToAnalysis>();
  reportPointsToBailOut(pta, op, "cir-vector-reserve-opt");

  // Clear per-function state.
  safeToOptimize.clear();

  // Phase 1 pre-step: auto-insert reserve(N) before qualifying empty-vector
  // push_back loops that have no prior reserve. In a transform run this mutates
  // the IR (adds a reserve call before the loop) and records the loop's
  // push_backs as safe to optimize, so the capacity-check elimination below
  // composes on top.
  //
  // Always call it: insertAutoReserves() now has a clean detect/transform seam.
  // Its candidate detection, trip classification, counters (applied
  // NumVRReserveInserted + the per-reason rejects) and applied/missed remarks
  // run UNCONDITIONALLY; only the reserve(N) IR synthesis is gated internally
  // by evaluateOnly. So under -fclangir-opt-evaluate-only it reports the exact
  // would-fire auto-insert count without mutating the IR.
  insertAutoReserves(pta);

  // Forward analysis: detect default-constructed vectors, track capacity
  // state through reserve/push_back calls. This is pure classification — it
  // bumps the ALWAYS_ENABLED_STATISTIC counters and emits the applied/missed
  // remarks (e.g. NumVRCapacityChecksEliminated + "eliminated capacity check")
  // and records safeToOptimize, but performs no IR mutation. It runs
  // identically in evaluate-only and transform runs.
  CapacityMap capacityState;
  for (auto &region : op->getRegions())
    analyzeRegion(region, capacityState, pta);

  // Classification only, no IR mutation, so it runs in BOTH modes — that is
  // what keeps the evaluate-only identical-counters invariant true for the
  // counters these two add.
  classifyCloneFeasibility();
  countHashContainerCandidates();

  // Apply transformations. This is the only IR-mutating step of the
  // capacity-check elimination path; evaluate-only skips it so the IR is left
  // byte-identical while the counters/remarks above still report what would
  // have fired.
  if (!evaluateOnly && !safeToOptimize.empty())
    transform();
}

void VectorReserveOptPass::setASTContext(clang::ASTContext *astCtx) {
  this->astCtx = astCtx;
}

std::unique_ptr<Pass> mlir::createVectorReserveOptPass() {
  auto pass = std::make_unique<VectorReserveOptPass>();
  return std::move(pass);
}

std::unique_ptr<Pass>
mlir::createVectorReserveOptPass(clang::ASTContext *astCtx) {
  auto pass = std::make_unique<VectorReserveOptPass>();
  pass->setASTContext(astCtx);
  return std::move(pass);
}

std::unique_ptr<Pass>
mlir::createVectorReserveOptPass(clang::ASTContext *astCtx, bool evaluateOnly) {
  auto pass = std::make_unique<VectorReserveOptPass>();
  pass->setASTContext(astCtx);
  pass->setEvaluateOnly(evaluateOnly);
  return std::move(pass);
}

// -fclangir-opt-evaluate-only aggregate contributor.
// Applied sums both transforms this pass performs (capacity-check elimination +
// reserve(N) auto-insert). NumVRReserveInsertedUpperBound (broadening #2) is a
// subset of NumVRReserveInserted -- every upper-bound insert bumps both -- so
// it is already counted in `applied` and must not be added again.
void cir::collectVectorReserveOptAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-vector-reserve-opt";
  agg.applied = NumVRCapacityChecksEliminated.getValue() +
                NumVRCapacityChecksEliminatedInLoop.getValue() +
                NumVRReserveInserted.getValue();
  // capacity-check-elimination rejects.
  cir::addOptReject(agg, NumVRRejectedInitialSizeUnknown,
                    cir::OptRejectReason::VrInitialSizeUnknown);
  cir::addOptReject(agg, NumVRRejectedPushExceedsReserve,
                    cir::OptRejectReason::VrPushExceedsReserve);
  cir::addOptReject(agg, NumVRRejectedCapacityInvalidated,
                    cir::OptRejectReason::VrCapacityInvalidated);
  // reserve(N) auto-insert rejects.
  cir::addOptReject(agg, NumVRAutoReserveRejectedNoReserveFunc,
                    cir::OptRejectReason::VrAutoReserveReserveNotInstantiated);
  cir::addOptReject(agg, NumVRAutoReserveRejectedNoSizeFunc,
                    cir::OptRejectReason::VrAutoReserveSizeNotInstantiated);
  cir::addOptReject(agg, NumVRAutoReserveRejectedTripUnknown,
                    cir::OptRejectReason::VrAutoReserveTripCountUnresolved);
  // Trip-count bucket split (fundamental sub-reasons).
  cir::addOptReject(agg, NumVRAutoReserveRejectedSelfGrowth,
                    cir::OptRejectReason::VrAutoReserveSelfGrowth);
  cir::addOptReject(agg, NumVRAutoReserveRejectedNonCanonicalIV,
                    cir::OptRejectReason::VrAutoReserveNonCanonicalIV);
  cir::addOptReject(agg, NumVRAutoReserveRejectedNotEmpty,
                    cir::OptRejectReason::VrAutoReserveNotEmptyAtEntry);
  // Push-shape bucket split (replaces the retired combined
  // NumVRAutoReserveRejectedConditionalPush counter).
  cir::addOptReject(agg, NumVRAutoReserveRejectedPushAcrossLoops,
                    cir::OptRejectReason::VrAutoReservePushAcrossMultipleLoops);
  cir::addOptReject(agg, NumVRAutoReserveRejectedMultiPush,
                    cir::OptRejectReason::VrAutoReserveMultiplePushPerIter);
  cir::addOptReject(agg, NumVRAutoReserveRejectedNotOncePerIter,
                    cir::OptRejectReason::VrAutoReserveNotOncePerIteration);
  cir::addOptReject(agg, NumVRAutoReserveRejectedNestedLoop,
                    cir::OptRejectReason::VrAutoReserveNestedLoop);
  cir::addOptReject(agg, NumVRAutoReserveRejectedOtherRealloc,
                    cir::OptRejectReason::VrAutoReserveOtherReallocatingOp);
  cir::addOptReject(agg, NumVRAutoReserveRejectedCountMaterialize,
                    cir::OptRejectReason::VrAutoReserveCountMaterializeFailed);
  cir::addOptReject(agg, NumVRAutoReserveRejectedBelowThreshold,
                    cir::OptRejectReason::VrAutoReserveBelowMinTrip);
  // broadening #2 upper-bound reserve rejects.
  cir::addOptReject(agg, NumVRAutoReserveRejectedUpperBoundCap,
                    cir::OptRejectReason::VrAutoReserveUpperBoundConstCap);
  cir::addOptReject(agg, NumVRAutoReserveRejectedUpperBoundInvariant,
                    cir::OptRejectReason::VrAutoReserveUpperBoundInvariantN);
  // container widening.
  cir::addOptReject(agg, NumVRHashContainerCandidates,
                    cir::OptRejectReason::VrContainerHashNotSequence);
  cir::addOptReject(agg, NumVRRejectedShapeUnsupported,
                    cir::OptRejectReason::VrContainerShapeUnsupported);
  cir::addOptReject(agg, NumVRRejectedGrowthCalleeUnrecognized,
                    cir::OptRejectReason::VrGrowthCalleeUnrecognized);
  out.push_back(std::move(agg));
}
