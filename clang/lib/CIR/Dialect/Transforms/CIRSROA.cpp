//===- CIRSROA.cpp - Split record and array locals ------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Runs MLIR's SROA on the allocas of a `cir.func`. The CIR destructuring
// interfaces in CIRMemorySlot.cpp decide which slots split and how.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Transforms/SROA.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/CommandLine.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRSROA
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

// Off switches of the rules, for measurement.
static llvm::cl::opt<bool> clNoRefuseUnsplitCopies(
    "cir-sroa-no-refuse-unsplit-copies", llvm::cl::Hidden,
    llvm::cl::desc("cir-sroa: turn refuse-unsplit-copies off"),
    llvm::cl::init(false));
static llvm::cl::opt<bool>
    clNoWholeCopySlices("cir-sroa-no-whole-copy-slices", llvm::cl::Hidden,
                        llvm::cl::desc("cir-sroa: turn whole-copy-slices off"),
                        llvm::cl::init(false));

/// The other side of `copy` from `slot`.
static mlir::Value otherSide(cir::CopyOp copy, mlir::Value slot) {
  return copy.getDst() == slot ? copy.getSrc() : copy.getDst();
}

/// Removes from `candidates` each local with a `cir.copy` whose other side is
/// neither a remaining candidate nor memory an argument reaches, until none
/// is left. Each local is removed once and each of its copies is looked at
/// once then, so the work is linear in the uses of the candidates. Returns
/// how many it removed.
static unsigned
refuseUnsplitCopies(llvm::SmallVectorImpl<cir::AllocaOp> &candidates) {
  llvm::DenseSet<mlir::Value> splits;
  for (cir::AllocaOp alloca : candidates)
    splits.insert(alloca.getResult());
  llvm::SmallVector<mlir::Value> refused;
  for (cir::AllocaOp alloca : candidates) {
    mlir::Value slot = alloca.getResult();
    auto users = slot.getUsers(); // debug-uses: only its copies count
    for (mlir::Operation *user : users) {
      auto copy = mlir::dyn_cast<cir::CopyOp>(user);
      if (copy && !splits.contains(otherSide(copy, slot)) &&
          !cir::isArgumentMemory(otherSide(copy, slot))) {
        splits.erase(slot);
        refused.push_back(slot);
        break;
      }
    }
  }
  for (unsigned i = 0; i < refused.size(); ++i) {
    auto users = refused[i].getUsers(); // debug-uses: only its copies count
    for (mlir::Operation *user : users)
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
        mlir::Value other = otherSide(copy, refused[i]);
        if (splits.erase(other))
          refused.push_back(other);
      }
  }
  llvm::erase_if(candidates, [&](cir::AllocaOp alloca) {
    return !splits.contains(alloca.getResult());
  });
  return refused.size();
}

bool cir::destructureLocals(cir::FuncOp func, mlir::SROAStatistics statistics,
                            uint64_t maxSlotBytes, const SROARules *given,
                            llvm::Statistic *refusedCopies) {
  if (func.isDeclaration())
    return false;
  SROARules rules = given ? *given : SROARules();
  if (clNoRefuseUnsplitCopies)
    rules.refuseUnsplitCopies = false;
  if (clNoWholeCopySlices)
    rules.wholeCopySlices = false;
  // The scope lets AllocaOp::getDestructurableSlots apply whole-copy-slices
  // to each local, including the members' locals the split makes.
  SROARulesScope scope(rules);
  DataLayout dataLayout = DataLayout::closest(func);
  llvm::SmallVector<cir::AllocaOp> candidates;
  func.walk([&](cir::AllocaOp alloca) {
    if (maxSlotBytes &&
        dataLayout.getTypeSize(alloca.getAllocaType()) > maxSlotBytes)
      return;
    if (!alloca.getDestructurableSlots().empty())
      candidates.push_back(alloca);
  });
  if (rules.refuseUnsplitCopies) {
    unsigned refused = refuseUnsplitCopies(candidates);
    if (refusedCopies)
      *refusedCopies += refused;
  }
  if (candidates.empty())
    return false;
  llvm::SmallVector<DestructurableAllocationOpInterface> allocators(
      candidates.begin(), candidates.end());
  OpBuilder builder(func.getContext());
  return succeeded(
      tryToDestructureMemorySlots(allocators, builder, dataLayout, statistics));
}

namespace {

struct CIRSROAPass : public impl::CIRSROABase<CIRSROAPass> {
  CIRSROAPass() = default;
  explicit CIRSROAPass(uint64_t maxSlotBytes) {
    this->maxSlotBytes = maxSlotBytes;
    refuseUnsplitCopies = false;
    wholeCopySlices = false;
  }

  void runOnOperation() override {
    SROAStatistics statistics{&numDestructured, &numWithMemoryBenefit,
                              &maxSubelements};
    cir::SROARules rules;
    rules.refuseUnsplitCopies = refuseUnsplitCopies;
    rules.wholeCopySlices = wholeCopySlices;
    if (!cir::destructureLocals(getOperation(), statistics, maxSlotBytes,
                                &rules, &numRefusedCopies))
      markAllAnalysesPreserved();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRSROAPass(uint64_t maxSlotBytes) {
  return std::make_unique<CIRSROAPass>(maxSlotBytes);
}

std::unique_ptr<Pass> mlir::createCIRSROAPass() {
  return std::make_unique<CIRSROAPass>();
}
