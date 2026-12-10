//===- StdRaise.cpp - Stamp and strip the raised std-library layer --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// cir-std-raise writes the semantic identity of libc++ functions (cir.std)
// and the module's container records (cir.std_records); cir-std-strip removes
// them. Both are off unless -cir-std-containers or -cir-std-raise is given.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "StdQueries.h"

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/raw_ostream.h"

#define DEBUG_TYPE "cir-std-raise"

using namespace mlir;
using namespace cir::stdlib;

namespace mlir {
#define GEN_PASS_DEF_STDRAISE
#define GEN_PASS_DEF_STDSTRIP
#define GEN_PASS_DEF_TESTSTDCLASSIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

ALWAYS_ENABLED_STATISTIC(NumStamped, "functions stamped with a std identity");

static llvm::cl::opt<bool>
    clEnable("cir-std-containers",
             llvm::cl::desc("Run the ClangIR std::string / std::vector passes"),
             llvm::cl::init(false), llvm::cl::Hidden);
static llvm::cl::opt<bool> clRaise(
    "cir-std-raise",
    llvm::cl::desc("Stamp the semantic identity of libc++ functions (implied "
                   "by -cir-std-containers)"),
    llvm::cl::init(false), llvm::cl::Hidden);
static llvm::cl::opt<bool> clKeepTags(
    "cir-std-keep-tags",
    llvm::cl::desc("Keep the cir.std stamps on the module (no cir-std-strip)"),
    llvm::cl::init(false), llvm::cl::Hidden);
static llvm::cl::opt<bool> clTagsFat(
    "cir-std-tags-fat",
    llvm::cl::desc("Stamp the ClangIR of a fat object (-fclangir-fat-objects) "
                   "with the std-library layer's identities and records, for "
                   "the whole-app stage; the object itself is unchanged"),
    llvm::cl::init(false), llvm::cl::Hidden);
static llvm::cl::opt<bool> clPrintStats(
    "cir-std-containers-stats",
    llvm::cl::desc("Print CIR-STD-STATS JSON lines per translation unit"),
    llvm::cl::init(false), llvm::cl::Hidden);

namespace cir::stdlib {
bool isStdContainersEnabled() { return clEnable; }
bool printStdStats() { return clPrintStats; }
} // namespace cir::stdlib

namespace {

struct StdRaisePass : public impl::StdRaiseBase<StdRaisePass> {
  void runOnOperation() override {
    unsigned stamped = stampStdTags(getOperation());
    NumStamped += stamped;
    // Summaries read the stamps (classified library calls), so they come
    // second.
    unsigned summarized = stampCalleeSummaries(getOperation());
    if (clPrintStats)
      llvm::errs() << "CIR-STD-STATS {\"stamped\":" << stamped
                   << ",\"summarized\":" << summarized << "}\n";
  }
};

struct StdStripPass : public impl::StdStripBase<StdStripPass> {
  void runOnOperation() override { stripStdTags(getOperation()); }
};

struct TestStdClassifyPass
    : public impl::TestStdClassifyBase<TestStdClassifyPass> {
  void runOnOperation() override {
    mlir::ModuleOp module = getOperation();
    mlir::MLIRContext *ctx = module.getContext();
    module.walk([&](cir::FuncOp fn) {
      if (auto tag = classifyFunction(fn))
        fn->setAttr(
            "cir.test.std_tag",
            mlir::StringAttr::get(ctx, (getFamilyName(tag->family) + "." +
                                        getMemberName(tag->member))
                                           .str()));
    });
    for (auto global : module.getOps<cir::GlobalOp>()) {
      mlir::Type t = global.getSymType();
      while (auto array = mlir::dyn_cast<cir::ArrayType>(t))
        t = array.getElementType();
      auto info = classifyStdRecord(t, module);
      if (!info)
        continue;
      std::string text = getFamilyName(info->family).str();
      if (info->shortCapacity)
        text += ":sso=" + std::to_string(info->shortCapacity);
      global->setAttr("cir.test.std_record", mlir::StringAttr::get(ctx, text));
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createStdRaisePass() {
  return std::make_unique<StdRaisePass>();
}

std::unique_ptr<Pass> mlir::createStdStripPass() {
  return std::make_unique<StdStripPass>();
}

std::unique_ptr<Pass> mlir::createTestStdClassifyPass() {
  return std::make_unique<TestStdClassifyPass>();
}

std::unique_ptr<Pass> mlir::createStdRaisePassIfEnabled() {
  if (!clEnable && !clRaise)
    return nullptr;
  return std::make_unique<StdRaisePass>();
}

bool mlir::stdTagsInFatObjects() { return clTagsFat; }

unsigned mlir::stampStdTagsForFatObject(mlir::ModuleOp module) {
  return stampStdTagsForStage(module);
}

std::unique_ptr<Pass> mlir::createStdStripPassIfEnabled() {
  if ((!clEnable && !clRaise) || clKeepTags)
    return nullptr;
  return std::make_unique<StdStripPass>();
}
