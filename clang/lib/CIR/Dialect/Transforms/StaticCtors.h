//===- StaticCtors.h - Evaluate a unit's static constructors ----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_STATICCTORS_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_STATICCTORS_H

#include "mlir/IR/BuiltinOps.h"

#include <cstdint>

namespace cir {

struct StaticCtorStats {
  unsigned evaluated = 0;
  unsigned atExitRemoved = 0;
  /// Constructors refused by each limit, and by the p3 rule.
  unsigned loopBudgetRefused = 0;
  unsigned opBudgetRefused = 0;
  unsigned nonZeroRefused = 0;
  unsigned p3Refused = 0;
  /// Non-zero bytes the committed loop folds created.
  uint64_t loopNonZeroBytes = 0;
};

/// What one constructor's evaluation may run before it fails.
struct StaticCtorBudget {
  unsigned loopIterations = 4096;
  unsigned operations = 1000000;
  /// The bytes a fold that ran a loop may make non-zero; no limit unless an
  /// app sets one (a size-first app may).
  unsigned loopNonZeroBytes = ~0u;
};

/// What LLVM's GlobalOpt does with a translation unit's static constructors
/// (llvm/lib/Transforms/IPO/GlobalOpt.cpp, optimizeGlobalsInModule, without
/// the merged-module !static_init_unit rule): until nothing changes, each
/// entry of `cir.global_ctors` in priority order is evaluated as
/// llvm::Evaluator evaluates it and, if it evaluates, its writes become the
/// initializers of the variables it wrote and the entry goes; then every
/// `__cxa_atexit` or `atexit` registration of an empty function goes.
/// Every semantic refusal of llvm::Evaluator applies; refusals that come only
/// from the shape of classic's IR do not (records written as records, copies
/// through allocas by the alloca's elements, structured loops run within
/// `budget`). Where LLVM still tries the later entries of a priority after
/// one failed, no entry after a failed one is tried in that round.
/// Returns whether the module changed.
bool evaluateStaticCtors(mlir::ModuleOp module, StaticCtorStats &stats,
                         const StaticCtorBudget &budget = {});

} // namespace cir

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_STATICCTORS_H
