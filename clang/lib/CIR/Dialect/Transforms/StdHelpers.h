//===- StdHelpers.h - Helpers for standard types/functions ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef DIALECT_CIR_TRANSFORMS_STDHELPERS_H_
#define DIALECT_CIR_TRANSFORMS_STDHELPERS_H_

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

namespace cir {

bool isStdArrayType(mlir::Type t);
bool isStdFunctionType(mlir::Type t);
bool isLLVMFunctionRefType(mlir::Type t);
bool isAbslAnyInvocableType(mlir::Type t);

/// True iff `recordDecl` is declared in exactly the namespace path `nsPath`
/// (outermost first, e.g. {"folly", "detail", "function"}). Inline namespaces
/// are transparent, so a type in an LTS/ABI versioning namespace (absl's
/// `absl::lts_20240116`, libc++'s `std::__1`) still matches its logical path.
/// Returns false for class-scope, anonymous-namespace and extern "C++" nesting.
bool isRecordInNamespacePath(cir::ASTRecordDeclInterface recordDecl,
                             llvm::ArrayRef<llvm::StringRef> nsPath);

// --- Additional type-erased callable families. ---
// Recognized for *measurement* only: cir-function-devirt counts these sites and
// emits categorized missed remarks for them, but does not yet know their
// payload layouts and never transforms them.
bool isFollyFunctionType(mlir::Type t);
bool isFollyFunctionRefType(mlir::Type t);
bool isStdMoveOnlyFunctionType(mlir::Type t);
bool isUnifexVtableEntryType(mlir::Type t);

/// True when `name` is a libc++ versioned inline ABI namespace in `std`, such
/// as `__1`, `__2`, `__ndk1`, or `__ndk2`.
inline bool isLibcxxInlineNamespaceName(llvm::StringRef name) {
  if (!name.consume_front("__"))
    return false;
  name.consume_front("ndk");
  return !name.empty() && llvm::all_of(name, llvm::isDigit);
}

/// Strip a leading libc++ inline ABI namespace (`__1`, `__2`, `__ndk1`,
/// `__ndk2`, ...) from a demangled context inside `std::` (either the
/// namespace alone or `<ns>::<rest>`). Returns true when stripped.
inline bool consumeLibcxxInlineNamespace(llvm::StringRef &context) {
  llvm::StringRef ns = context.take_until([](char c) { return c == ':'; });
  if (!isLibcxxInlineNamespaceName(ns))
    return false;
  llvm::StringRef rest = context.drop_front(ns.size());
  if (!rest.empty() && !rest.consume_front("::"))
    return false;
  context = rest;
  return true;
}

/// Strip a mangled Itanium `std::<libc++ inline ns>` prefix (`St<len><ns>`,
/// such as `St3__1`, `St3__2`, `St6__ndk1`, `St6__ndk2`) from `sym` positioned
/// after `_ZN` / `_ZNK`. Returns true when stripped.
inline bool consumeMangledStdLibcxxNamespace(llvm::StringRef &sym) {
  llvm::StringRef work = sym;
  if (!work.consume_front("St") || work.empty() || work.front() < '1' ||
      work.front() > '9')
    return false;
  size_t len = 0;
  if (work.consumeInteger(10, len) || work.size() < len)
    return false;
  if (!isLibcxxInlineNamespaceName(work.take_front(len)))
    return false;
  sym = work.drop_front(len);
  return true;
}

} // namespace cir

#endif
