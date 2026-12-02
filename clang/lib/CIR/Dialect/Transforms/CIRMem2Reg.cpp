//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "mlir/Analysis/DataLayoutAnalysis.h"
#include "mlir/IR/Dominance.h"
#include "mlir/Transforms/Mem2Reg.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/Support/TimeProfiler.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRMEM2REG
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

struct CIRMem2RegPass : public impl::CIRMem2RegBase<CIRMem2RegPass> {
  void runOnOperation() override;
};

void CIRMem2RegPass::runOnOperation() {
  llvm::TimeTraceScope scope("CIR Mem2Reg");

  const DataLayout &dataLayout =
      getAnalysis<DataLayoutAnalysis>().getAtOrAbove(getOperation());
  auto &dominance = getAnalysis<DominanceInfo>();
  Mem2RegStatistics statistics{&promotedAmount, &newBlockArgumentAmount};
  bool changed = false;

  getOperation()->walk<WalkOrder::PreOrder>([&](cir::FuncOp func) {
    // Skip bodiless functions, and optnone ones like LLVM's SROA and mem2reg.
    if (func.getBody().empty() ||
        func->hasAttr(cir::CIRDialect::getOptNoneAttrName()))
      return WalkResult::skip();

    // Leave aggregates for LLVM's SROA, and dynamically sized slots in memory.
    SmallVector<PromotableAllocationOpInterface> allocators;
    func.walk([&](cir::AllocaOp alloca) {
      if (!alloca.getDynAllocSize() &&
          !mlir::isa<cir::StructType, cir::UnionType, cir::ArrayType,
                     cir::ComplexType>(alloca.getAllocaType()))
        allocators.push_back(alloca);
    });

    OpBuilder builder(&func.getBody().front(), func.getBody().front().begin());
    if (succeeded(tryToPromoteMemorySlots(allocators, builder, dataLayout,
                                          dominance, statistics)))
      changed = true;
    return WalkResult::skip();
  });

  if (!changed)
    markAllAnalysesPreserved();
}

} // namespace

std::unique_ptr<Pass> mlir::createCIRMem2RegPass() {
  return std::make_unique<CIRMem2RegPass>();
}
