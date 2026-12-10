//===- TestRegionSuccessors.cpp - Print region successors, for tests ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A test pass: for every function it prints whether
// cir::hasUnmodeledControlFlow holds, and for every region-branch op the
// successors the interfaces name from its parent and from each terminator
// of its regions, and whether MLIR's dead code analysis finds the point
// after the op executable. Ops are numbered in pre-order within the function.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"

#include "mlir/Analysis/DataFlow/ConstantPropagationAnalysis.h"
#include "mlir/Analysis/DataFlow/DeadCodeAnalysis.h"
#include "mlir/Analysis/DataFlowFramework.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/Support/raw_ostream.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_TESTREGIONSUCCESSORS
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

struct TestRegionSuccessorsPass
    : public impl::TestRegionSuccessorsBase<TestRegionSuccessorsPass> {
  void runOnOperation() override {
    getOperation().walk([&](cir::FuncOp fn) {
      if (fn.isDeclaration())
        return;
      llvm::raw_ostream &os = llvm::outs();
      os << "func @" << fn.getSymName()
         << " unmodeled=" << (cir::hasUnmodeledControlFlow(fn) ? 1 : 0) << "\n";

      DataFlowSolver solver(DataFlowConfig().setInterprocedural(false));
      solver.load<dataflow::DeadCodeAnalysis>();
      solver.load<dataflow::SparseConstantPropagation>();
      bool solved = succeeded(solver.initializeAndRun(fn));

      llvm::DenseMap<Operation *, unsigned> number;
      fn.walk<WalkOrder::PreOrder>([&](Operation *op) {
        if (isa<RegionBranchOpInterface>(op))
          number.try_emplace(op, number.size());
      });
      auto name = [&](Operation *op) {
        std::string s;
        llvm::raw_string_ostream(s)
            << op->getName().getStringRef() << "#" << number.lookup(op);
        return s;
      };
      auto print = [&](Operation *op, llvm::ArrayRef<RegionSuccessor> succs) {
        if (succs.empty())
          os << " none";
        for (const RegionSuccessor &s : succs) {
          if (s.isParent())
            os << " after";
          else
            os << " region" << s.getSuccessor()->getRegionNumber();
        }
        os << "\n";
      };
      fn.walk<WalkOrder::PreOrder>([&](Operation *op) {
        auto branch = dyn_cast<RegionBranchOpInterface>(op);
        if (!branch)
          return;
        llvm::SmallVector<RegionSuccessor> succs;
        branch.getSuccessorRegions(RegionBranchPoint::parent(), succs);
        os << "  " << name(op) << " from parent:";
        print(op, succs);
        for (Region &region : op->getRegions())
          for (Block &block : region) {
            auto term = dyn_cast_if_present<RegionBranchTerminatorOpInterface>(
                block.getTerminator());
            if (!term)
              continue;
            succs.clear();
            llvm::SmallVector<Attribute> operands(term->getNumOperands());
            term.getSuccessorRegions(operands, succs);
            os << "    " << term->getName().getStringRef() << " in region"
               << region.getRegionNumber() << ":";
            print(op, succs);
          }
        if (solved) {
          const auto *exec = solver.lookupState<dataflow::Executable>(
              solver.getProgramPointAfter(op));
          os << "    after is " << (exec && exec->isLive() ? "live" : "dead")
             << "\n";
        }
      });
    });
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createTestRegionSuccessorsPass() {
  return std::make_unique<TestRegionSuccessorsPass>();
}
