//===- ExportODRTypes.cpp - Composite types unified by ODR identifier -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Export.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "gtest/gtest.h"

using namespace mlir;

/// Translates `source` into `llvmContext` with ODR type uniquing on, as LTO
/// links modules.
static std::unique_ptr<llvm::Module>
translateWithODRUniquing(llvm::StringRef source,
                         llvm::LLVMContext &llvmContext) {
  DialectRegistry registry;
  registry.insert<LLVM::LLVMDialect>();
  registerBuiltinDialectTranslation(registry);
  registerLLVMDialectTranslation(registry);
  MLIRContext context(registry);
  OwningOpRef<ModuleOp> module = parseSourceString<ModuleOp>(source, &context);
  if (!module)
    return nullptr;
  llvmContext.enableDebugTypeODRUniquing();
  return translateModuleToLLVMIR(*module, llvmContext);
}

/// The composite type of global `name`'s only debug info expression, or null.
static llvm::DICompositeType *typeOf(llvm::Module &module,
                                     llvm::StringRef name) {
  llvm::SmallVector<llvm::DIGlobalVariableExpression *> expressions;
  module.getGlobalVariable(name)->getDebugInfo(expressions);
  if (expressions.size() != 1)
    return nullptr;
  return llvm::dyn_cast_or_null<llvm::DICompositeType>(
      expressions.front()->getVariable()->getType());
}

// Copies of a class's type with one identifier are one type. A copy whose tag
// differs (a class one unit declares as a struct) is a type of its own.
TEST(ExportODRTypes, CopiesWithOneTagAreOneType) {
  llvm::LLVMContext llvmContext;
  std::unique_ptr<llvm::Module> llvmModule =
      translateWithODRUniquing(R"mlir(
    #file = #llvm.di_file<"a.cpp" in "/">
    #cu = #llvm.di_compile_unit<id = distinct[0]<>,
        sourceLanguage = DW_LANG_C_plus_plus_14, file = #file,
        isOptimized = true, emissionKind = Full>
    #s1 = #llvm.di_composite_type<tag = DW_TAG_structure_type, name = "S",
        file = #file, line = 1, sizeInBits = 32, identifier = "_ZTS1S">
    #s2 = #llvm.di_composite_type<tag = DW_TAG_structure_type, name = "S",
        file = #file, line = 2, sizeInBits = 32, identifier = "_ZTS1S">
    #c = #llvm.di_composite_type<tag = DW_TAG_class_type, name = "S",
        file = #file, line = 3, sizeInBits = 32, identifier = "_ZTS1S">
    llvm.mlir.global external @a() {dbg_exprs = [
      #llvm.di_global_variable_expression<var = <scope = #cu, name = "a",
          file = #file, line = 1, type = #s1, isDefined = true>, expr = <>>]}
      : i32
    llvm.mlir.global external @b() {dbg_exprs = [
      #llvm.di_global_variable_expression<var = <scope = #cu, name = "b",
          file = #file, line = 2, type = #s2, isDefined = true>, expr = <>>]}
      : i32
    llvm.mlir.global external @c() {dbg_exprs = [
      #llvm.di_global_variable_expression<var = <scope = #cu, name = "c",
          file = #file, line = 3, type = #c, isDefined = true>, expr = <>>]}
      : i32
  )mlir",
                               llvmContext);
  ASSERT_TRUE(llvmModule);

  ASSERT_TRUE(typeOf(*llvmModule, "a"));
  EXPECT_EQ(typeOf(*llvmModule, "a"), typeOf(*llvmModule, "b"));
  ASSERT_TRUE(typeOf(*llvmModule, "c"));
  EXPECT_NE(typeOf(*llvmModule, "a"), typeOf(*llvmModule, "c"));
  EXPECT_EQ(typeOf(*llvmModule, "c")->getTag(), llvm::dwarf::DW_TAG_class_type);
}

// A declaration translated before the definition becomes the definition, and
// a declaration translated after it is the definition.
TEST(ExportODRTypes, DeclarationsAreTheDefinition) {
  llvm::LLVMContext llvmContext;
  std::unique_ptr<llvm::Module> llvmModule =
      translateWithODRUniquing(R"mlir(
    #file = #llvm.di_file<"a.cpp" in "/">
    #cu = #llvm.di_compile_unit<id = distinct[0]<>,
        sourceLanguage = DW_LANG_C_plus_plus_14, file = #file,
        isOptimized = true, emissionKind = Full>
    #before = #llvm.di_composite_type<tag = DW_TAG_structure_type, name = "S",
        file = #file, line = 1, flags = FwdDecl, identifier = "_ZTS1S">
    #def = #llvm.di_composite_type<tag = DW_TAG_structure_type, name = "S",
        file = #file, line = 2, sizeInBits = 32, identifier = "_ZTS1S">
    #after = #llvm.di_composite_type<tag = DW_TAG_structure_type, name = "S",
        file = #file, line = 3, flags = FwdDecl, identifier = "_ZTS1S">
    llvm.mlir.global external @a() {dbg_exprs = [
      #llvm.di_global_variable_expression<var = <scope = #cu, name = "a",
          file = #file, line = 1, type = #before, isDefined = true>,
          expr = <>>]}
      : i32
    llvm.mlir.global external @b() {dbg_exprs = [
      #llvm.di_global_variable_expression<var = <scope = #cu, name = "b",
          file = #file, line = 2, type = #def, isDefined = true>, expr = <>>]}
      : i32
    llvm.mlir.global external @c() {dbg_exprs = [
      #llvm.di_global_variable_expression<var = <scope = #cu, name = "c",
          file = #file, line = 3, type = #after, isDefined = true>,
          expr = <>>]}
      : i32
  )mlir",
                               llvmContext);
  ASSERT_TRUE(llvmModule);

  llvm::DICompositeType *type = typeOf(*llvmModule, "b");
  ASSERT_TRUE(type);
  EXPECT_FALSE(type->isForwardDecl());
  EXPECT_EQ(type->getLine(), 2u);
  EXPECT_EQ(typeOf(*llvmModule, "a"), type);
  EXPECT_EQ(typeOf(*llvmModule, "c"), type);
}
