//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the attributes in the CIR dialect.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRATTRS_H
#define CLANG_CIR_DIALECT_IR_CIRATTRS_H

#include "mlir/Dialect/Ptr/IR/MemorySpaceInterfaces.h"
#include "mlir/IR/Attributes.h"
#include "mlir/IR/BuiltinAttributeInterfaces.h"
#include "clang/Basic/AddressSpaces.h"

#include "clang/CIR/Dialect/IR/CIROpsEnums.h"

#include "clang/CIR/Interfaces/CIRTypeInterfaces.h"

#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"

//===----------------------------------------------------------------------===//
// CIR Dialect Attrs
//===----------------------------------------------------------------------===//

namespace clang {
class FunctionDecl;
class RecordDecl;
class VarDecl;
} // namespace clang

namespace cir {
class ArrayType;
class BoolType;
class ComplexType;
class DataMemberType;
class IntType;
class MethodType;
class PointerType;
class RecordType;
class VectorType;

/// Base class for CIR attributes participating in the TBAA graph.
class TBAAAttr : public mlir::Attribute {
public:
  using Attribute::Attribute;

  /// Support LLVM type casting.
  static bool classof(Attribute attr);

  /// Required by DenseMapInfo to create empty and tombstone key.
  static TBAAAttr getFromOpaquePointer(const void *pointer) {
    return TBAAAttr(reinterpret_cast<const ImplType *>(pointer));
  }
};
} // namespace cir

#define GET_ATTRDEF_CLASSES
#include "clang/CIR/Dialect/IR/CIROpsAttributes.h.inc"

namespace cir {
class CIRDataLayout;

/// Union constants for passes (#cir.const_union).
///
/// A pass that writes member `k` of a union constant `c` calls
/// `setUnionMember(c, k, v, dl)`; one that updates a field inside the
/// active member reads it with `getUnionMemberValue(c, k)`, rebuilds that
/// value, and sets it back. Static storage starts zero, so a pass that
/// evaluates an initializer from `#cir.zero` gets `zero_padding` constants.

/// The value of field `member` of `unionConst`, a constant of a union type:
/// #cir.zero or #cir.undef of the member's type when the union is #cir.zero
/// or #cir.undef, the value when `member` is the active member of a
/// #cir.const_union, and null otherwise. A field that is not active is not
/// read through, so the caller declines.
mlir::TypedAttr getUnionMemberValue(mlir::TypedAttr unionConst,
                                    unsigned member);

/// The constant that a store of `value` to field `member` leaves in a union
/// that held `prev`, or null when no #cir.const_union expresses it: `prev`
/// is not #cir.zero, #cir.undef or a #cir.const_union, `value` does not have
/// the member's type, or the store leaves bytes of another member that is
/// larger than `member`. Bytes past the member are zero when they were zero
/// in `prev`.
mlir::TypedAttr setUnionMember(mlir::TypedAttr prev, unsigned member,
                               mlir::TypedAttr value, const CIRDataLayout &dl);

/// Whether `attr` holds a #cir.const_union at any depth.
bool containsConstUnion(mlir::Attribute attr);

/// `attr` with every #cir.const_union replaced by a constant of a record that
/// holds its value and its padding, and every record or array that holds one
/// rebuilt for the new types, as CIRGen builds such constants. Padding that a
/// rebuilt record needs between its members is zero with `zeroGapPadding`,
/// as CIRGen pads in C, and undefined otherwise, as in C++. The result's type
/// is the type of the LLVM constant. Returns `attr` when it holds no
/// #cir.const_union, and null when it cannot be rebuilt.
mlir::TypedAttr legalizeUnionConstants(mlir::TypedAttr attr,
                                       const CIRDataLayout &dl,
                                       bool zeroGapPadding = false);
} // namespace cir

#endif // CLANG_CIR_DIALECT_IR_CIRATTRS_H
