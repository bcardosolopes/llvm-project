//===- TestSpecializeContext.cpp - What a clone's parameter reaches, tests ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A test pass: it treats the function named by `function` as a clone whose
// parameter `param` carries a fact, and writes what the specialization
// context computes: `cir.test.writer` on each operation that may write the
// parameter's object, `cir.test.derived` on each operation whose result may
// point into it, and `cir.test.no_writer_before` on each call. Nothing reads
// these attributes; they exist for lit tests.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "StdSpecialize.h"

#include "mlir/IR/Builders.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"

using namespace mlir;
using namespace cir::stdlib;

namespace mlir {
#define GEN_PASS_DEF_TESTSPECIALIZECONTEXT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

struct TestSpecializeContextPass
    : public impl::TestSpecializeContextBase<TestSpecializeContextPass> {
  using TestSpecializeContextBase::TestSpecializeContextBase;
  void runOnOperation() override {
    mlir::ModuleOp module = getOperation();
    mlir::SymbolTableCollection symbols;
    auto fn = symbols.lookupSymbolIn<cir::FuncOp>(
        module, mlir::StringAttr::get(module.getContext(), function));
    if (!fn || fn.isDeclaration() || param >= fn.getNumArguments())
      return;
    FactSpecializer specializer(module, symbols);
    SpecializeContext ctx(specializer, fn, /*depth=*/0, escaped);
    mlir::Builder b(module.getContext());
    for (mlir::Operation *writer : ctx.getWriters(param))
      writer->setAttr("cir.test.writer", b.getUnitAttr());
    for (mlir::Value v : ctx.getDerived(param))
      if (mlir::Operation *def = v.getDefiningOp())
        def->setAttr("cir.test.derived", b.getUnitAttr());
    fn.walk([&](cir::CallOp call) {
      call->setAttr("cir.test.no_writer_before",
                    b.getBoolAttr(ctx.noWriterBefore(param, call)));
    });
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createTestSpecializeContextPass() {
  return std::make_unique<TestSpecializeContextPass>();
}
