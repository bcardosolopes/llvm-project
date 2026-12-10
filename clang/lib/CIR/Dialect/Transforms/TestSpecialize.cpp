//===- TestSpecialize.cpp - Clone callees under a given fact, for tests ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A test pass: for each direct call to the function named by `callee`, it
// asks the specialization engine for a clone under one fact of kind `kind`
// about parameter `param`, and points the call at the clone. The fact is
// taken as given; real passes prove it at the call site first. It exists for
// lit tests of the engine and its kinds.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "StdSpecialize.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"

using namespace mlir;
using namespace cir::stdlib;

namespace mlir {
#define GEN_PASS_DEF_TESTSPECIALIZE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

struct TestSpecializePass
    : public impl::TestSpecializeBase<TestSpecializePass> {
  using TestSpecializeBase::TestSpecializeBase;
  void runOnOperation() override {
    mlir::ModuleOp module = getOperation();
    mlir::SymbolTableCollection symbols;
    FactSpecializer specializer(module, symbols);
    specializer.registerKind(makeShortStringKind());
    auto kindAttr = mlir::StringAttr::get(module.getContext(), kind);
    llvm::SmallVector<cir::CallOp> calls;
    module.walk([&](cir::CallOp call) {
      if (!call.isIndirect() && call.getCallee() == callee)
        calls.push_back(call);
    });
    for (cir::CallOp call : calls)
      specializer.specializeCall(call, {ParamFact{param, kindAttr, {}}},
                                 escaped);
    specializer.eraseUnusedClones();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createTestSpecializePass() {
  return std::make_unique<TestSpecializePass>();
}
