//===- StructuredSCCP.h - Constant propagation through regions --*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_STRUCTUREDSCCP_H
#define CLANG_CIR_DIALECT_TRANSFORMS_STRUCTUREDSCCP_H

#include <memory>

namespace mlir {
class Pass;

std::unique_ptr<Pass> createStructuredSCCPPass();
} // namespace mlir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_STRUCTUREDSCCP_H
