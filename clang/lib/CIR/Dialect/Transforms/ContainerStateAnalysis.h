//===- ContainerStateAnalysis.h - Facts about string and vector objects ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A forward dense dataflow analysis, on MLIR's DataFlowSolver, over the
// structured CIR of one function. For each tracked container object (a local
// alloca of std::string or std::vector<T> whose address is only handed to
// calls) it computes, at every program point:
//
//   - the size as an interval;
//   - a lower bound on the capacity;
//   - for strings, the representation (short: in the inline buffer; long:
//     heap allocated) and, when it is known exactly, the contents;
//   - whether the object's address has escaped to unknown code;
//   - the operation that last changed its header (size, capacity,
//     representation), when that is unique.
//
// Calls are recognized through the raised standard-library layer
// (StdLibrary.h). Soundness rules, enforced here rather than by callers:
//
//   - an unknown call that receives the object resets it and marks it
//     escaped; once escaped, every call that may write memory resets it;
//   - a break or continue goes where it goes: to the exit of its loop or
//     switch, or to the step or condition of its loop, also when it is
//     nested in scopes, ifs, ternaries and cleanup scope bodies
//     (getContainerJumpTarget);
//   - switches with breaks reset the objects they mention on every edge;
//   - exception regions (catch handlers, shared cleanups) start from the
//     unknown state and the shared cleanup never flows back to the normal
//     path (it ends by resuming the unwind);
//   - functions with any other control flow the region-branch interfaces do
//     not describe are not analyzed (hasUnmodeledControlFlowForContainers).
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERSTATEANALYSIS_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERSTATEANALYSIS_H

#include "ContainerDataFlow.h"

#include "mlir/Analysis/DataFlow/DenseAnalysis.h"
#include "mlir/Analysis/DataFlowFramework.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include <limits>
#include <memory>
#include <optional>
#include <string>

namespace cir::stdlib {

/// A tracked object and what the layer knows about its type.
struct TrackedObject {
  mlir::Value alloca;
  StdRecordInfo record;
};

struct ContainerStateAnalysisImplCtx;

/// Per-function driver around the dataflow solver.
class ContainerStateAnalysis {
public:
  ContainerStateAnalysis(cir::FuncOp fn, mlir::SymbolTableCollection &symbols,
                         ContainerAnalysisOptions options = {});
  ~ContainerStateAnalysis();

  /// False when the function has nothing to track or could not be analyzed.
  bool isValid() const { return valid; }

  llvm::ArrayRef<TrackedObject> getTrackedObjects() const { return tracked; }
  const TrackedObject *lookupTracked(mlir::Value object) const;
  /// The tracked object a value stands for (std::move results and reloads of
  /// a reference slot stand for the object), or the value itself.
  mlir::Value canonical(mlir::Value v) const;
  /// The object and every value that stands for it.
  llvm::SmallVector<mlir::Value> valuesOf(mlir::Value object) const;

  /// The facts about `object` immediately before / after `op`. Unknown facts
  /// for untracked objects, unreachable points and points inside exception
  /// regions.
  ContainerFacts getFactsBefore(mlir::Operation *op, mlir::Value object) const;
  ContainerFacts getFactsAfter(mlir::Operation *op, mlir::Value object) const;

  /// True when `op` lies in an exception region (a catch handler, a shared
  /// cleanup, or the cleanup region of a call): no transform may rely on the
  /// facts there.
  static bool isInExceptionRegion(mlir::Operation *op);

  /// Has the address of `object` escaped before `op` (or inside `region`)?
  bool isEscapedBefore(mlir::Operation *op, mlir::Value object) const;
  bool mayEscapeIn(mlir::Value object, mlir::Region &region) const;

  /// The classified call info for each classified call in the function.
  const llvm::MapVector<mlir::Operation *, StdCallInfo> &getStdCalls() const {
    return stdCalls;
  }

private:
  bool valid = false;
  cir::FuncOp fn;
  mlir::SymbolTableCollection &symbols;
  ContainerAnalysisOptions options;
  llvm::SmallVector<TrackedObject> tracked;
  llvm::DenseMap<mlir::Value, mlir::Value> aliases;
  llvm::MapVector<mlir::Operation *, StdCallInfo> stdCalls;
  // Declared before the solver: the solver's analysis refers to it.
  std::unique_ptr<ContainerStateAnalysisImplCtx> implCtx;
  std::unique_ptr<mlir::DataFlowSolver> solver;
};

/// The loop or switch a cir.break or cir.continue leaves, when the container
/// analyses model where it goes; null otherwise. Between the jump and its
/// target there may be only cir.scope ops without a cleanup region, cir.if
/// and cir.ternary ops, and the body region of cir.cleanup.scope ops:
/// leaving them runs nothing on the normal path (CIRGen emits the normal
/// cleanups inline before the jump; a cleanup scope's cleanup region runs
/// only on unwinding). A continue must sit in the body region of a loop
/// whose step region (or condition, without a step) has a block. A break
/// may also sit in a case of a switch whose region holds only cases, or
/// directly in a switch region. A jump out of a try, the cleanup region of a
/// cleanup scope, a scope with a cleanup region, a loop's condition or step,
/// or any other op is not modeled.
mlir::Operation *getContainerJumpTarget(mlir::Operation *jump);

/// Like cir::hasUnmodeledControlFlow (goto, label, indirect branch, a switch
/// whose cases are not the direct children of its one-block region), but a
/// break or continue counts only when getContainerJumpTarget cannot resolve
/// it. The container analyses route those jumps themselves.
bool hasUnmodeledControlFlowForContainers(mlir::Operation *op);

} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_CONTAINERSTATEANALYSIS_H
