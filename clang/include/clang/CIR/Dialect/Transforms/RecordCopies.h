//===- RecordCopies.h - Record values the way clang emits them -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// `cir-record-copies`: rewrites whole-record loads and stores on flat ClangIR
// into the forms clang emits, so that no record value reaches the LLVM dialect
// as a first-class aggregate: nothing for an empty record, `cir.copy` for a
// copy, a memset for a zero store, member loads for member reads.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_RECORDCOPIES_H
#define CLANG_CIR_DIALECT_TRANSFORMS_RECORDCOPIES_H

#include <memory>

namespace mlir {
class Pass;

std::unique_ptr<Pass> createCIRRecordCopiesPass();
} // namespace mlir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_RECORDCOPIES_H
