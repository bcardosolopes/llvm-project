//===- DeadMovedFromDtor.h - elide destructors of moved-from objects -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_DEADMOVEDFROMDTOR_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_DEADMOVEDFROMDTOR_H

#include "PassDetail.h"
#include "PointsToAnalysis.h"
#include "clang/AST/ASTContext.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

namespace mlir {
#define GEN_PASS_DEF_DEADMOVEDFROMDTOR
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

using namespace cir;
using namespace mlir;

/// Eliminate the destructor of an object that is provably moved-from by the
/// time the destructor runs. The transform reasons purely about the use list of
/// the moved-from pointer; PointsToAnalysis is consulted read-only, and only to
/// sub-classify move sources that arrive via a load. Unlike cir-move-opt it
/// never needs LiveObjectAnalysis, since it never asks whether an object is
/// still live.
struct DeadMovedFromDtorPass
    : public mlir::impl::DeadMovedFromDtorBase<DeadMovedFromDtorPass> {
protected:
  clang::ASTContext *astCtx = nullptr;
  mlir::ModuleOp theModule;
  mlir::SymbolTable *symTable = nullptr;

  /// Evaluate-only (analysis-only / dry-run) mode: run the full detection and
  /// classification -- dominance analysis, all STATISTIC counters, and the
  /// applied/missed remarks -- but skip the IR-mutating dead-dtor erasure. Set
  /// by -fclangir-opt-evaluate-only.
  bool evaluateOnly = false;

  //===--------------------------------------------------------------------===//
  // Interprocedural analysis (IPA).
  //
  // Per-function summary describing which of the function's parameters are
  // "always moved": the parameter is consumed by a move-ctor (with the
  // parameter's pointee as the source) on every dynamic execution path that
  // exits the function. If true for parameter `i`, then any caller that
  // passes a local object as argument `i` sees the object in a moved-from
  // state on every exit path, so the destructor of that local can be elided
  // *provided destroying the moved-from state is a no-op*.
  //
  // That proviso is checked -- see provenNoOpForDtorRecord
  // below, which this path consults before erasing anything. It did not used
  // to be. An earlier version of this comment asserted "a moved-from dtor is a
  // no-op for standard library types" as if it were a precondition the pass
  // enforced, and it was not, in two separate ways: nothing restricted the
  // pass to standard library types (eligibility is purely structural -- see
  // isMoveConstructor and the alloca/ordering/dominance conditions), and
  // nothing verified the no-op property for the types it did reach. Destroying
  // a moved-from object is a no-op only if the move ctor released the source's
  // resources, which is a convention, not a rule -- a move ctor is permitted
  // to copy. Deleting a destructor that is not a no-op is a leak or a
  // use-after-free depending on the type; there was a runtime witness. See
  // clang/test/CIR/Transforms/dead-moved-from-dtor-nontrivial-moved-from.cpp
  // (the regression test for that defect) and
  // dead-moved-from-dtor-type-agnostic.cpp.
  //
  // V2 scope:
  //   - One or more move-ctor sites inside the callee whose source is the
  //     parameter (loaded from the indirect-arg alloca, possibly through a
  //     transparent cast / get_member / base-class chain).
  //   - Every function exit (cir.return) must be effectively dominated by
  //     at least one move-ctor site, reusing the existing
  //     effectivelyDominates() helper. This generalizes V1's single-move
  //     requirement to multi-exit functions where each branch consumes the
  //     parameter via its own move-ctor.
  //   - The parameter must not be passed to any other call that could
  //     observe it post-move (every other address use must strictly precede
  //     EVERY move site).
  //
  // V3+ TODOs:
  //   - Conditional moves where every branch moves into a SHARED downstream
  //     consumer (control-flow merge between move and exit).
  //   - Transitive callee summaries (param passed to another callee that
  //     itself always moves it).
  //   - Sub-object moves (param's field is moved instead of param itself).
  //
  // Conservatism rule: if any path through the callee fails to move the
  // parameter, the summary entry is `false`. False positives here cause
  // double-free, so we strictly require "always moved on every exit path".
  //===--------------------------------------------------------------------===//
  struct DtorElisionSummary {
    // Per-parameter: true iff the parameter is always moved-from on every
    // exit path of the function.
    llvm::SmallVector<bool> alwaysMovedParams;
    bool analyzed = false;
  };
  llvm::DenseMap<cir::FuncOp, DtorElisionSummary> dtorSummaryCache;
  llvm::DenseSet<cir::FuncOp> dtorAnalyzingFuncs;

public:
  DeadMovedFromDtorPass() = default;

  bool isMoveConstructor(cir::CallOp call);
  bool isDestructor(cir::CallOp call);
  bool isSameRecordType(cir::FuncOp moveFunc, cir::FuncOp dtorFunc);
  void eliminateDeadMovedFromDtors(PointsToAnalysisFor ptaFor);

  // IPA: compute / look up summary for a callee. Returns conservative empty
  // summary on recursion or for declaration-only functions.
  const DtorElisionSummary &getOrComputeDtorSummary(cir::FuncOp func);

  // IPA helper: per-parameter analysis. Method (not free function) so it
  // can call back into getOrComputeDtorSummary for transitive callee
  // summary lookups (V2).
  bool isParamAlwaysMoved(cir::FuncOp func, unsigned paramIdx);

  //===--------------------------------------------------------------------===//
  // Moved-from-state soundness.
  //
  // Whether destroying an object in the state `moveCtorFunc` leaves its source
  // in is provably a no-op. This is the precondition the pass historically
  // assumed; see the summary block comment above. Both the intraprocedural and
  // the IPA path must clear it before erasing a destructor call.
  //
  // The proof is deliberately narrow and one-directional: it either produces a
  // positive witness or refuses. Shape it recognizes:
  //
  //   1. Resolve the C1/D1 complete-object thin forwarders to the C2/D2
  //      base-object bodies that actually do the work.
  //   2. From the move ctor, compute what it leaves in the *source*: members
  //      it unconditionally stores a null/zero constant into ("nulled"), and
  //      members it move-constructs out of ("moved", recorded with the
  //      member's own move ctor). A member is named by the subobject that
  //      holds it (record type and byte offset, so inherited members are not
  //      confused with the derived record's own) and its index; union members
  //      are never named.
  //   3. Require every operation in the destructor body to be either pure, or
  //      guarded by a `cir.if` testing a nulled member against null on the
  //      branch that is therefore not taken, or a destructor call on a moved
  //      member whose own proof goes through recursively.
  //
  // Anything else -- an unconditional call, a loop, an unrecognized guard, a
  // member the move ctor did not clear -- is NotProven. That is a real loss of
  // fires (see the diff description), and it is the price of the pass being
  // sound.
  //===--------------------------------------------------------------------===//
  enum class MovedFromProof {
    /// Destroying the moved-from source has no observable effect.
    NoOp,
    /// The move constructor has no body here; the state is unknowable.
    MoveCtorNotVisible,
    /// Bodies visible, proof did not go through.
    NotProven,
  };

  /// `moveCtorFunc` is the move constructor that put the source in its
  /// moved-from state; `dtorFunc` is the destructor being considered for
  /// erasure. Both may be the C1/D1 forwarders; they are resolved internally.
  MovedFromProof provenNoOpAfterMove(cir::FuncOp moveCtorFunc,
                                     cir::FuncOp dtorFunc);

  /// Cache keyed on (move ctor, dtor) — record types repeat heavily within a
  /// TU and the proof walks two function bodies. `movedFromProofInProgress`
  /// breaks recursion through a member whose type contains itself.
  llvm::DenseMap<std::pair<mlir::Operation *, mlir::Operation *>,
                 MovedFromProof>
      movedFromProofCache;
  llvm::DenseSet<std::pair<mlir::Operation *, mlir::Operation *>>
      movedFromProofInProgress;

  /// IPA variant. On the interprocedural path the move constructor lives
  /// inside the callee -- possibly several summary hops away, and possibly not
  /// a move constructor at all (a transitively-moving call) -- so there is no
  /// single move-ctor call to hand to provenNoOpAfterMove. Instead, resolve
  /// every move constructor of the destructor's record type that this module
  /// defines and require ALL of them to prove: whichever one the callee
  /// actually used, the state is covered. No move ctor for the record in this
  /// TU means the state is unknowable, exactly as in the direct case.
  MovedFromProof provenNoOpForDtorRecord(cir::FuncOp dtorFunc);

  /// Lazily built index of the module's move constructors by record type,
  /// backing provenNoOpForDtorRecord.
  llvm::DenseMap<mlir::Type, llvm::SmallVector<mlir::Operation *, 2>>
      moveCtorsByRecord;
  bool moveCtorsByRecordBuilt = false;

  // IPA: extension of the main transform that, after intra-procedural
  // elimination, treats each "callee always moves param i" call site as a
  // synthetic move and eliminates the dtor of the caller's source object.
  void eliminateDtorsViaIPA();

  void runOnOperation() override final;
  // The copy and move calls already given a remark for keeping their source,
  // across the points-to analyses one run builds.
  llvm::DenseSet<mlir::Operation *> ptaCapturesReported;
  void setASTContext(clang::ASTContext *astCtx);
  void setEnableIntra(bool v) { enableIntra = v; }
  void setEnableIPA(bool v) { enableIPA = v; }
  void setEvaluateOnly(bool v) { evaluateOnly = v; }
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_DEADMOVEDFROMDTOR_H
