//===- ImportMetadataKinds.cpp - Metadata kinds across import contexts ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMIRToLLVMTranslation.h"
#include "mlir/Target/LLVMIR/Import.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SourceMgr.h"
#include "gtest/gtest.h"

using namespace mlir;

// The LLVM dialect imports metadata kinds such as `srcloc` that have no fixed
// ID: an LLVMContext assigns one when the kind is first named. An import from
// a second context must use that context's IDs, where the ID `srcloc` got in
// the first context can belong to another kind.
TEST(ImportMetadataKinds, CustomKindsAreLookedUpInEachContext) {
  DialectRegistry registry;
  registry.insert<DLTIDialect, LLVM::LLVMDialect>();
  registerLLVMDialectImport(registry);
  MLIRContext context(registry);
  auto import = [&](llvm::LLVMContext &llvmContext, llvm::StringRef ir) {
    llvm::SMDiagnostic err;
    std::unique_ptr<llvm::Module> module =
        llvm::parseAssemblyString(ir, err, llvmContext);
    EXPECT_TRUE(module);
    return translateLLVMIRToModule(std::move(module), &context);
  };

  llvm::LLVMContext first;
  EXPECT_TRUE(import(first, "define void @f() {\n  ret void\n}\n"));

  // `custom` takes the first free kind ID in `second`, the one `srcloc` got in
  // `first`.
  llvm::LLVMContext second;
  EXPECT_TRUE(import(second, "define void @g() {\n"
                             "  ret void, !custom !0\n"
                             "}\n"
                             "!0 = !{}\n"));
}
