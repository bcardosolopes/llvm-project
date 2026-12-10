//===- GenericCanonicalize.h - Goto-safe canonicalize ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// `cir-generic-canonicalize`: MLIR's canonicalize for structured ClangIR that
// may hold gotos. On a function without a `cir.label` it does what
// `cir.func(canonicalize)` does. On a function with one it does less: one
// round of the same patterns and folders, without erasing blocks or
// simplifying regions, so the blocks that only gotos reach stay.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_GENERICCANONICALIZE_H
#define CLANG_CIR_DIALECT_TRANSFORMS_GENERICCANONICALIZE_H

#include <memory>

namespace mlir {
class Pass;

std::unique_ptr<Pass> createCIRGenericCanonicalizePass();
} // namespace mlir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_GENERICCANONICALIZE_H
