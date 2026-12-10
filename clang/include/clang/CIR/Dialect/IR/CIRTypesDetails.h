//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains implementation details, such as storage structures, of
// CIR dialect types.
//
//===----------------------------------------------------------------------===//
#ifndef CIR_DIALECT_IR_CIRTYPESDETAILS_H
#define CIR_DIALECT_IR_CIRTYPESDETAILS_H

#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/Support/LogicalResult.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "llvm/ADT/Hashing.h"

#include <optional>

namespace cir {
namespace detail {

//===----------------------------------------------------------------------===//
// CIR RecordTypeStorage
//===----------------------------------------------------------------------===//

/// Type storage for CIR record types.
struct RecordTypeStorage : public mlir::TypeStorage {
  struct KeyTy {
    llvm::ArrayRef<mlir::Type> members;
    mlir::StringAttr name;
    bool incomplete;
    bool packed;
    bool padded;
    RecordType::RecordKind kind;
    cir::ASTRecordDeclInterface ast;

    KeyTy(llvm::ArrayRef<mlir::Type> members, mlir::StringAttr name,
          bool incomplete, bool packed, bool padded,
          RecordType::RecordKind kind, cir::ASTRecordDeclInterface ast = {})
        : members(members), name(name), incomplete(incomplete), packed(packed),
          padded(padded), kind(kind), ast(ast) {}
  };

  llvm::ArrayRef<mlir::Type> members;
  mlir::StringAttr name;
  bool incomplete;
  bool packed;
  bool padded;
  RecordType::RecordKind kind;
  cir::ASTRecordDeclInterface ast;
  /// For a padded union, the index of the member that CIRGen chose as its
  /// storage, when RecordType::getStorageMember cannot infer it. It is not
  /// part of the key: only identified records carry it.
  std::optional<unsigned> unionStorageIndex;
  /// The Itanium mangling of the C or C++ type the record stands for (see
  /// RecordType::getMangledName), and how far the name is unique. Not part
  /// of the key: only identified records carry it.
  mlir::StringAttr mangledName;
  RecordType::MangledScope mangledScope = RecordType::MangledScope::ODR;

  RecordTypeStorage(llvm::ArrayRef<mlir::Type> members, mlir::StringAttr name,
                    bool incomplete, bool packed, bool padded,
                    RecordType::RecordKind kind,
                    cir::ASTRecordDeclInterface ast = {})
      : members(members), name(name), incomplete(incomplete), packed(packed),
        padded(padded), kind(kind), ast(ast) {
    assert((name || !incomplete) && "Incomplete records must have a name");
  }

  KeyTy getAsKey() const {
    return KeyTy(members, name, incomplete, packed, padded, kind, ast);
  }

  bool operator==(const KeyTy &key) const {
    if (name)
      return (name == key.name) && (kind == key.kind);
    return std::tie(members, name, incomplete, packed, padded, kind) ==
           std::tie(key.members, key.name, key.incomplete, key.packed,
                    key.padded, key.kind);
  }

  static llvm::hash_code hashKey(const KeyTy &key) {
    if (key.name)
      return llvm::hash_combine(key.name, key.kind);
    return llvm::hash_combine(key.members, key.incomplete, key.packed,
                              key.padded, key.kind);
  }

  static RecordTypeStorage *construct(mlir::TypeStorageAllocator &allocator,
                                      const KeyTy &key) {
    return new (allocator.allocate<RecordTypeStorage>()) RecordTypeStorage(
        allocator.copyInto(key.members), key.name, key.incomplete, key.packed,
        key.padded, key.kind, key.ast);
  }

  /// Mutates the members and attributes an identified record.
  ///
  /// Once a record is mutated, it is marked as complete, preventing further
  /// mutations. Anonymous records are always complete and cannot be mutated.
  /// This method does not fail if a mutation of a complete record does not
  /// change the record.
  llvm::LogicalResult mutate(mlir::TypeStorageAllocator &allocator,
                             llvm::ArrayRef<mlir::Type> members, bool packed,
                             bool padded,
                             cir::ASTRecordDeclInterface ast = {}) {
    // Anonymous records cannot mutate.
    if (!name)
      return llvm::failure();

    // Mutation of complete records are allowed if they change nothing, or
    // if they only update member types (e.g., during CXX ABI lowering where
    // MethodType/DataMemberType members are replaced with their lowered forms).
    if (!incomplete) {
      if ((this->members == members) && (this->packed == packed) &&
          (this->padded == padded))
        return mlir::success();
      // Allow re-mutation if only member types changed (same count, same
      // packed/padded).
      if ((this->members.size() == members.size()) &&
          (this->packed == packed) && (this->padded == padded)) {
        this->members = allocator.copyInto(members);
        return mlir::success();
      }
      return mlir::failure();
    }

    // Mutate incomplete record.
    this->members = allocator.copyInto(members);
    this->packed = packed;
    this->padded = padded;
    this->ast = ast;

    incomplete = false;
    return llvm::success();
  }

  /// Record which member of a padded union is its storage. Setting the same
  /// index again succeeds; setting another index, or setting one on an
  /// anonymous record, fails.
  struct UnionStorageIndex {
    unsigned index;
  };
  llvm::LogicalResult mutate(mlir::TypeStorageAllocator &allocator,
                             UnionStorageIndex storageIndex) {
    if (!name)
      return llvm::failure();
    if (unionStorageIndex && *unionStorageIndex != storageIndex.index)
      return llvm::failure();
    unionStorageIndex = storageIndex.index;
    return llvm::success();
  }

  /// Give an identified record its mangled name. Setting the same name again
  /// succeeds; when one setter says `C` and another `ODR`, as for a C struct
  /// that C and C++ units share, the first scope stays. Another name, a
  /// `Local` scope against another, or a name on an anonymous record fails.
  struct MangledIdentity {
    mlir::StringAttr name;
    RecordType::MangledScope scope;
  };
  llvm::LogicalResult mutate(mlir::TypeStorageAllocator &allocator,
                             MangledIdentity identity) {
    if (!name || !identity.name)
      return llvm::failure();
    if (mangledName) {
      if (mangledName != identity.name)
        return llvm::failure();
      bool local = mangledScope == RecordType::MangledScope::Local ||
                   identity.scope == RecordType::MangledScope::Local;
      return llvm::success(mangledScope == identity.scope || !local);
    }
    mangledName = identity.name;
    mangledScope = identity.scope;
    return llvm::success();
  }

  /// Complete an incomplete identified record, or leave a complete one as it
  /// is: the test and the completion happen under the uniquer's lock, so two
  /// threads completing the same record (two inputs read into one context at
  /// once) cannot see it half-done. See RecordType::completeIfIncomplete.
  struct IfIncomplete {};
  llvm::LogicalResult mutate(mlir::TypeStorageAllocator &allocator,
                             llvm::ArrayRef<mlir::Type> members, bool packed,
                             bool padded, IfIncomplete) {
    if (!name)
      return llvm::failure();
    if (!incomplete)
      return llvm::success();
    return mutate(allocator, members, packed, padded);
  }

  /// Replace member types for a complete identified record. This is used by
  /// the CXX ABI lowering pass to update member types (e.g., lowering
  /// MethodType and DataMemberType) within record types. Unlike the primary
  /// mutate() overload, this allows modifying members of complete records.
  llvm::LogicalResult mutate(mlir::TypeStorageAllocator &allocator,
                             llvm::ArrayRef<mlir::Type> newMembers) {
    // Only named, complete records can have their members replaced.
    if (!name || incomplete)
      return llvm::failure();
    // The number of members must match.
    if (newMembers.size() != members.size())
      return llvm::failure();
    // If nothing changed, this is a no-op.
    if (this->members == newMembers)
      return llvm::success();
    this->members = allocator.copyInto(newMembers);
    return llvm::success();
  }
};

} // namespace detail
} // namespace cir

#endif // CIR_DIALECT_IR_CIRTYPESDETAILS_H
