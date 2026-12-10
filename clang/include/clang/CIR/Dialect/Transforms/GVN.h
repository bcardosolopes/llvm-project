//===- GVN.h - Value numbering on structured ClangIR -----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The entry point of `cir-gvn` (Passes.td, GVN.cpp).
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_GVN_H
#define CLANG_CIR_DIALECT_TRANSFORMS_GVN_H

#include <memory>

namespace mlir {
class Pass;

/// Value numbering, redundant load elimination and store-to-load forwarding
/// on one structured ClangIR function.
std::unique_ptr<Pass> createCIRGVNPass();
} // namespace mlir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_GVN_H
