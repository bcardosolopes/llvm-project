//===- StdHelpers.cpp - Implementation standard related helpers--*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "StdHelpers.h"
#include "clang/AST/DeclCXX.h"

namespace cir {

bool isStdArrayType(mlir::Type t) {
  auto sTy = mlir::dyn_cast<RecordType>(t);
  if (!sTy)
    return false;
  auto recordDecl = sTy.getAst();
  if (!recordDecl || !recordDecl.isInStdNamespace())
    return false;

  if (recordDecl.getName().compare("array") != 0)
    return false;

  return true;
}

bool isStdFunctionType(mlir::Type t) {
  auto sTy = mlir::dyn_cast<RecordType>(t);
  if (!sTy)
    return false;
  auto recordDecl = sTy.getAst();
  if (!recordDecl || !recordDecl.isInStdNamespace())
    return false;

  if (recordDecl.getName().compare("function") != 0)
    return false;

  return true;
}

bool isLLVMFunctionRefType(mlir::Type t) {
  auto sTy = mlir::dyn_cast<RecordType>(t);
  if (!sTy)
    return false;
  auto recordDecl = sTy.getAst();
  if (!recordDecl)
    return false;

  if (recordDecl.getName().compare("function_ref") != 0)
    return false;

  // Check that the parent namespace is "llvm".
  auto *rawDecl = recordDecl.getRawDecl();
  if (!rawDecl)
    return false;
  auto *ctx = rawDecl->getDeclContext();
  if (!ctx)
    return false;
  auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(ctx);
  if (!ns || !ns->getIdentifier() || ns->getName() != "llvm")
    return false;

  return true;
}

bool isRecordInNamespacePath(cir::ASTRecordDeclInterface recordDecl,
                             llvm::ArrayRef<llvm::StringRef> nsPath) {
  auto *rawDecl = recordDecl.getRawDecl();
  if (!rawDecl)
    return false;

  // Collect the enclosing named namespaces, innermost first.
  llvm::SmallVector<llvm::StringRef, 4> actual;
  for (const clang::DeclContext *ctx = rawDecl->getDeclContext();
       ctx && !ctx->isTranslationUnit(); ctx = ctx->getParent()) {
    const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(ctx);
    if (!ns)
      return false;
    // Inline namespaces are ABI/versioning wrappers (absl's LTS namespace,
    // libc++'s std::__1); they are not part of the logical path.
    if (ns->isInline())
      continue;
    if (!ns->getIdentifier())
      return false;
    actual.push_back(ns->getName());
  }

  if (actual.size() != nsPath.size())
    return false;
  return std::equal(actual.rbegin(), actual.rend(), nsPath.begin());
}

// Shared shape for the callable families beyond std::function: a record named
// `name` sitting in exactly `nsPath`.
static bool isRecordTypeNamed(mlir::Type t, llvm::StringRef name,
                              llvm::ArrayRef<llvm::StringRef> nsPath) {
  auto sTy = mlir::dyn_cast<RecordType>(t);
  if (!sTy)
    return false;
  auto recordDecl = sTy.getAst();
  if (!recordDecl || recordDecl.getName() != name)
    return false;
  return isRecordInNamespacePath(recordDecl, nsPath);
}

bool isFollyFunctionType(mlir::Type t) {
  return isRecordTypeNamed(t, "Function", {"folly"});
}

bool isFollyFunctionRefType(mlir::Type t) {
  return isRecordTypeNamed(t, "FunctionRef", {"folly"});
}

bool isStdMoveOnlyFunctionType(mlir::Type t) {
  auto sTy = mlir::dyn_cast<RecordType>(t);
  if (!sTy)
    return false;
  auto recordDecl = sTy.getAst();
  if (!recordDecl || !recordDecl.isInStdNamespace())
    return false;

  return recordDecl.getName() == "move_only_function";
}

bool isUnifexVtableEntryType(mlir::Type t) {
  return isRecordTypeNamed(t, "vtable_entry", {"unifex", "detail"});
}

bool isAbslAnyInvocableType(mlir::Type t) {
  auto sTy = mlir::dyn_cast<RecordType>(t);
  if (!sTy)
    return false;
  auto recordDecl = sTy.getAst();
  if (!recordDecl)
    return false;

  if (recordDecl.getName().compare("AnyInvocable") != 0)
    return false;

  // Check that the parent namespace is "absl".
  auto *rawDecl = recordDecl.getRawDecl();
  if (!rawDecl)
    return false;
  auto *ctx = rawDecl->getDeclContext();
  if (!ctx)
    return false;
  auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(ctx);
  if (!ns || !ns->getIdentifier() || ns->getName() != "absl")
    return false;

  return true;
}

} // namespace cir
