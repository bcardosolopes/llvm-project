//===- DebugInfoImport.cpp - LLVM debug metadata to MLIR attributes -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "mlir/Target/LLVMIR/DebugInfoImport.h"
#include "DebugImporter.h"

using namespace mlir;
using namespace mlir::LLVM;

DebugInfoImporter::DebugInfoImporter(
    ModuleOp module,
    std::function<StringRef(llvm::GlobalValue *)> getSymbolName,
    bool flatCompositeTypes)
    : importer(std::make_unique<detail::DebugImporter>(
          module, std::move(getSymbolName),
          /*dropDICompositeTypeElements=*/false, flatCompositeTypes)) {}

DebugInfoImporter::~DebugInfoImporter() = default;

DISubprogramAttr DebugInfoImporter::translate(llvm::DISubprogram *node) {
  return importer->translate(node);
}

DICompileUnitAttr DebugInfoImporter::translate(llvm::DICompileUnit *node) {
  return importer->translate(node);
}

DIGlobalVariableExpressionAttr
DebugInfoImporter::translate(llvm::DIGlobalVariableExpression *node) {
  return importer->translateGlobalVariableExpression(node);
}

DINodeAttr DebugInfoImporter::translate(llvm::DINode *node) {
  return importer->translate(node);
}

DIExpressionAttr DebugInfoImporter::translate(llvm::DIExpression *node) {
  return importer->translateExpression(node);
}

SmallVector<Attribute> DebugInfoImporter::translateCompositeTypes() {
  return importer->translateCompositeTypes();
}
