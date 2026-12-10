//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the types in the CIR dialect.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRTYPES_H
#define CLANG_CIR_DIALECT_IR_CIRTYPES_H

#include "mlir/IR/Attributes.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Types.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Interfaces/MemorySlotInterfaces.h"
#include "clang/Basic/AddressSpaces.h"
#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIROpsEnums.h"
#include "clang/CIR/Interfaces/CIRTypeInterfaces.h"

namespace cir {

namespace detail {
struct RecordTypeStorage;
} // namespace detail

bool isValidFundamentalIntWidth(unsigned width);

/// Returns true if the type is a CIR sized type.
///
/// Types are sized if they implement SizedTypeInterface and
/// return true from its method isSized.
///
/// Unsized types are those that do not have a size, such as
/// void, or abstract types.
bool isSized(mlir::Type ty);

/// Returns true if lowering the C++ ABI changes this type as a record member:
/// it is a member pointer, or holds one through pointers, arrays, vectors,
/// function types or unnamed records. Named records are not looked into; they
/// are identified, and lowered in place on their own.
bool containsMemberPointer(mlir::Type ty);

//===----------------------------------------------------------------------===//
// AddressSpace helpers
//===----------------------------------------------------------------------===//
cir::TargetAddressSpaceAttr toCIRTargetAddressSpace(mlir::MLIRContext &context,
                                                    clang::LangAS langAS);

cir::LangAddressSpace toCIRLangAddressSpace(clang::LangAS langAS);

/// Convert a LangAS to the appropriate address space attribute interface.
/// Returns a MemorySpaceAttrInterface.
mlir::ptr::MemorySpaceAttrInterface
toCIRLangAddressSpaceAttr(mlir::MLIRContext *ctx, clang::LangAS langAS);

bool isSupportedCIRMemorySpaceAttr(
    mlir::ptr::MemorySpaceAttrInterface memorySpace);

bool isMatchingAddressSpace(mlir::ptr::MemorySpaceAttrInterface cirAS,
                            clang::LangAS as);

} // namespace cir

//===----------------------------------------------------------------------===//
// CIR Dialect Tablegen'd Types
//===----------------------------------------------------------------------===//

namespace cir {

#include "clang/CIR/Dialect/IR/CIRTypeConstraints.h.inc"

} // namespace cir

#define GET_TYPEDEF_CLASSES
#include "clang/CIR/Dialect/IR/CIROpsTypes.h.inc"

namespace cir {
/// The name that identifies a record across translation units: its mangled
/// name when it has one (RecordType::getMangledName), otherwise its printed
/// name, and empty for an anonymous record. A local mangled name is unique
/// only within its unit (RecordType::isMangledNameLocal).
llvm::StringRef getRecordIdentity(RecordType record);

/// Whether the record's name is its mangled name (-cir-record-names-mangled),
/// with any suffix after it: `.base` for a base-subobject layout, `.m<N>`
/// for a copy cir-link renamed.
bool isRecordNameMangled(RecordType record);

/// The record's name for people and for code that reads C++ names: its name,
/// or, when that is its mangled name, the demangled type with the same
/// suffix ("std::__ndk2::vector<int, std::__ndk2::allocator<int>>",
/// "ns::Foo.base"). Empty for an anonymous record.
std::string getRecordDisplayName(RecordType record);
} // namespace cir

#endif // CLANG_CIR_DIALECT_IR_CIRTYPES_H
