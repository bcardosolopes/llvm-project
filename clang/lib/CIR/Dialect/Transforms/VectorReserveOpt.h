//===- VectorReserveOpt.h - Eliminate capacity checks after reserve
//--------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_VECTORRESERVEOPT_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_VECTORRESERVEOPT_H

#include "PassDetail.h"
#include "PointsToAnalysis.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"

namespace mlir {
#define GEN_PASS_DEF_VECTORRESERVEOPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

using namespace cir;
using namespace mlir;

/// Capacity state for a tracked vector alloca.
struct VectorCapacityState {
  enum Kind {
    Unknown,  // No information about capacity or size.
    Empty,    // Vector is known to be empty (default-constructed or clear()'d).
    Reserved, // reserve(N) called on a known-empty vector; N free slots.
    Exhausted, // All reserved capacity consumed.
  };

  Kind kind = Unknown;

  /// The reserve argument mlir::Value (only valid when kind == Reserved).
  mlir::Value reserveArg;

  /// Number of push_back/emplace_back calls seen since reserve.
  unsigned pushCount = 0;

  /// When the reserve argument is a compile-time constant.
  std::optional<int64_t> reserveConstant;

  /// Whether the vector was locally default-constructed (known initial size=0).
  bool knownLocalConstruction = false;

  /// Reset to unknown state.
  void invalidate() {
    kind = Unknown;
    reserveArg = nullptr;
    pushCount = 0;
    reserveConstant = std::nullopt;
  }

  /// Mark as empty (default-constructed or clear()'d).
  void markEmpty() {
    kind = Empty;
    reserveArg = nullptr;
    pushCount = 0;
    reserveConstant = std::nullopt;
  }

  /// Mark as reserved with given capacity.
  void markReserved(mlir::Value arg, std::optional<int64_t> constVal) {
    kind = Reserved;
    reserveArg = arg;
    pushCount = 0;
    reserveConstant = constVal;
  }

  /// Consume one slot (push_back/emplace_back).
  /// Returns true if the push was within reserved capacity.
  bool consumeSlot() {
    if (kind != Reserved)
      return false;
    pushCount++;
    if (reserveConstant && (int64_t)pushCount > *reserveConstant) {
      kind = Exhausted;
      return false;
    }
    return true;
  }

  /// Free one slot (pop_back).
  void freeSlot() {
    if (kind == Reserved && pushCount > 0)
      pushCount--;
    else if (kind == Exhausted)
      kind = Reserved; // back to reserved, but pushCount is ambiguous
  }

  /// Meet operation: merge two states at a control flow join point.
  static VectorCapacityState meet(const VectorCapacityState &a,
                                  const VectorCapacityState &b) {
    VectorCapacityState result;
    result.knownLocalConstruction =
        a.knownLocalConstruction && b.knownLocalConstruction;

    // If either is exhausted, the result is exhausted.
    if (a.kind == Exhausted || b.kind == Exhausted) {
      result.kind = Exhausted;
      return result;
    }

    // If either is unknown, the result is unknown.
    if (a.kind == Unknown || b.kind == Unknown) {
      result.kind = Unknown;
      return result;
    }

    // Both are Reserved or Empty.
    if (a.kind == Empty && b.kind == Empty) {
      result.kind = Empty;
      return result;
    }

    if (a.kind == Reserved && b.kind == Reserved) {
      // Same reserve argument (SSA value identity).
      if (a.reserveArg == b.reserveArg) {
        result.kind = Reserved;
        result.reserveArg = a.reserveArg;
        result.reserveConstant = a.reserveConstant;
        result.pushCount = std::max(a.pushCount, b.pushCount);
        // Check if worst-case exceeds capacity.
        if (result.reserveConstant &&
            (int64_t)result.pushCount > *result.reserveConstant) {
          result.kind = Exhausted;
        }
        return result;
      }
      // Different reserve arguments -> unknown.
      result.kind = Unknown;
      return result;
    }

    // Mixed Reserved/Empty: Empty has pushCount=0, treat as Reserved(N,0).
    if (a.kind == Reserved && b.kind == Empty) {
      result.kind = Reserved;
      result.reserveArg = a.reserveArg;
      result.reserveConstant = a.reserveConstant;
      result.pushCount = a.pushCount; // max(a.pushCount, 0)
      return result;
    }
    if (a.kind == Empty && b.kind == Reserved) {
      result.kind = Reserved;
      result.reserveArg = b.reserveArg;
      result.reserveConstant = b.reserveConstant;
      result.pushCount = b.pushCount;
      return result;
    }

    result.kind = Unknown;
    return result;
  }
};

/// Map from vector alloca Value to its capacity state.
using CapacityMap = llvm::DenseMap<mlir::Value, VectorCapacityState>;

/// VectorReserveOpt pass: eliminate redundant capacity checks after
/// vector::reserve.
struct VectorReserveOptPass
    : public mlir::impl::VectorReserveOptBase<VectorReserveOptPass> {
protected:
  clang::ASTContext *astCtx = nullptr;
  mlir::ModuleOp theModule;
  mlir::SymbolTable *symTable = nullptr;

  /// Evaluate-only (analysis-only / dry-run) mode: run the full detection and
  /// classification (counters + applied/missed remarks) but skip every
  /// IR-mutating step (auto-insert + capacity-check elimination). Set by
  /// -fclangir-opt-evaluate-only.
  bool evaluateOnly = false;

  /// Set of push_back/emplace_back CallOps that are safe to optimize.
  llvm::SmallPtrSet<mlir::Operation *, 16> safeToOptimize;

public:
  VectorReserveOptPass() = default;

  // Method classification.
  enum class VectorMethodKind {
    Unknown,
    Reserve,
    PushBack,
    EmplaceBack,
    Clear,
    PopBack,
    DefaultConstructor,
    Destructor,
    ReadOnly,     // size, capacity, empty, data, begin, end, etc.
    Invalidating, // insert, erase, resize, shrink_to_fit, swap, assign
  };

  /// Classify a call as a vector method.
  VectorMethodKind classifyCall(cir::CallOp call);

  /// Check if the call's parent class is a vector-like container
  /// (std::vector, llvm::SmallVector, llvm::SmallVectorImpl).
  bool isStdVectorMethod(cir::CallOp call);

  /// Resolve the 'this' pointer of a call to a vector alloca.
  mlir::Value resolveVectorAlloca(cir::CallOp call, PointsToAnalysis &pta);

  /// Try to extract a constant integer from an mlir::Value.
  std::optional<int64_t> getConstantInt(mlir::Value val);

  /// Forward analysis over a region.
  void analyzeRegion(mlir::Region &region, CapacityMap &state,
                     PointsToAnalysis &pta);

  /// Analyze a single operation.
  void analyzeOp(mlir::Operation *op, CapacityMap &state,
                 PointsToAnalysis &pta);

  /// Analyze a loop operation.
  void analyzeLoop(mlir::Operation *loopOp, CapacityMap &state,
                   PointsToAnalysis &pta);

  /// Analyze an if-else operation.
  void analyzeIfElse(cir::IfOp ifOp, CapacityMap &state, PointsToAnalysis &pta);

  /// Check if a loop has a determinable trip count and if push_backs inside
  /// are within reserved capacity.
  bool analyzeLoopPushBacks(mlir::Operation *loopOp, CapacityMap &state,
                            PointsToAnalysis &pta);

  /// Apply transformations: annotate safe push_back/emplace_back calls.
  void transform();

  /// Count + remark the pushes that are within reserved capacity but for which
  /// no no-capacity-check clone can be built. Diagnostics only — nothing is
  /// removed from safeToOptimize. Runs in evaluate-only too, so the clone
  /// shortfall is visible in the mode used to size the opportunity.
  void classifyCloneFeasibility();

  /// Count + reject folly F14 reserve()+insert-in-a-loop candidates. Hash
  /// containers have no capacity branch to eliminate; this measures the
  /// population without pretending otherwise.
  void countHashContainerCandidates();

  //===--------------------------------------------------------------------===//
  // Phase 1: auto-insert reserve(N) before push_back loops with no prior
  // reserve. Runs as a pre-step before the capacity-check elimination so the
  // two compose (insert an exact reserve -> the existing elimination removes
  // the now-redundant per-push capacity checks).
  //===--------------------------------------------------------------------===//

  /// Trip-count classification of an auto-reserve candidate loop, carrying the
  /// information needed to materialize the reserve count N before the loop.
  struct AutoReserveTripInfo {
    enum Kind {
      Unknown,   // cannot determine trip count at loop entry.
      Const,     // integer bound is a compile-time constant.
      Invariant, // integer bound is a loop-invariant value.
      RangeFor,  // iterator loop; N = source container size.
      SizeBound, // `i < c.size()` with c loop-invariant.
    } kind = Unknown;

    // Const: the constant loop bound (== trip count for canonical i=0,++ loop).
    int64_t constVal = 0;
    // Invariant: reload this address just before the loop (nullptr -> use
    // invariantVal directly, which is already defined outside the loop).
    mlir::Value invariantAddr;
    mlir::Value invariantVal;
    // SizeBound / RangeFor: the `.size()` callee to invoke before the loop and
    // a container "this" pointer (or a slot to reload) that dominates the loop.
    cir::FuncOp sizeCallee;
    mlir::Value containerThis; // dominating this-ptr (nullptr -> reload addr)
    mlir::Value containerAddr; // slot to reload to get the this-ptr

    // Diagnostics: set when a range_for / size_bound shape was POSITIVELY
    // matched (distinct std::vector source + hoisted begin()/end() for
    // range_for, or a real `i < container.size()` for size_bound) but the
    // source vector's size() is not instantiated in this TU, so N cannot be
    // materialized. Distinguishes this from a genuinely-unknown trip count.
    // kind stays Unknown (no behavior change); only the reject remark differs.
    bool sizeNotInstantiated = false;

    // Diagnostics: split the "Unknown" trip-count bucket into
    // its fundamental sub-reasons so the addressable share is not over-counted.
    // Like sizeNotInstantiated these only refine the reject remark/counter;
    // kind stays Unknown so the transform decision is unchanged.
    //
    // selfGrowth: a range_for / `i < c.size()` shape was recognized but the
    // iterated/sized container is the SAME object as the push target
    // (containerVsTarget == 0). Reserving Σ trips would need to model the
    // target growing as we push — a fundamental correctness gate.
    bool selfGrowth = false;
    // nonCanonicalIV: an integer induction-variable loop (`i < bound` with an
    // in-loop store to `i`) was found, but `i` is not a canonical
    // count-up-from- 0-by-1, so the trip count is not simply `bound`.
    // Fundamental (we must never under-reserve).
    bool nonCanonicalIV = false;
  };

  /// Build a module-wide map from a vector RecordDecl to its reserve() / size()
  /// cir.func (declaration or definition), so we can synthesize calls only to
  /// already-instantiated methods (avoids emitting references to
  /// un-instantiated template methods, which would fail to link).
  void buildVectorMethodMaps();

  /// Classify the trip count of `loop` for the push-target `targetAlloca`.
  AutoReserveTripInfo classifyTripCount(cir::LoopOpInterface loop,
                                        cir::AllocaOp targetAlloca);

  /// Insert reserve(N) before qualifying empty-vector push_back loops.
  void insertAutoReserves(PointsToAnalysis &pta);

  void runOnOperation() override final;
  void setASTContext(clang::ASTContext *astCtx);
  void setEvaluateOnly(bool value) { evaluateOnly = value; }

private:
  /// RecordDecl* -> reserve()/size() cir.func for that vector specialization.
  llvm::DenseMap<const clang::RecordDecl *, cir::FuncOp> reserveFuncMap;
  llvm::DenseMap<const clang::RecordDecl *, cir::FuncOp> sizeFuncMap;
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_VECTORRESERVEOPT_H
