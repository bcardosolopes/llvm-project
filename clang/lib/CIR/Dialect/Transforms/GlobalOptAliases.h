//===- GlobalOptAliases.h - LLVM GlobalOpt's alias rules on ClangIR -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_GLOBALOPTALIASES_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_GLOBALOPTALIASES_H

#include "mlir/IR/BuiltinOps.h"

namespace cir {

struct GlobalAliasStats {
  unsigned resolved = 0;
  unsigned removed = 0;
  unsigned keptUnknownUse = 0;
  unsigned keptType = 0;
  unsigned canonicalized = 0;
};

/// LLVM GlobalOpt's OptimizeGlobalAliases, repeated until it changes nothing,
/// as GlobalOpt's main loop repeats it. Returns whether the module changed.
bool optimizeGlobalAliases(mlir::ModuleOp module, GlobalAliasStats &stats);

/// LLVM's CanonicalizeAliasesPass: every alias names the object at the end of
/// its chain of aliases. Returns whether the module changed.
bool canonicalizeAliases(mlir::ModuleOp module, GlobalAliasStats &stats);

} // namespace cir

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_GLOBALOPTALIASES_H
