//===--- LocalDtorVPtrResets.h - Destructor vptr resets local to a TU -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A destructor first stores its class's vtable address points into the
// object's vtable pointers, so that virtual calls made during destruction
// reach the class's own functions. When every object of the class is a
// complete object of that class, the constructor already stored the same
// values, and the stores change nothing.
//
// Under -mllvm -skip-local-dtor-vptr-resets, code generation drops those
// stores for a class that no other translation unit can name, and that no
// class of this translation unit derives from. A class can be derived from
// after its destructor is emitted, so the stores are emitted first and the
// decision is made when the translation unit is complete. Every class
// definition that Sema completes, template instantiations and local classes
// of instantiated function bodies included, reaches the AST consumer through
// HandleTagDeclDefinition, which records the class's direct bases. Classes
// read from a PCH or a module get no such callback. They cannot name a class
// that has no declaration in an AST file, so only such a class qualifies.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_CODEGEN_LOCALDTORVPTRRESETS_H
#define LLVM_CLANG_CODEGEN_LOCALDTORVPTRRESETS_H

#include "llvm/ADT/DenseSet.h"

namespace clang {
class ASTContext;
class CXXRecordDecl;
class TagDecl;

namespace CodeGen {

/// Whether -mllvm -skip-local-dtor-vptr-resets is on.
bool skipLocalDtorVPtrResets();

/// The pass name of the remark that reports each dropped store
/// (-mllvm -pass-remarks=skip-local-dtor-vptr-resets).
inline constexpr const char LocalDtorVPtrResetsRemarkName[] =
    "skip-local-dtor-vptr-resets";

class LocalDtorVPtrResetTracker {
public:
  /// Whether the translation unit may drop any reset: the Itanium C++ ABI,
  /// and it does not build a module or a PCH, belong to a named module or
  /// run incrementally (clang-repl), because then other code can name its
  /// local classes.
  static bool translationUnitQualifies(const ASTContext &Ctx);

  /// Whether the vtable pointer resets of RD's destructor can be dropped when
  /// no class of the translation unit derives from RD: the translation unit
  /// qualifies, RD has no virtual bases (whose base destructor takes its
  /// vtable pointers from a VTT), RD's type belongs to this translation unit
  /// alone, and no declaration of RD was read from a PCH or a module. A
  /// declaration after the destructor, such as a module declaration, can
  /// change the answer, so it is asked again before a store is dropped.
  static bool isCandidate(const ASTContext &Ctx, const CXXRecordDecl *RD);

  /// Records the direct bases of a class definition that Sema completed.
  void noteDefinition(const TagDecl *D);

  /// Whether a class definition of the translation unit names RD as a direct
  /// base. For a candidate this also finds indirect subclasses: a class that
  /// derives from RD indirectly has a base that names RD directly, and that
  /// base is defined in this translation unit, because no other one can name
  /// RD.
  bool hasSubclass(const CXXRecordDecl *RD) const;

private:
  llvm::DenseSet<const CXXRecordDecl *> Bases;
};

} // namespace CodeGen
} // namespace clang

#endif // LLVM_CLANG_CODEGEN_LOCALDTORVPTRRESETS_H
