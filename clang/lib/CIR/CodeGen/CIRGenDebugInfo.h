//===- CIRGenDebugInfo.h - Debug information written at CIRGen -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// -fclangir-debug-info-at-cirgen: CIRGen describes its functions, variables
// and lexical blocks with clang's CGDebugInfo, the builder classic CodeGen
// uses, and records the nodes on the ClangIR the object carries, as LLVM
// dialect debug attributes. Whoever lowers that ClangIR without the AST then
// emits the classic compile's debug information.
//
// CGDebugInfo builds metadata only, in a scratch llvm::Module that holds no
// function, global or instruction. That module, and every LLVM IR and classic
// CodeGen class this needs, stay inside CIRGenDebugInfo.cpp.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_CODEGEN_CIRGENDEBUGINFO_H
#define CLANG_LIB_CIR_CODEGEN_CIRGENDEBUGINFO_H

#include "mlir/IR/BuiltinOps.h"
#include "clang/AST/GlobalDecl.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/MapVector.h"
#include <memory>

namespace llvm::vfs {
class FileSystem;
} // namespace llvm::vfs

namespace clang {
class ASTContext;
class ClassTemplateSpecializationDecl;
class CodeGenOptions;
class DiagnosticsEngine;
class APValue;
class ValueDecl;
class CXXRecordDecl;
class Stmt;
class StringLiteral;
class HeaderSearchOptions;
class NamespaceAliasDecl;
class ParmVarDecl;
class PreprocessorOptions;
class RecordDecl;
class TagDecl;
class UsingDecl;
class UsingDirectiveDecl;
class UsingEnumDecl;
class VarDecl;
} // namespace clang

namespace clang::CIRGen {

class CIRGenDebugInfo {
public:
  CIRGenDebugInfo(ASTContext &astContext, const CodeGenOptions &codeGenOpts,
                  DiagnosticsEngine &diags,
                  llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> fs,
                  const HeaderSearchOptions &headerSearchOpts,
                  const PreprocessorOptions &preprocessorOpts,
                  llvm::StringRef mainFileName);
  ~CIRGenDebugInfo();

  /// A function definition begins and ends, as classic CodeGen's
  /// StartFunction and FinishFunction describe it.
  void beginFunction(GlobalDecl gd, SourceLocation loc, SourceLocation scopeLoc,
                     QualType returnType, llvm::ArrayRef<const VarDecl *> args,
                     cir::FuncOp fn, bool isThunk);
  void endFunction(cir::FuncOp fn);

  /// A lexical block opens and closes where classic CodeGen opens a
  /// LexicalScope.
  void beginLexicalBlock(SourceRange range);
  void endLexicalBlock(SourceRange range);

  /// `loc`, a position CIRGen makes, with the scope classic CodeGen would
  /// give it noted for `write`.
  mlir::Location notePositionScope(mlir::Location loc);

  /// A constant a reference folds to, as classic EmitGlobalVariable describes
  /// it (a variable that is not emitted, or an enumerator).
  void describeConstant(const ValueDecl &value, const APValue &init);

  /// A coroutine's parameter copies, as classic CodeGen's EmitCoroutineBody
  /// maps them: the variable of each copy is its parameter's.
  void noteCoroutineParamMoves(llvm::ArrayRef<const ParmVarDecl *> params,
                               llvm::ArrayRef<const Stmt *> moves);

  /// Parameter `vd` of the function being described, which has no slot: the
  /// value of `fn`'s entry block argument `argIndex`.
  void declareParamValue(const VarDecl &vd, cir::FuncOp fn, unsigned argIndex,
                         unsigned argNo);

  /// The global of string literal `literal`, as classic
  /// AddStringLiteralDebugInfo describes it.
  void describeStringLiteral(const StringLiteral &literal,
                             cir::GlobalOp global);

  /// The vtable of `rd`, as classic emitVTableSymbol describes it.
  void describeVTable(const CXXRecordDecl &rd, cir::GlobalOp vtable);

  /// A local variable or parameter gets its slot `addr`, as classic
  /// EmitAutoVarAlloca and EmitParmDecl declare it.
  void declareLocal(const VarDecl &vd, mlir::Value addr, bool usePointerValue);
  void declareParam(const VarDecl &vd, mlir::Value addr, unsigned argNo,
                    bool usePointerValue);

  /// A global or static local variable definition.
  void describeGlobal(const VarDecl &vd, cir::GlobalOp global);

  /// A call to `callee`, a function this unit does not define, as classic
  /// EmitCall describes it for call-site information.
  void describeCallee(GlobalDecl callee, llvm::StringRef calleeSymbol);

  /// What classic CodeGen's AST consumer, EmitTopLevelDecl, vtable emission
  /// and casts describe, under the names CGDebugInfo gives them.
  void completeType(const TagDecl *td);
  void completeRequiredType(const RecordDecl *rd);
  void completeClassData(const RecordDecl *rd);
  void completeTemplateDefinition(const ClassTemplateSpecializationDecl &sd);
  void completeUnusedClass(const CXXRecordDecl &rd);
  void emitAndRetainType(QualType ty);
  void emitExplicitCastType(QualType ty);
  void emitUsingDirective(const UsingDirectiveDecl &ud);
  void emitUsingDecl(const UsingDecl &ud);
  void emitUsingEnumDecl(const UsingEnumDecl &ud);
  void emitNamespaceAlias(const NamespaceAliasDecl &na);

  /// Finishes the description and writes it on `fat`, a clone of the module
  /// CIRGen made, as the attributes of -fclangir-fat-objects-debug-info: the
  /// compile unit, each function's subprogram, each global's expressions,
  /// each recorded slot's variable with a `cir.debug.declare` and a
  /// `cir.debug.value` after each store to it, the composite types, and
  /// each position's lexical block. Call once. `mangledNames` is the name
  /// CIRGen gave each declaration's symbol: a linkage name takes it.
  void write(mlir::ModuleOp fat,
             const llvm::MapVector<GlobalDecl, llvm::StringRef> &mangledNames);

  /// Removes what CIRGen recorded on the module for `write`, from a module
  /// that is lowered as it is, in the positions of the operations and in
  /// those that attributes hold.
  static void strip(mlir::ModuleOp module);

private:
  void describeMadeFunctions(mlir::ModuleOp fat);
  void takeMangledNames(
      const llvm::MapVector<GlobalDecl, llvm::StringRef> &mangledNames);

  struct Impl;
  std::unique_ptr<Impl> impl;
};

} // namespace clang::CIRGen

#endif // CLANG_LIB_CIR_CODEGEN_CIRGENDEBUGINFO_H
