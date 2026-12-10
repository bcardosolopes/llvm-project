//===- AutoVarInit.h - The fill of -ftrivial-auto-var-init ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// `-ftrivial-auto-var-init` makes CIRGen fill each local declared without an
// initializer. `cir::getAutoVarInit` finds that fill on a use of a local, so
// that a pass can read it as the local's initial value rather than as an
// ordinary write.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_AUTOVARINIT_H
#define CLANG_CIR_DIALECT_TRANSFORMS_AUTOVARINIT_H

#include "mlir/IR/Value.h"

#include <cstdint>

namespace mlir {
class OpOperand;
class Operation;
} // namespace mlir

namespace cir {

/// The fill of `-ftrivial-auto-var-init` into a whole local of a fixed size,
/// as CIRGen writes it: a `cir.store` of a constant into the local, or a
/// `cir.libc.memset` of all its bytes through a bitcast of the local, each
/// with `cir.auto_init`.
struct AutoVarInitWrite {
  /// The `cir.store` or the `cir.libc.memset`.
  mlir::Operation *write = nullptr;
  /// The bitcast of the local that the memset writes through, or null.
  mlir::Operation *cast = nullptr;
  /// The constant the store writes, or null for a memset.
  mlir::Value value;
  /// The byte the memset writes into every byte of the local.
  uint64_t fillByte = 0;

  explicit operator bool() const { return write; }
  bool isMemSet() const { return !value; }
};

/// The fill that `use`, a use of the result of a `cir.alloca`, is part of:
/// the use by the fill's `cir.store`, or by the bitcast of its
/// `cir.libc.memset`. Empty for any other use.
AutoVarInitWrite getAutoVarInit(mlir::OpOperand &use);

} // namespace cir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_AUTOVARINIT_H
