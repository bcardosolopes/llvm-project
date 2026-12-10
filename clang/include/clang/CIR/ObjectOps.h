//===- ObjectOps.h - Compiler-managed object lifetimes in ClangIR ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The switch for CIRGen's object lifetime operations (`cir.obj.destroy`,
// `cir.obj.init`) and the ownership classification of C++ types that the
// operations carry.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_OBJECTOPS_H
#define CLANG_CIR_OBJECTOPS_H

#include "mlir/IR/BuiltinOps.h"
#include "clang/AST/Type.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/StringRef.h"

namespace clang {
class ASTContext;
} // namespace clang

namespace cir {

/// Whether CIRGen emits `cir.obj.destroy` and `cir.obj.init`
/// (`-mllvm -cir-object-ops`).
bool objectOpsEnabled();

/// The attribute CIRGen puts on a complete-object constructor call while it
/// emits a module: [ownership class, construction kind].
inline constexpr llvm::StringLiteral kObjInitMarkAttr = "cir.obj_init_mark";

/// The attribute CIRGen puts, under -cir-object-ops, on the slot of an
/// argument that the callee destroys (a type with a trivial ABI). The
/// expansion of the object operations removes it; the lifetime verifier
/// spells the same name.
inline constexpr llvm::StringLiteral kObjCalleeDestroyedAttr =
    "cir.obj_callee_destroyed";

/// The attributes CIRGen puts on the operations of a compiler-managed
/// destruction ([id, operation count, ownership class, eh, array]) and on
/// the operation defining the destroyed object's address ([ids]).
inline constexpr llvm::StringLiteral kObjDestroyMarkAttr =
    "cir.obj_destroy_mark";
inline constexpr llvm::StringLiteral kObjAddrMarkAttr = "cir.obj_addr_mark";

/// The attribute CIRGen puts on the operations that build an object member by
/// member ([id, operation count, ownership class]); the object's address
/// carries the id in `kObjAddrMarkAttr`.
inline constexpr llvm::StringLiteral kObjAggregateInitMarkAttr =
    "cir.obj_aggregate_init_mark";

/// Wraps what CIRGen marked: each destruction in a `cir.obj.destroy` and
/// each constructor call in a `cir.obj.init`, and removes every mark. CIRGen
/// runs it once the module is complete, so that no CIRGen decision sees the
/// operations.
void wrapObjectOps(mlir::ModuleOp module);

/// The ownership class of objects of type `type` (an array type classifies
/// as its element type). See the description of `CIR_OwnershipClass`.
cir::OwnershipClass classifyOwnership(const clang::ASTContext &ctx,
                                      clang::QualType type);

/// Whether `record` is the owner class of a refcounted family that
/// cir-refcount-opt knows (std::shared_ptr, scoped_refptr, RefPtr, ...).
/// Its objects classify as `refcounted`.
bool isRefcountedOwnerClass(const clang::CXXRecordDecl *record);

} // namespace cir

#endif // CLANG_CIR_OBJECTOPS_H
