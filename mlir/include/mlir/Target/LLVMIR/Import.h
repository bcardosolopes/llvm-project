//===- Import.h - LLVM IR To MLIR translation -------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the entry point for the LLVM IR to MLIR conversion.
//
//===----------------------------------------------------------------------===//

#ifndef MLIR_TARGET_LLVMIR_IMPORT_H
#define MLIR_TARGET_LLVMIR_IMPORT_H

#include "mlir/IR/OwningOpRef.h"
#include <memory>

// Forward-declare LLVM classes.
namespace llvm {
class DataLayout;
class Module;
} // namespace llvm

namespace mlir {

class DataLayoutSpecInterface;
class MLIRContext;
class ModuleOp;

/// Translates the LLVM module into an MLIR module living in the given context.
/// The translation supports operations from any dialect that has a registered
/// implementation of the LLVMImportDialectInterface. It returns nullptr if the
/// translation fails and reports errors using the error handler registered with
/// the MLIR context.
/// The `emitExpensiveWarnings` option controls if expensive
/// but uncritical diagnostics should be emitted.
/// The `dropDICompositeTypeElements` option controls if DICompositeTypes should
/// be imported without elements. If set, the option avoids the recursive
/// traversal of composite type debug information, which can be expensive for
/// adversarial inputs.
/// The `loadAllDialects` flag (default on) will load all dialects in the
/// context.
/// The `preferUnregisteredIntrinsics` flag (default off) controls whether to
/// import all intrinsics using `llvm.intrinsic_call` even if a dialect
/// registered an explicit intrinsic operation. Warning: passes that rely on
/// matching explicit intrinsic operations may not work properly if this flag is
/// enabled.
/// The `importStructsAsLiterals` flag (default off) ensures that all structs
/// are imported as literal structs, even when they are named in the LLVM
/// module.
/// The `flatCompositeTypes` flag (default off) imports each composite type in
/// full once, into the module's `llvm.di_composite_types`, and every reference
/// to one as a `rec_self` attribute naming it. A type a cycle reaches from
/// several places is otherwise imported once per place, each a different
/// attribute.
/// The `compactLocations` flag (default off) imports what the export reads of
/// debug locations and nothing more: no file name in an instruction's location
/// (its scope names the file) and only the subprogram in a function's location
/// (it names the function and its line).
/// The `passImport` flag (default off) imports what MLIR ports of LLVM passes
/// need to match LLVM exactly:
/// - a debug record's argument list as the record's values
///   (`llvm.intr.dbg.value`'s additional values), where without it a list
///   without a plain form becomes a poison kill location;
/// - each value's debug record uses in function order;
/// - `llvm.no_fold` on an instruction whose operands are all constants;
/// - a phi's incoming order where it differs from the block's first phi's
///   (`llvm.phi_arg_positions`), which the export keeps with
///   `movedPassTranslation`;
/// - the null entries of `!callees`, as unit attributes;
/// - an empty `!tbaa.struct`, as an empty list;
/// - the identity of a distinct DILexicalBlockFile (an `id`); the export with
///   `movedPassTranslation` makes one without an `id` uniqued.
/// The `keepCallTypes` flag (default off) imports a direct call whose type
/// differs from the type of its variadic callee as a call of its own type,
/// through the callee's address. By default such a call becomes a call of the
/// callee's type, which passes as variadic arguments the arguments that the
/// call passes as named ones. Some ABIs pass the two kinds differently.
OwningOpRef<ModuleOp> translateLLVMIRToModule(
    std::unique_ptr<llvm::Module> llvmModule, MLIRContext *context,
    bool emitExpensiveWarnings = true, bool dropDICompositeTypeElements = false,
    bool loadAllDialects = true, bool preferUnregisteredIntrinsics = false,
    bool importStructsAsLiterals = false, bool flatCompositeTypes = false,
    bool compactLocations = false, bool passImport = false,
    bool keepCallTypes = false);

/// Whether every later import makes the address of a call's or invoke's
/// callee whose function type is not the call's (an indirect call in MLIR) as
/// a constant of the function, once for all its uses, instead of an
/// `llvm.mlir.addressof` next to each call. A use-list model may count a
/// global's uses among the function's constants, as LLVM has one function.
/// Off by default.
void setImportCalleeAddressesAsConstants(bool enable);

/// Translate the given LLVM data layout into an MLIR equivalent using the DLTI
/// dialect.
DataLayoutSpecInterface translateDataLayout(const llvm::DataLayout &dataLayout,
                                            MLIRContext *context);

} // namespace mlir

#endif // MLIR_TARGET_LLVMIR_IMPORT_H
