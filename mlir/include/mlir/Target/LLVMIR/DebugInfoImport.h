//===- DebugInfoImport.h - LLVM debug metadata to MLIR attributes -*- C++ -*-=//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Translates individual LLVM debug metadata nodes to LLVM dialect debug
// attributes, as the module import does, for a client that keeps its LLVM
// module: a compiler that records a function's finished debug information on
// another representation of the same code.
//
//===----------------------------------------------------------------------===//

#ifndef MLIR_TARGET_LLVMIR_DEBUGINFOIMPORT_H
#define MLIR_TARGET_LLVMIR_DEBUGINFOIMPORT_H

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/BuiltinOps.h"
#include <functional>
#include <memory>

namespace llvm {
class DICompileUnit;
class DIExpression;
class DIGlobalVariableExpression;
class DINode;
class DISubprogram;
class GlobalValue;
} // namespace llvm

namespace mlir {
namespace LLVM {
namespace detail {
class DebugImporter;
} // namespace detail

/// Translates debug metadata with one cache, so that two nodes that share a
/// node translate to attributes that share its attribute. `getSymbolName`
/// gives the symbol a global the metadata names has in `module`. With
/// `flatCompositeTypes`, composite types are named by their recId, as the
/// module import's flat mode names them, and translateCompositeTypes returns
/// their definitions for `llvm.di_composite_types`.
class DebugInfoImporter {
public:
  DebugInfoImporter(ModuleOp module,
                    std::function<StringRef(llvm::GlobalValue *)> getSymbolName,
                    bool flatCompositeTypes = false);
  ~DebugInfoImporter();

  DISubprogramAttr translate(llvm::DISubprogram *node);
  DICompileUnitAttr translate(llvm::DICompileUnit *node);
  DIGlobalVariableExpressionAttr
  translate(llvm::DIGlobalVariableExpression *node);
  DINodeAttr translate(llvm::DINode *node);
  DIExpressionAttr translate(llvm::DIExpression *node);

  /// With flat composite types, the definitions of the composite types the
  /// translations so far named, and of those they name.
  SmallVector<Attribute> translateCompositeTypes();

private:
  std::unique_ptr<detail::DebugImporter> importer;
};

} // namespace LLVM
} // namespace mlir

#endif // MLIR_TARGET_LLVMIR_DEBUGINFOIMPORT_H
