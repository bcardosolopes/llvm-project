//===- ConvertToLLVMIR.cpp - MLIR to LLVM IR conversion -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements a translation between the MLIR LLVM dialect and LLVM IR.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Target/LLVMIR/Dialect/All.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "mlir/Tools/mlir-translate/Translation.h"
#include "llvm/IR/DebugProgramInstruction.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CommandLine.h"

using namespace mlir;

[[clang::no_destroy]] static llvm::cl::opt<bool> printUseListOrder(
    "mlir-print-llvmir-uselistorder",
    llvm::cl::desc("Print uselistorder directives giving the translated "
                   "module's use-list order"),
    llvm::cl::init(false));

[[clang::no_destroy]] static llvm::cl::opt<bool> movedPassTranslation(
    "moved-pass-translation",
    llvm::cl::desc("Translate as for a pipeline that runs LLVM's passes in "
                   "MLIR: initializers without DataLayout folding, compile "
                   "units' globals lists as recorded"),
    llvm::cl::init(false));

namespace mlir {
void registerToLLVMIRTranslation() {
  TranslateFromMLIRRegistration registration(
      "mlir-to-llvmir", "Translate MLIR to LLVMIR",
      [](Operation *op, raw_ostream &output) {
        llvm::LLVMContext llvmContext;
        std::vector<LLVMUseListOrder> useListOrders;
        auto llvmModule =
            translateModuleToLLVMIR(op, llvmContext, "LLVMDialectModule",
                                    /*disableVerification=*/false,
                                    &useListOrders, movedPassTranslation);
        if (!llvmModule)
          return failure();
        if (!useListOrders.empty())
          applyUseListOrders(*llvmModule, useListOrders);

        llvmModule->removeDebugIntrinsicDeclarations();
        llvmModule->print(output, nullptr, printUseListOrder);
        return success();
      },
      [](DialectRegistry &registry) {
        registry.insert<DLTIDialect, func::FuncDialect>();
        registerAllToLLVMIRTranslations(registry);
      });
}
} // namespace mlir
