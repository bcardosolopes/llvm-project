//===- MemberwiseCoercion.h - Coerce records member by member ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_TARGETLOWERING_MEMBERWISECOERCION_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_TARGETLOWERING_MEMBERWISECOERCION_H

#include "mlir/IR/Builders.h"
#include "mlir/IR/Value.h"
#include "clang/CIR/Dialect/IR/CIRDataLayout.h"

namespace cir {

/// The value of `coercedType` whose bytes are those of the record value
/// `record`, built from the record's members, or a null value if the record or
/// the coerced type has a shape this does not build: a union, a member that is
/// not an integer, pointer or floating-point scalar (a `bool` is not one),
/// more than 16 scalars, an integer piece of the coerced type with a hole
/// between members or with padding of the record after them, or a
/// big-endian target. A record loaded from memory other than a local also gets
/// a null value: reading that memory through a pointer cast is as cheap.
mlir::Value buildMemberwiseCoercedValue(mlir::OpBuilder &builder,
                                        mlir::Location loc, mlir::Value record,
                                        mlir::Type coercedType,
                                        const CIRDataLayout &layout);

/// Stores `coerced`, a value of a record's coerced type, into the record at
/// `dst` member by member, and returns true; or returns false without writing
/// anything if the shapes are ones buildMemberwiseCoercedValue does not build.
bool storeMemberwiseCoercedValue(mlir::OpBuilder &builder, mlir::Location loc,
                                 mlir::Value coerced, mlir::Value dst,
                                 uint64_t dstAlignment,
                                 const CIRDataLayout &layout);

} // namespace cir

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_TARGETLOWERING_MEMBERWISECOERCION_H
