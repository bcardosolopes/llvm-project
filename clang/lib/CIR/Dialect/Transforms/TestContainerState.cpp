//===- TestContainerState.cpp - Container facts as attributes, for tests --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A test pass: it runs the container state analysis on every function and
// writes, on each classified library call on a tracked object, the facts
// that hold before the call as a `cir.test.container_facts` string. Nothing
// reads that attribute; it exists so lit tests can check the analysis
// without a transform. It runs only with `-mllvm -cir-test-container-state`.
//
//===----------------------------------------------------------------------===//

#include "ContainerStateAnalysis.h"
#include "PassDetail.h"
#include "StdQueries.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"

using namespace mlir;
using namespace cir::stdlib;

namespace mlir {
#define GEN_PASS_DEF_TESTCONTAINERSTATE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

static llvm::cl::opt<bool> clTestContainerState(
    "cir-test-container-state",
    llvm::cl::desc("Write the container analysis' facts on library calls "
                   "(for tests)"),
    llvm::cl::init(false), llvm::cl::Hidden);

namespace {

struct TestContainerStatePass
    : public impl::TestContainerStateBase<TestContainerStatePass> {
  void runOnOperation() override {
    mlir::SymbolTableCollection symbols;
    llvm::SmallVector<cir::FuncOp> functions;
    getOperation().walk([&](cir::FuncOp fn) {
      if (!fn.isDeclaration() && !fn.getAliasee())
        functions.push_back(fn);
    });
    for (cir::FuncOp fn : functions) {
      ContainerStateAnalysis analysis(fn, symbols, ContainerAnalysisOptions());
      if (!analysis.isValid())
        continue;
      for (auto &[op, info] : analysis.getStdCalls()) {
        if (!analysis.lookupTracked(info.object) ||
            ContainerStateAnalysis::isInExceptionRegion(op))
          continue;
        ContainerFacts f = analysis.getFactsBefore(op, info.object);
        std::string text;
        llvm::raw_string_ostream os(text);
        os << getMemberName(info.member) << ": size [" << f.size.lo << ", ";
        if (f.size.hi == SizeInterval::kInf)
          os << "inf";
        else
          os << f.size.hi;
        os << "]";
        if (f.capacityLowerBound)
          os << ", capacity >= " << f.capacityLowerBound;
        if (f.capacitySymbol)
          os << ", capacity >= a value";
        if (f.rep == StringRep::Short)
          os << ", short";
        else if (f.rep == StringRep::Long)
          os << ", long";
        if (f.contents)
          os << ", contents '" << *f.contents << "'";
        os << (f.escaped ? ", escaped" : ", local");
        op->setAttr("cir.test.container_facts",
                    mlir::StringAttr::get(op->getContext(), os.str()));
      }
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createTestContainerStatePass() {
  return std::make_unique<TestContainerStatePass>();
}

std::unique_ptr<Pass> mlir::createTestContainerStatePassIfEnabled() {
  if (!clTestContainerState)
    return nullptr;
  return std::make_unique<TestContainerStatePass>();
}
