//===- ContainerDataFlow.h - Container fact transfer functions -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The transfer functions of the container state analysis
// (ContainerStateAnalysis.h): how each classified libc++ member, each
// unknown call, each store and each region branch changes the facts
// (ContainerFacts.h) of the tracked objects of one function. The driver in
// ContainerStateAnalysis.cpp decides what is tracked and runs the solver.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERDATAFLOW_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERDATAFLOW_H

#include "ContainerFacts.h"
#include "StdQueries.h"

#include "mlir/Analysis/DataFlow/DenseAnalysis.h"
#include "llvm/ADT/MapVector.h"

namespace cir::stdlib {

/// Options shared by the analysis and its clients.
struct ContainerAnalysisOptions {
  /// Assume a callee that takes the object by const reference neither changes
  /// it nor keeps its address. Not guaranteed by the language (const_cast on
  /// a non-const object is legal); off by default and counted separately.
  bool trustConstRef = false;
};

/// The local alloca an address points into (through casts, member and
/// base-class projections), or null.
cir::AllocaOp traceAddrToAlloca(mlir::Value addr);

using FactMap = llvm::SmallDenseMap<mlir::Value, ContainerFacts, 4>;

struct FunctionContext {
  /// Values that are a tracked object itself: results of std::move and
  /// friends, and reloads of a reference slot holding its address.
  const llvm::DenseMap<mlir::Value, mlir::Value> *alias = nullptr;
  mlir::Value canon(mlir::Value v) const {
    auto it = alias->find(v);
    return it == alias->end() ? v : it->second;
  }
  bool isTracked(mlir::Value v) const { return tracked.count(canon(v)); }
  cir::FuncOp fn;
  mlir::SymbolTableCollection *symbols;
  ContainerAnalysisOptions options;
  llvm::DenseMap<mlir::Value, StdRecordInfo> tracked;
  const llvm::MapVector<mlir::Operation *, StdCallInfo> *stdCalls;
  /// Loops and switches with break/continue edges, and the tracked objects
  /// each of them mentions; `true` when it may also write escaped memory.
  struct Irregular {
    /// Tracked objects used inside, with whether a use inside may let the
    /// address escape (the missing edges may carry that escape out).
    llvm::SmallVector<std::pair<mlir::Value, bool>> mentioned;
    /// Whether anything inside may write escaped memory.
    bool writes = false;
  };
  llvm::DenseMap<mlir::Operation *, Irregular> irregular;
  WriteFreeCache writeFreeCache;
  ParamSummaryCache paramCache;
};

class ContainerStateDataFlow
    : public mlir::dataflow::DenseForwardDataFlowAnalysis<ContainerLattice> {
public:
  ContainerStateDataFlow(mlir::DataFlowSolver &solver, FunctionContext &ctx)
      : DenseForwardDataFlowAnalysis(solver), ctx(ctx) {}

  mlir::LogicalResult visitOperation(mlir::Operation *op,
                                     const ContainerLattice &before,
                                     ContainerLattice *after) override;
  void visitCallControlFlowTransfer(
      mlir::CallOpInterface call, mlir::dataflow::CallControlFlowAction action,
      const ContainerLattice &before, ContainerLattice *after) override;
  void visitRegionBranchControlFlowTransfer(
      mlir::RegionBranchOpInterface branch, std::optional<unsigned> regionFrom,
      std::optional<unsigned> regionTo, const ContainerLattice &before,
      ContainerLattice *after) override;
  void setToEntryState(ContainerLattice *lattice) override;

private:
  FunctionContext &ctx;

  FactMap copyFacts(const ContainerLattice &before) const;
  void havocEscaped(FactMap &facts) const;
  void escape(FactMap &facts, mlir::Value object) const;
  void applyStdCall(const StdCallInfo &info, FactMap &facts) const;
  void applyUnknownCall(cir::CallOp call, FactMap &facts) const;
  bool callMayWriteMemory(cir::CallOp call) const;
};

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERDATAFLOW_H
