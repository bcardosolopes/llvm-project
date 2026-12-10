//===--- CIRGenTypes.h - Type translation for CIR CodeGen -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This is the code that handles AST -> CIR type lowering.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CODEGEN_CODEGENTYPES_H
#define LLVM_CLANG_LIB_CODEGEN_CODEGENTYPES_H

#include "ABIInfo.h"
#include "CIRGenFunctionInfo.h"
#include "CIRGenRecordLayout.h"

#include "clang/AST/DeclCXX.h"
#include "clang/AST/Type.h"
#include "clang/Basic/ABI.h"
#include "clang/CIR/Dialect/IR/CIROpsEnums.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"

namespace clang {
class ASTContext;
class FunctionType;
class GlobalDecl;
class ObjCMethodDecl;
class QualType;
class Type;
} // namespace clang

namespace mlir {
class Type;
}

namespace clang::CIRGen {
class FunctionArgList;

class CallArgList;
class CIRGenBuilderTy;
class CIRGenCXXABI;
class CIRGenModule;

/// This class organizes the cross-module state that is used while lowering
/// AST types to CIR types.
class CIRGenTypes {
  CIRGenModule &cgm;
  clang::ASTContext &astContext;
  CIRGenBuilderTy &builder;
  CIRGenCXXABI &theCXXABI;

  const ABIInfo &theABIInfo;

  /// Contains the CIR type for any converted RecordDecl.
  llvm::DenseMap<const clang::Type *, std::unique_ptr<CIRGenRecordLayout>>
      cirGenRecordLayouts;

  /// Contains the CIR type for any converted RecordDecl
  llvm::DenseMap<const clang::Type *, cir::RecordType> recordDeclTypes;

  /// Memoizes the (suffix-free) printed/mangled record-type-name prefix, keyed
  /// by the canonical tag type. getRecordTypeName is called more than once for
  /// the same record (e.g. the primary name and the ".base" variant), and for
  /// deeply-nested template instantiations that prefix is the ~11k-char string
  /// whose construction dominates StringAttr self-time; this avoids re-mangling
  /// it. Only the named (getIdentifier) branch is cached.
  llvm::DenseMap<const clang::Type *, std::string> recordTypeNamePrefixCache;

  /// Hold memoized CIRGenFunctionInfo results
  llvm::FoldingSet<CIRGenFunctionInfo> functionInfos;

  /// Cache for getFunctionType() results, keyed by CIRGenFunctionInfo pointer.
  /// Since CIRGenFunctionInfo objects are deduplicated via FoldingSet and have
  /// stable addresses, we can use their pointers as cache keys. Invalidated
  /// whenever typeCache is cleared (e.g., when record layouts complete after
  /// skipped conversions, or when enum types change size).
  llvm::DenseMap<const CIRGenFunctionInfo *, cir::FuncType> funcTypeCache;

  /// This set keeps track of records that we're currently converting to a CIR
  /// type. For example, when converting:
  /// struct A { struct B { int x; } } when processing 'x', the 'A' and 'B'
  /// types will be in this set.
  llvm::SmallPtrSet<const clang::Type *, 4> recordsBeingLaidOut;

  llvm::SmallVector<const clang::RecordDecl *, 8> deferredRecords;

  /// True if we didn't layout a function due to a being inside a recursive
  /// struct conversion, set this flag so that we can flush cached types when
  /// we're done.
  bool skippedLayout = false;

  /// Cache of record type keys known to be safe to convert (i.e.,
  /// isSafeToConvert returned true). Each entry records the generation at
  /// which it was validated. A cache hit is only valid if its generation
  /// matches safeToConvertGeneration (the current generation). The generation
  /// is incremented whenever a new record is added to recordsBeingLaidOut,
  /// since adding a new record could make previously-safe types unsafe (if
  /// they reference the newly-being-laid-out record). Removing a record from
  /// recordsBeingLaidOut does NOT invalidate the cache since a smaller
  /// "being laid out" set can only make more types safe, not fewer.
  llvm::DenseMap<const clang::Type *, unsigned> safeToConvertCache;

  /// Generation counter for safeToConvertCache. Incremented each time
  /// a new record is added to recordsBeingLaidOut.
  unsigned safeToConvertGeneration = 0;

  /// Heper for convertType.
  mlir::Type convertFunctionTypeInternal(clang::QualType ft);

public:
  CIRGenTypes(CIRGenModule &cgm);
  ~CIRGenTypes();

  /// The record types converted so far, by their AST type.
  const llvm::DenseMap<const clang::Type *, cir::RecordType> &
  getRecordDeclTypes() const {
    return recordDeclTypes;
  }

  CIRGenBuilderTy &getBuilder() const { return builder; }
  CIRGenModule &getCGModule() const { return cgm; }

  /// Utility to check whether a function type can be converted to a CIR type
  /// (i.e. doesn't depend on an incomplete tag type).
  bool isFuncTypeConvertible(const clang::FunctionType *ft);
  bool isFuncParamTypeConvertible(clang::QualType type);

  /// Derives the 'this' type for CIRGen purposes, i.e. ignoring method CVR
  /// qualification.
  clang::CanQualType deriveThisType(const clang::CXXRecordDecl *rd,
                                    const clang::CXXMethodDecl *md);

  /// This map of clang::Type to mlir::Type (which includes CIR type) is a
  /// cache of types that have already been processed.
  using TypeCacheTy = llvm::DenseMap<const clang::Type *, mlir::Type>;
  TypeCacheTy typeCache;

  mlir::MLIRContext &getMLIRContext() const;
  clang::ASTContext &getASTContext() const { return astContext; }

  bool isRecordLayoutComplete(const clang::Type *ty) const;
  bool noRecordsBeingLaidOut() const { return recordsBeingLaidOut.empty(); }
  bool isRecordBeingLaidOut(const clang::Type *ty) const {
    return recordsBeingLaidOut.count(ty);
  }

  /// Check if a record type key is in the safe-to-convert cache and
  /// was validated at the current generation.
  bool isCachedSafeToConvert(const clang::Type *key) const {
    auto it = safeToConvertCache.find(key);
    return it != safeToConvertCache.end() &&
           it->second == safeToConvertGeneration;
  }

  /// Add a record type key to the safe-to-convert cache at the current
  /// generation.
  void cacheSafeToConvert(const clang::Type *key) {
    safeToConvertCache[key] = safeToConvertGeneration;
  }

  /// Cache of a COMPLETE cir::RecordType -> its size / alignment. A complete
  /// record's layout is invariant once set, so memoizing here is
  /// unconditionally safe (a lookup always equals recomputation). This avoids
  /// the super-linear re-walk of deeply-nested by-value struct/union chains in
  /// CIRRecordLowering::getSize/getAlignment (each level otherwise re-computes
  /// the full nested subtree). Keyed on the (complete) mlir::Type.
  llvm::DenseMap<mlir::Type, clang::CharUnits> completeRecordSizeCache;
  llvm::DenseMap<mlir::Type, clang::CharUnits> completeRecordAlignCache;

  const ABIInfo &getABIInfo() const { return theABIInfo; }

  /// Convert a Clang type into a mlir::Type.
  mlir::Type convertType(clang::QualType type);

  mlir::Type convertRecordDeclType(const clang::RecordDecl *recordDecl);

  std::unique_ptr<CIRGenRecordLayout>
  computeRecordLayout(const clang::RecordDecl *rd, cir::RecordType *ty);

  std::string getRecordTypeName(const clang::RecordDecl *,
                                llvm::StringRef suffix);

  /// Gives `ty`, the record CIRGen made for `rd` (or for its base subobject,
  /// with suffix `.base`), the Itanium mangling of `rd`'s type as its mangled
  /// name, when -cir-record-mangled-names is on.
  void setRecordMangledName(cir::RecordType ty, const clang::RecordDecl *rd,
                            llvm::StringRef suffix);

  const CIRGenRecordLayout &getCIRGenRecordLayout(const clang::RecordDecl *rd);

  /// Calls fn on every record laid out so far, with its layout.
  void forEachRecordLayout(llvm::function_ref<void(const clang::RecordDecl *,
                                                   const CIRGenRecordLayout &)>
                               fn) const {
    for (const auto &[type, layout] : cirGenRecordLayouts)
      if (const clang::RecordDecl *rd = type->getAsRecordDecl())
        fn(rd, *layout);
  }

  /// Determine if a C++ inheriting constructor should have parameters matching
  /// those of its inherited constructor.
  bool inheritingCtorHasParams(const clang::InheritedConstructor &inherited,
                               clang::CXXCtorType type);

  /// Convert type T into an mlir::Type. This differs from convertType in that
  /// it is used to convert to the memory representation for a type. For
  /// example, the scalar representation for bool is i1, but the memory
  /// representation is usually i8 or i32, depending on the target.
  // TODO: convert this comment to account for MLIR's equivalence
  mlir::Type convertTypeForMem(clang::QualType, bool forBitField = false);

  /// Check whether a _BitInt type requires a byte-array [N x i8] representation
  /// in struct field layout. This happens when the LLVM alloc size of the
  /// storage-width integer type differs from the AST type size.
  bool typeRequiresSplitIntoByteArray(clang::QualType qualType);

  /// Like convertTypeForMem, but for struct field types: returns a byte array
  /// [N x i8] for large _BitInt types that require it. Matches OGCG's
  /// ConvertTypeForMem for struct fields (CodeGenTypes.cpp:142-148).
  mlir::Type convertTypeForMemForField(clang::QualType qualType);

  /// Get the CIR function type for \arg Info.
  cir::FuncType getFunctionType(const CIRGenFunctionInfo &info);

  cir::FuncType getFunctionType(clang::GlobalDecl gd);

  /// Get the CIR function type for use in a vtable, given a CXXMethodDecl. If
  /// the method has an incomplete return type, and/or incomplete argument
  /// types, this will return the opaque type.
  cir::FuncType getFunctionTypeForVTable(clang::GlobalDecl gd);

  // The arrangement methods are split into three families:
  //   - those meant to drive the signature and prologue/epilogue
  //     of a function declaration or definition,
  //   - those meant for the computation of the CIR type for an abstract
  //     appearance of a function, and
  //   - those meant for performing the CIR-generation of a call.
  // They differ mainly in how they deal with optional (i.e. variadic)
  // arguments, as well as unprototyped functions.
  //
  // Key points:
  // - The CIRGenFunctionInfo for emitting a specific call site must include
  //   entries for the optional arguments.
  // - The function type used at the call site must reflect the formal
  // signature
  //   of the declaration being called, or else the call will go away.
  // - For the most part, unprototyped functions are called by casting to a
  //   formal signature inferred from the specific argument types used at the
  //   call-site. However, some targets (e.g. x86-64) screw with this for
  //   compatability reasons.

  const CIRGenFunctionInfo &arrangeGlobalDeclaration(GlobalDecl gd);

  /// UpdateCompletedType - when we find the full definition for a TagDecl,
  /// replace the 'opaque' type we previously made for it if applicable.
  void updateCompletedType(const clang::TagDecl *td);

  /// Free functions are functions that are compatible with an ordinary C
  /// function pointer type.
  const CIRGenFunctionInfo &arrangeFunctionDeclaration(clang::GlobalDecl gd);

  /// Return whether a type can be zero-initialized (in the C++ sense) with an
  /// LLVM zeroinitializer.
  bool isZeroInitializable(clang::QualType ty);
  bool isZeroInitializable(const RecordDecl *rd);

  const CIRGenFunctionInfo &arrangeCXXConstructorCall(
      const CallArgList &args, const clang::CXXConstructorDecl *d,
      clang::CXXCtorType ctorKind, unsigned extraPrefixArgs,
      unsigned extraSuffixArgs, bool passProtoArgs = true);

  const CIRGenFunctionInfo &
  arrangeCXXMethodCall(const CallArgList &args,
                       const clang::FunctionProtoType *type,
                       RequiredArgs required, unsigned numPrefixArgs);

  /// C++ methods have some special rules and also have implicit parameters.
  const CIRGenFunctionInfo &
  arrangeCXXMethodDeclaration(const clang::CXXMethodDecl *md);
  const CIRGenFunctionInfo &arrangeCXXStructorDeclaration(clang::GlobalDecl gd);

  const CIRGenFunctionInfo &
  arrangeCXXMethodType(const clang::CXXRecordDecl *rd,
                       const clang::FunctionProtoType *ftp,
                       const clang::CXXMethodDecl *md);

  const CIRGenFunctionInfo &
  arrangeBlockFunctionCall(const CallArgList &args, const FunctionType *fnType);
  const CIRGenFunctionInfo &
  arrangeBlockFunctionDeclaration(const clang::FunctionProtoType *proto,
                                  const FunctionArgList &params);

  const CIRGenFunctionInfo &arrangeFreeFunctionCall(const CallArgList &args,
                                                    const FunctionType *fnType);

  const CIRGenFunctionInfo &
  arrangeCIRFunctionInfo(CanQualType returnType, FnInfoOpts opts,
                         llvm::ArrayRef<CanQualType> argTypes,
                         RequiredArgs required, FunctionType::ExtInfo extInfo);

  /// Map a Clang calling convention to a CIR calling convention.
  cir::CallingConv ClangCallConvToCIRCallConv(clang::CallingConv cc);

  const CIRGenFunctionInfo &
  arrangeFreeFunctionType(CanQual<FunctionProtoType> fpt);
  const CIRGenFunctionInfo &
  arrangeFreeFunctionType(CanQual<FunctionNoProtoType> fnpt);

  /// Objective-C methods are C functions with some implicit parameters.
  const CIRGenFunctionInfo &
  arrangeObjCMethodDeclaration(const clang::ObjCMethodDecl *md);
};

} // namespace clang::CIRGen

#endif
