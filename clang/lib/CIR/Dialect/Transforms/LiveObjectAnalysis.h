//===- LiveObjectAnalysis.h - Live object analysis -----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_LIVEOBJECTANALYSIS_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_LIVEOBJECTANALYSIS_H

#include "PointsToAnalysis.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/Value.h"
#include "mlir/Pass/AnalysisManager.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"

using ObjectSet = llvm::SmallSetVector<mlir::Value, 8>;

struct LiveObjectAnalysis {
protected:
  // Compute a points-to analysis.
  PointsToAnalysis &pta;

  // Track set of live objects.
  llvm::DenseMap<mlir::Operation *, ObjectSet> gen, kill, in, out;

  // valPointsTo inverted: object -> the pointers whose points-to set holds it.
  // Built once in analyze(); valid only while valPointsTo is not mutated, which
  // holds for the whole of analyze().
  llvm::DenseMap<mlir::Value, llvm::SmallVector<mlir::Value, 4>> pointedBy;

  // Working set for solver.
  llvm::SetVector<mlir::Operation *> workset;
  // State of the work-item order under -cir-live-object-test-shuffle-seed.
  uint64_t shuffleState = 0;

  // Budgets. The per-function op limit matches PointsToAnalysis: functions
  // PTA surrendered are already degraded for every consumer (no points-to
  // evidence, so most gates reject), which makes surrendering liveness there
  // too nearly free. The live-set tripwire bounds the fixpoint's quadratic
  // term directly: cost per visit grows with set size, so an unbounded set
  // is an unbounded visit.
  static constexpr unsigned MaxFunctionOperations = 5000;
  static constexpr unsigned MaxLiveSetSize = 1024;

  // Functions the budgets rejected; their objects were never initialized, so
  // every query must answer conservatively for them -- see isLastUse/getIn.
  llvm::DenseSet<mlir::Operation *> bailedFunctions;

  bool ownDtorEndsLife = false;
  llvm::DenseMap<mlir::Attribute, bool> dtorCallees;
  bool isOwnDestructorCall(mlir::OpOperand &use, mlir::Value obj);

public:
  LiveObjectAnalysis(mlir::Operation *op, mlir::AnalysisManager &am);
  // Over a points-to analysis the caller owns, for a consumer that builds both
  // per function instead of through the AnalysisManager (see
  // PointsToAnalysis::solvesPerFunction).
  LiveObjectAnalysis(mlir::Operation *op, PointsToAnalysis &pta);
  // `ownDtorEndsLife`: a destructor call whose `this` is the object's own
  // alloca does not read the object for liveness purposes; see
  // -cir-move-opt-own-dtor-ends-life in MoveOpt.cpp.
  LiveObjectAnalysis(mlir::Operation *op, PointsToAnalysis &pta,
                     bool ownDtorEndsLife);

  // Non-copyable, for the same reason as PointsToAnalysis: four DenseMaps of
  // live-object sets keyed by operation, duplicated by a stray `auto`.
  LiveObjectAnalysis(const LiveObjectAnalysis &) = delete;
  LiveObjectAnalysis &operator=(const LiveObjectAnalysis &) = delete;

  bool isLastUse(mlir::OpOperand &use);

  const ObjectSet &getIn(mlir::Operation *op);
  const ObjectSet &getOut(mlir::Operation *op);

protected:
  // Union the IN sets of what follows `op` once it completes.
  void unionExit(ObjectSet &opOut, mlir::Operation *op);

  // Union the IN sets of the handler and exception cleanup regions an
  // exception thrown by `op` may enter.
  void unionUnwindSuccessors(ObjectSet &opOut, mlir::Operation *op);

  void unionEntries(ObjectSet &opOut,
                    mlir::RegionBranchOpInterface regionBranch);

  void unionSuccessors(ObjectSet &opOut, mlir::Region *region);
  void unionSuccessors(ObjectSet &opOut, mlir::Block *block);
  void unionSuccessors(ObjectSet &opOut, mlir::Operation *op);

  void enqueueExits(mlir::Region *region);
  void enqueueExits(mlir::Operation *op);

  void enqueuePredecessors(mlir::Region *region);
  void enqueuePredecessors(mlir::Block *block);
  void enqueuePredecessors(mlir::Operation *op);

  // True when `op` sits inside a function `bailedFunctions` rejected.
  bool inBailedFunction(mlir::Operation *op) const;

  // Reject functions over MaxFunctionOperations before analyzing.
  void rejectOversizedFunctions(mlir::Operation *op);

  void initialize(mlir::Value obj);
  void compute();
  void analyze(mlir::Operation *op);
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_LIVEOBJECTANALYSIS_H
