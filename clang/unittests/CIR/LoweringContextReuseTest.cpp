//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The lowering to LLVM IR keeps names it makes in a context, by context, on
// each thread. A context made where a freed one was must get names of its
// own: here two contexts in turn occupy one storage, and each lowers a call to
// a noreturn function, whose call takes the noreturn attribute through such a
// name.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Parser/Parser.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/LowerToLLVM.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "gtest/gtest.h"

#include <new>

namespace {

constexpr llvm::StringLiteral kModule = R"cir(
module attributes {cir.triple = "aarch64-none-linux-android21", cir.lang = #cir.lang<c>} {
  cir.func private @fail() extra(#cir<extra({noreturn = #cir.noreturn})>)
  cir.func dso_local @f() {
    cir.call @fail() : () -> () extra(#cir<extra({noreturn = #cir.noreturn})>)
    cir.unreachable
  }
}
)cir";

/// Whether the call `f` makes, lowered in `context`, is noreturn.
bool lowersNoReturnCall(mlir::MLIRContext &context) {
  context.loadDialect<cir::CIRDialect, mlir::DLTIDialect,
                      mlir::LLVM::LLVMDialect>();
  mlir::OwningOpRef<mlir::ModuleOp> module =
      mlir::parseSourceString<mlir::ModuleOp>(kModule, &context);
  if (!module)
    return false;
  llvm::LLVMContext llvmContext;
  std::unique_ptr<llvm::Module> lowered =
      cir::direct::lowerDirectlyFromCIRToLLVMIR(*module, llvmContext);
  if (!lowered)
    return false;
  llvm::Function *f = lowered->getFunction("f");
  if (!f)
    return false;
  for (llvm::Instruction &inst : f->getEntryBlock())
    if (auto *call = llvm::dyn_cast<llvm::CallInst>(&inst))
      return call->doesNotReturn();
  return false;
}

TEST(CIRLoweringContextReuse, ContextAtFreedAddress) {
  alignas(mlir::MLIRContext) unsigned char storage[sizeof(mlir::MLIRContext)];
  for (int round = 0; round < 2; ++round) {
    auto *context = new (storage) mlir::MLIRContext();
    EXPECT_TRUE(lowersNoReturnCall(*context)) << "round " << round;
    context->~MLIRContext();
  }
}

} // namespace
