//===- FlatCFGCleanup.h - Block cleanup on flat ClangIR ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_FLATCFGCLEANUP_H
#define CLANG_CIR_DIALECT_TRANSFORMS_FLATCFGCLEANUP_H

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <memory>

namespace mlir {
class FlatSymbolRefAttr;
class ModuleOp;
class Pass;
class StringAttr;

std::unique_ptr<Pass> createCIRFlatCFGCleanupPass();
} // namespace mlir

namespace cir {
class FuncOp;

/// What the cleanup may also do.
struct FlatCFGCleanupOptions {
  /// Whether the direct callee named cannot unwind, as functionCannotUnwind
  /// decides from its attributes. When set, a `cir.try_call` that the
  /// conversion would mark `nounwind` becomes a `cir.call` and a `cir.br` to
  /// its normal destination, and a block that only branches may be bypassed
  /// from the normal edge of a `cir.try_call`.
  llvm::function_ref<bool(mlir::FlatSymbolRefAttr)> cannotUnwind;
  /// Only turn those calls into plain calls and erase the blocks that the
  /// entry block no longer reaches, such as the landing pads only they
  /// reached: no branch is folded, no block joins another or is bypassed.
  bool callsOnly = false;
};

/// Whether the conversion marks `func` `nounwind`: it is not an alias, and its
/// extra attributes hold `nothrow`, or a pure or const side effect.
bool functionCannotUnwind(FuncOp func);

/// The names of the functions of `module` for which functionCannotUnwind
/// holds.
llvm::DenseSet<mlir::StringAttr>
functionsThatCannotUnwind(mlir::ModuleOp module);

/// Removes the blocks that flattening leaves and LLVM's SimplifyCFG would only
/// remove, in a function whose body is flat and whose gotos GotoSolver has
/// resolved: a `cir.brcond` on a constant becomes a `cir.br`, blocks that no
/// edge reaches go, a block joins its single predecessor when that ends in a
/// `cir.br` to it, and the predecessors of an argument-less block that holds
/// only a `cir.br` branch past it. Returns whether the function changed.
bool cleanupFlatCFG(FuncOp func,
                    const FlatCFGCleanupOptions *options = nullptr);
} // namespace cir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_FLATCFGCLEANUP_H
