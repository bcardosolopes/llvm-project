//===- StructuredInliner.h - Inline small callees on structured CIR -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_STRUCTUREDINLINER_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_STRUCTUREDINLINER_H

#include "mlir/IR/SymbolTable.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

namespace cir {

/// Which calls `-clangir-structured-inline` inlines.
enum class StructuredInlinePolicy {
  /// The option is off.
  Off,
  /// The calls of a loop, where the loop pass then changes the loop's code
  /// (see cir-loop-opt's `inline`).
  Fires,
  /// Every call inside a loop.
  Loops,
  /// Every call.
  All,
  /// The compile's inliner of a link-time compile: always_inline, small and
  /// single-use callees, everywhere (`policy=slot-a`).
  SlotA,
};

/// The policy and callee size limit the command line asks for.
StructuredInlinePolicy structuredInlinePolicyFromCommandLine();
unsigned structuredInlineThresholdFromCommandLine();

/// Whether the dynamic linker may replace `func`'s definition with another
/// library's, so that its body is not the one that runs: an interposable
/// linkage, or, in a module built with `-fsemantic-interposition`, any
/// definition that is neither `dso_local` nor local, as LLVM's
/// `GlobalValue::isInterposable` says. No inliner inlines it.
bool isInterposableDefinition(cir::FuncOp func);

/// Inlines the small callees of the direct calls inside `caller`'s loops,
/// as the structured inliner does, up to `rounds` deep; with `within`, only
/// the calls nested in that op. Returns how many calls it inlined.
unsigned inlineLoopCalls(cir::FuncOp caller, mlir::SymbolTable &symbols,
                         unsigned threshold, unsigned rounds,
                         mlir::Operation *within = nullptr);

} // namespace cir

#endif
