//===- CIRLowerContext.h - Context to lower CIR -----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Partially mimics AST/ASTContext.h. The main difference is that this is
// adapted to operate on the CIR dialect.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_TARGETLOWERING_CIRLowerContext_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_TARGETLOWERING_CIRLowerContext_H

#include "CIRRecordLayout.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Types.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Type.h"
#include "clang/Basic/TargetInfo.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "clang/CIR/Target/RecordLayoutFacts.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"

namespace cir {

// FIXME(cir): Most of this is type-related information that should already be
// embedded into CIR. Maybe we can move this to an MLIR interface.
class CIRLowerContext : public llvm::RefCountedBase<CIRLowerContext> {

private:
  mutable llvm::SmallVector<mlir::Type, 0> Types;

  clang::TypeInfo getTypeInfoImpl(const mlir::Type T) const;

  const clang::TargetInfo *Target = nullptr;
  const clang::TargetInfo *AuxTarget = nullptr;

  /// MLIR context to be used when creating types.
  mlir::MLIRContext *MLIRCtx;

  /// The module lowered, for its cir.record_layout table.
  mlir::ModuleOp Module;

  /// That table, decoded on first use.
  mutable std::optional<llvm::DenseMap<mlir::StringAttr, RecordLayoutFacts>>
      SerializedRecordLayouts;

  /// The cir.record_facts table, decoded on first use.
  mutable std::optional<llvm::DenseMap<mlir::StringAttr, RecordFacts>>
      SerializedRecordFacts;

  /// The language options used to create the AST associated with
  /// this ASTContext object.
  clang::LangOptions LangOpts;

  /// Options for code generation.
  clang::CodeGenOptions CodeGenOpts;

  //===--------------------------------------------------------------------===//
  //                         Built-in Types
  //===--------------------------------------------------------------------===//

  mlir::Type CharTy;

public:
  CIRLowerContext(mlir::ModuleOp module, clang::LangOptions LOpts,
                  clang::CodeGenOptions CGOpts);
  CIRLowerContext(const CIRLowerContext &) = delete;
  CIRLowerContext &operator=(const CIRLowerContext &) = delete;
  ~CIRLowerContext();

  /// Initialize built-in types.
  ///
  /// This routine may only be invoked once for a given ASTContext object.
  /// It is normally invoked after ASTContext construction.
  ///
  /// \param Target The target
  void initBuiltinTypes(const clang::TargetInfo &Target,
                        const clang::TargetInfo *AuxTarget = nullptr);

private:
  mlir::Type initBuiltinType(clang::BuiltinType::Kind K);

public:
  const clang::TargetInfo &getTargetInfo() const { return *Target; }

  const clang::LangOptions &getLangOpts() const { return LangOpts; }

  const clang::CodeGenOptions &getCodeGenOpts() const { return CodeGenOpts; }

  mlir::MLIRContext *getMLIRContext() const { return MLIRCtx; }

  //===--------------------------------------------------------------------===//
  //                         Type Sizing and Analysis
  //===--------------------------------------------------------------------===//

  /// Get the size and alignment of the specified complete type in bits.
  clang::TypeInfo getTypeInfo(mlir::Type T) const;

  /// Return the size of the specified (complete) type \p T, in bits.
  uint64_t getTypeSize(mlir::Type T) const { return getTypeInfo(T).Width; }

  /// Return the size of the character type, in bits.
  // FIXME(cir): Refactor types and properly implement DataLayout interface in
  // CIR so that this can be queried from the module.
  uint64_t getCharWidth() const { return 8; }

  /// Convert a size in bits to a size in characters.
  clang::CharUnits toCharUnitsFromBits(int64_t BitSize) const;

  /// Convert a size in characters to a size in bits.
  int64_t toBits(clang::CharUnits CharSize) const;

  clang::CharUnits getTypeSizeInChars(mlir::Type T) const {
    // FIXME(cir): We should query MLIR's Datalayout here instead.
    return getTypeInfoInChars(T).Width;
  }

  /// Return the ABI-specified alignment of a (complete) type \p T, in
  /// bits.
  unsigned getTypeAlign(mlir::Type T) const { return getTypeInfo(T).Align; }

  /// Return the ABI-specified natural alignment of a (complete) type \p T, in
  /// bits, before alignment adjustments from attributes like
  /// __attribute__((aligned(N))) or alignas().
  unsigned getTypeUnadjustedAlign(mlir::Type T) const;

  /// What the module's cir.record_layout table says about \p RT, a record
  /// whose AST serialization took away; null when the table has no entry.
  const RecordLayoutFacts *getSerializedRecordLayout(cir::RecordType RT) const;

  /// What the module's cir.record_facts table says about \p RT; null when the
  /// table is absent or has no valid entry for \p RT.
  const RecordFacts *getSerializedRecordFacts(cir::RecordType RT) const;

  /// \p RT's whole entry in the module's cir.record_facts table, for the facts
  /// that RecordFacts does not decode; null when there is none.
  mlir::DictionaryAttr getSerializedRecordFactsEntry(cir::RecordType RT) const;

  /// Whether the module was serialized, so that its records lost their AST:
  /// it has a cir.record_layout table.
  bool isSerializedWithoutAST() const;

  clang::TypeInfoChars getTypeInfoInChars(mlir::Type T) const;

  /// More type predicates useful for type checking/promotion
  bool isPromotableIntegerType(mlir::Type T) const; // C99 6.3.1.1p2

  /// Get or compute information about the layout of the specified
  /// record (struct/union/class) \p D, which indicates its size and field
  /// position information.
  const CIRRecordLayout &getCIRRecordLayout(const mlir::Type D) const;

private:
  /// Cache for record layouts to avoid recomputing them on every call.
  /// Without this, getCIRRecordLayout was called 39.8M times for a single TU,
  /// allocating ~1.8 GB of CIRRecordLayout objects. The context owns these
  /// allocations and frees them in its destructor (mirroring how ASTContext
  /// owns its ASTRecordLayouts). Raw pointers are used because
  /// CIRRecordLayout's destructor is private; CIRLowerContext is a friend and
  /// so is able to delete them.
  mutable llvm::DenseMap<mlir::Type, const CIRRecordLayout *>
      CIRRecordLayoutMap;
};

} // namespace cir

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_TARGETLOWERING_CIRLowerContext_H
