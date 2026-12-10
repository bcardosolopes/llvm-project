//===- OverwrittenVPtrStores.h - Erase vptr stores overwritten --*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_OVERWRITTENVPTRSTORES_H
#define CLANG_CIR_DIALECT_TRANSFORMS_OVERWRITTENVPTRSTORES_H

#include "mlir/Pass/Pass.h"

#include <memory>

namespace mlir {

std::unique_ptr<Pass> createCIROverwrittenVPtrStoresPass();

} // namespace mlir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_OVERWRITTENVPTRSTORES_H
