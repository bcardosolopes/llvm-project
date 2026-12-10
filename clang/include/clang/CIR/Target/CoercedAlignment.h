//===- CoercedAlignment.h - The coerced-alignment fix -----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// -cir-fix-coerced-alignment (on by default): CallConvLowering aligns a
// coerced access by the storage its address points at, not by an alloca it
// reaches through a load or a pointer stride, and copies a coerced value from
// the alloca it was loaded from, not from one such an alloca; LowerToLLVM adds
// constant offsets with their signs when it works out a known alignment.
// With -cir-fix-coerced-alignment=false, these claim what they did before
// the fix: more than the storage has, in places.
//
// -cir-report-coerced-alignment: whether or not the fix is on, print one line
// on stderr for each place the fix changes, as
//   CIRALIGN <tab> what <tab> function <tab> location <tab> before <tab>
//   after <tab> type
// where `what` is `align` (a coerced access's alignment), `copy-source` (the
// alloca a coerced value is copied from; before and after are 1 for one and 0
// for none) or `known` (LowerToLLVM's known alignment).
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_TARGET_COERCEDALIGNMENT_H
#define CLANG_CIR_TARGET_COERCEDALIGNMENT_H

#include "mlir/IR/Value.h"
#include "llvm/ADT/StringRef.h"

namespace cir {

bool fixCoercedAlignment();
bool reportCoercedAlignment();

/// One CIRALIGN line for `at`, if `before` and `after` differ.
void reportCoercedAlignmentChange(llvm::StringRef what, mlir::Value at,
                                  uint64_t before, uint64_t after);

} // namespace cir

#endif // CLANG_CIR_TARGET_COERCEDALIGNMENT_H
