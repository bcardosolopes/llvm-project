//===- LegalizeForExport.cpp - Prepare for translation to LLVM IR ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/LLVMIR/Transforms/LegalizeForExport.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/Transforms/DIExpressionLegalization.h"
#include "mlir/IR/Block.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallPtrSet.h"

#include <limits>

namespace mlir {
namespace LLVM {
#define GEN_PASS_DEF_LLVMLEGALIZEFOREXPORTPASS
#include "mlir/Dialect/LLVMIR/Transforms/Passes.h.inc"
} // namespace LLVM
} // namespace mlir

using namespace mlir;

/// Records in `llvm.phi_positions` the place of every edge into `successor`
/// in the order the export gives the successor's phis (see
/// `LLVMDialect::getPhiPositionsAttrName`): an explicit position for each edge
/// keeps that order when an edge moves to a new block.
static void pinPhiPositions(Block *successor,
                            DenseMap<Block *, unsigned> &blockIndex) {
  StringRef name = LLVM::LLVMDialect::getPhiPositionsAttrName();
  if (blockIndex.empty())
    for (auto [i, block] : llvm::enumerate(*successor->getParent()))
      blockIndex[&block] = i;
  struct Edge {
    Operation *owner;
    unsigned successor;
    int64_t position;
    unsigned blockIndex;
  };
  SmallVector<Edge> edges;
  for (BlockOperand &use : successor->getUses()) {
    Operation *owner = use.getOwner();
    unsigned index = use.getOperandNumber();
    int64_t position = std::numeric_limits<int64_t>::max();
    if (auto attr = owner->getAttrOfType<DenseI32ArrayAttr>(name);
        attr && index < attr.size() && attr[index] >= 0)
      position = attr[index];
    auto it = blockIndex.find(owner->getBlock());
    edges.push_back({owner, index, position,
                     it == blockIndex.end()
                         ? std::numeric_limits<unsigned>::max()
                         : it->second});
  }
  llvm::stable_sort(edges, [](const Edge &a, const Edge &b) {
    if (a.position != b.position)
      return a.position < b.position;
    return std::make_pair(a.blockIndex, a.successor) >
           std::make_pair(b.blockIndex, b.successor);
  });
  Builder builder(successor->getParent()->getContext());
  for (auto [rank, edge] : llvm::enumerate(edges)) {
    SmallVector<int32_t> positions(edge.owner->getNumSuccessors(), -1);
    if (auto attr = edge.owner->getAttrOfType<DenseI32ArrayAttr>(name))
      llvm::copy(attr.asArrayRef().take_front(positions.size()),
                 positions.begin());
    positions[edge.successor] = rank;
    edge.owner->setAttr(name, builder.getDenseI32ArrayAttr(positions));
  }
}

/// The edge `successor` of `terminator` now reaches its block through
/// `forward`: the position of the edge among the incoming values of each phi
/// with an order of its own (`llvm.phi_arg_positions`) goes with it, so the
/// export orders those phis' incoming values as before. (The block's order,
/// `llvm.phi_positions`, moves in `ensureDistinctSuccessors`.)
static void moveArgPositions(Operation *terminator, unsigned successor,
                             Operation *forward) {
  MLIRContext *context = terminator->getContext();
  StringRef argPositionsName = LLVM::LLVMDialect::getPhiArgPositionsAttrName();
  auto perSuccessor = terminator->getAttrOfType<ArrayAttr>(argPositionsName);
  if (!perSuccessor || successor >= perSuccessor.size() ||
      !isa<DenseI32ArrayAttr>(perSuccessor[successor]))
    return;
  forward->setAttr(argPositionsName,
                   ArrayAttr::get(context, {perSuccessor[successor]}));
  SmallVector<Attribute> remaining(perSuccessor.begin(), perSuccessor.end());
  remaining[successor] = UnitAttr::get(context);
  terminator->setAttr(argPositionsName, ArrayAttr::get(context, remaining));
}

/// If the given block has the same successor with different arguments,
/// introduce dummy successor blocks so that all successors of the given block
/// are different. With `movedPassTranslation`, the dummy blocks are created in
/// the order of the edges they take (as LLVM numbers a terminator's
/// successors), and each also takes its edge's place among the incoming orders
/// of the phis with their own (`llvm.phi_arg_positions`); otherwise they are
/// created successor by successor, in the order of each successor's first
/// edge. (Upstream follows a map keyed by block address, so the order of the
/// dummy blocks, and of the edges into them, depends on heap addresses.)
static void ensureDistinctSuccessors(Block &bb,
                                     DenseMap<Block *, unsigned> &blockIndex,
                                     bool movedPassTranslation) {
  // Early exit if the block cannot have successors.
  if (bb.empty() || !bb.back().mightHaveTrait<OpTrait::IsTerminator>())
    return;

  auto *terminator = bb.getTerminator();

  // If a successor appears for the second or more time in the terminator,
  // create a new dummy block that unconditionally branches to the original
  // destination, and retarget the terminator to branch to this new block.
  // There is no need to pass arguments to the dummy block because it will be
  // dominated by the original block and can therefore use any values defined in
  // the original block.
  OpBuilder builder(terminator->getContext());
  StringRef phiPositions = LLVM::LLVMDialect::getPhiPositionsAttrName();
  auto forwardEdge = [&](Block *successor, int position) {
    Block *dummyBlock = builder.createBlock(bb.getParent());
    terminator->setSuccessor(dummyBlock, position);
    for (BlockArgument arg : successor->getArguments())
      dummyBlock->addArgument(arg.getType(), arg.getLoc());
    auto forward = LLVM::BrOp::create(builder, terminator->getLoc(),
                                      dummyBlock->getArguments(), successor);
    // LLVM IR repeats the edge instead; let an exporter's consumer fold this
    // block back (see ModuleImport's invoke forwarding block).
    forward->setDiscardableAttr("llvm_forwarding_branch",
                                builder.getUnitAttr());
    SmallVector<int32_t> positions(
        terminator->getAttrOfType<DenseI32ArrayAttr>(phiPositions)
            .asArrayRef());
    forward->setAttr(phiPositions,
                     builder.getDenseI32ArrayAttr(positions[position]));
    positions[position] = -1;
    terminator->setAttr(phiPositions, builder.getDenseI32ArrayAttr(positions));
    if (movedPassTranslation)
      moveArgPositions(terminator, position, forward);
  };

  // Blocks with no arguments are safe even if they appear multiple times
  // because they don't need PHI nodes.
  if (movedPassTranslation) {
    // The dummy block's branch takes over the edge's place among the phis'
    // incoming values; LLVM IR's repeated edge has one. Each successor's
    // edges get their places before its first edge moves.
    llvm::SmallPtrSet<Block *, 4> seen, pinned;
    for (int i = 0, e = terminator->getNumSuccessors(); i < e; ++i) {
      Block *successor = terminator->getSuccessor(i);
      if (successor->getNumArguments() == 0 || seen.insert(successor).second)
        continue;
      if (pinned.insert(successor).second)
        pinPhiPositions(successor, blockIndex);
      forwardEdge(successor, i);
    }
    return;
  }

  // Find repeated successors with arguments.
  llvm::SmallMapVector<Block *, SmallVector<int, 4>, 4> successorPositions;
  for (int i = 0, e = terminator->getNumSuccessors(); i < e; ++i) {
    Block *successor = terminator->getSuccessor(i);
    if (successor->getNumArguments() == 0)
      continue;
    successorPositions[successor].push_back(i);
  }
  for (const auto &successor : successorPositions) {
    if (successor.second.size() < 2)
      continue;
    // The dummy block's branch takes over the edge's place among the phis'
    // incoming values; LLVM IR's repeated edge has one.
    pinPhiPositions(successor.first, blockIndex);
    // Start from the second occurrence of a block in the successor list.
    for (int position : llvm::drop_begin(successor.second, 1))
      forwardEdge(successor.first, position);
  }
}

void mlir::LLVM::ensureDistinctSuccessors(Operation *op,
                                          bool movedPassTranslation) {
  op->walk([&](Operation *nested) {
    for (Region &region : llvm::make_early_inc_range(nested->getRegions())) {
      DenseMap<Block *, unsigned> blockIndex;
      for (Block &block : llvm::make_early_inc_range(region)) {
        ::ensureDistinctSuccessors(block, blockIndex, movedPassTranslation);
      }
    }
  });
}

namespace {
struct LegalizeForExportPass
    : public LLVM::impl::LLVMLegalizeForExportPassBase<LegalizeForExportPass> {
  void runOnOperation() override {
    LLVM::ensureDistinctSuccessors(getOperation());
    LLVM::legalizeDIExpressionsRecursively(getOperation());
  }
};
} // namespace
