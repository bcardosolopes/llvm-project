//===- TypeIdsAcrossImports.cpp - Distinct type ids from several imports --===//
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
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMIRToLLVMTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "mlir/Target/LLVMIR/Import.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/SourceMgr.h"
#include "gtest/gtest.h"

using namespace mlir;

// A type with internal linkage gets a distinct node as its CFI type id in
// each translation unit. Imported from two modules and linked into one, the
// two nodes must stay two: one would put both types in one CFI set.
TEST(TypeIdsAcrossImports, DistinctTypeIdsStayDistinct) {
  DialectRegistry registry;
  registry.insert<DLTIDialect, LLVM::LLVMDialect>();
  registerLLVMDialectImport(registry);
  registerBuiltinDialectTranslation(registry);
  registerLLVMDialectTranslation(registry);
  MLIRContext context(registry);

  auto import = [&](llvm::StringRef name) {
    llvm::LLVMContext llvmContext;
    llvm::SMDiagnostic err;
    std::string ir = ("define void @" + name +
                      "() !type !0 {\n"
                      "  ret void\n"
                      "}\n"
                      "!0 = !{i64 0, !1}\n"
                      "!1 = distinct !{}\n")
                         .str();
    std::unique_ptr<llvm::Module> module =
        llvm::parseAssemblyString(ir, err, llvmContext);
    EXPECT_TRUE(module);
    return translateLLVMIRToModule(std::move(module), &context);
  };
  OwningOpRef<ModuleOp> first = import("a");
  OwningOpRef<ModuleOp> second = import("b");
  ASSERT_TRUE(first && second);
  for (Operation &op : llvm::make_early_inc_range(*second->getBody()))
    op.moveBefore(first->getBody(), first->getBody()->end());

  llvm::LLVMContext llvmContext;
  std::unique_ptr<llvm::Module> linked =
      translateModuleToLLVMIR(*first, llvmContext);
  ASSERT_TRUE(linked);
  auto typeIdOf = [&](llvm::StringRef name) -> llvm::Metadata * {
    llvm::MDNode *type =
        linked->getFunction(name)->getMetadata(llvm::LLVMContext::MD_type);
    return type ? type->getOperand(1).get() : nullptr;
  };
  ASSERT_TRUE(typeIdOf("a") && typeIdOf("b"));
  EXPECT_NE(typeIdOf("a"), typeIdOf("b"));
}
