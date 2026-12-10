//===- Export.h - MLIR to LLVM IR translation entry point -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef MLIR_TARGET_LLVMIR_EXPORT_H
#define MLIR_TARGET_LLVMIR_EXPORT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/UseListOrder.h"
#include "llvm/IR/ValueHandle.h"
#include <memory>
#include <vector>

namespace llvm {
class LLVMContext;
class Module;
} // namespace llvm

namespace mlir {
class Operation;

/// Translates a given LLVM dialect `module` into an LLVM IR module living in
/// the given context. Operates on any operation from dialects that provide a
/// registered implementation of the LLVMTranslationDialectInterface. Returns
/// nullptr when the translation fails.
/// Verifies the produced LLVM module, except when `disableVerification` is set.
///
/// When `useStrictGEPFolderForGlobals` is true, global initializer
/// constant-folding preserves the explicit `getelementptr` no-wrap flags
/// that the source dialect emitted, instead of letting
/// `llvm::TargetFolder` infer additional flags (e.g. inferring `inbounds`
/// for GEPs into globals with known sizes, or promoting `nusw+nneg` to
/// `nuw`). This matches the behaviour of direct `ConstantExpr` creation
/// in traditional codegen (e.g. Clang/CIR), which never goes through
/// constant folding for these GEPs. Defaults to false to preserve
/// upstream behaviour for all other consumers (Flang, Toy, mlir-runner,
/// GPU `ModuleToObject`, etc.).
std::unique_ptr<llvm::Module>
translateModuleToLLVMIR(Operation *module, llvm::LLVMContext &llvmContext,
                        llvm::StringRef name = "LLVMDialectModule",
                        bool disableVerification = false,
                        bool useStrictGEPFolderForGlobals = false);

/// A use-list order an LLVM dialect function records for one of its values
/// (`llvm.use_list_orders`): `order[i]` is the place of the value's i-th use
/// in the order the bitcode reader gives its uses. The handle is null once the
/// value is deleted.
struct LLVMUseListOrder {
  llvm::WeakVH value;
  llvm::SmallVector<unsigned> order;
};

/// Translates `module` as above, which applies the use-list orders the
/// functions record (applyUseListOrders), but hands them to the caller in
/// `useListOrders` instead, for a caller that changes the module first.
/// With `movedPassTranslation` (a pipeline that runs LLVM's passes in MLIR
/// and writes what they wrote; off by default, which translates as before):
/// global and alias initializers and function bodies translate with a
/// ConstantFolder instead of the DataLayout-aware TargetFolder, their
/// constants as the module holds them, as LLVM passes build them; and a
/// compile unit's recorded globals list is the list, in its order and with
/// its repeated expressions. With `bodiesAsWritten` alone (an export of a
/// step that moves no passes), function bodies translate with the
/// ConstantFolder, as LLVM 20's translation built them, and the rest as
/// before.
std::unique_ptr<llvm::Module> translateModuleToLLVMIR(
    Operation *module, llvm::LLVMContext &llvmContext, llvm::StringRef name,
    bool disableVerification, std::vector<LLVMUseListOrder> *useListOrders,
    bool movedPassTranslation = false,
    bool useStrictGEPFolderForGlobals = false, bool bodiesAsWritten = false);

/// Gives every value of `module` the use-list order the bitcode reader gives
/// it, then each value of `orders` its recorded order. Uses by constants go
/// last, except that a block's order of one more place than its uses by
/// instructions places its BlockAddress's use too, as the reader's last.
/// Returns the number of orders not applied: their value was deleted, or its
/// uses by instructions no longer number as many as the order.
size_t applyUseListOrders(llvm::Module &module,
                          llvm::ArrayRef<LLVMUseListOrder> orders);

/// The bitcode writer's records of `orders` (llvm::ExplicitUseListOrders),
/// for writing `module` without sorting its use lists: reading it back gives
/// what writing it after applyUseListOrders would. False when a value's uses
/// are not only by instructions (a block's address taken), whose place among
/// them the writer must work out: apply the orders then. `skipped` counts the
/// orders not applied, as applyUseListOrders does.
bool useListOrdersForWriting(llvm::Module &module,
                             llvm::ArrayRef<LLVMUseListOrder> orders,
                             std::vector<llvm::UseListOrder> &records,
                             size_t &skipped);
} // namespace mlir

#endif // MLIR_TARGET_LLVMIR_EXPORT_H
