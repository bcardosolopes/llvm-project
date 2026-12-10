//===- AddressCSE.cpp - Reuse identical ClangIR address computations ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// CIRGen computes an address for every access: each use of a member emits
// its own `cir.get_member`, each use of a base its own `cir.base_class_addr`,
// each use of a converted value its own `cir.cast`. Lowered, they are
// identical getelementptrs and casts that LLVM's EarlyCSE removes in the
// first function pass it runs. This pass reuses the first of identical
// address computations and casts that dominates the others, so the lowered
// module carries one of each.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"

#include "mlir/IR/OperationSupport.h"
#include "llvm/ADT/DenseMapInfo.h"
#include "llvm/ADT/ScopedHashTable.h"
#include "llvm/Support/RecyclingAllocator.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRADDRESSCSE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// Identical ops: the same name, operands, attributes and result types;
/// locations do not count (as in MLIR's CSE).
struct EquivalentOp : public llvm::DenseMapInfo<Operation *> {
  static unsigned getHashValue(const Operation *op) {
    return OperationEquivalence::computeHash(
        const_cast<Operation *>(op),
        /*hashOperands=*/OperationEquivalence::directHashValue,
        /*hashResults=*/OperationEquivalence::ignoreHashValue,
        OperationEquivalence::IgnoreLocations);
  }
  static bool isEqual(const Operation *lhs, const Operation *rhs) {
    if (lhs == rhs)
      return true;
    if (lhs == getTombstoneKey() || lhs == getEmptyKey() ||
        rhs == getTombstoneKey() || rhs == getEmptyKey())
      return false;
    return OperationEquivalence::isEquivalentTo(
        const_cast<Operation *>(lhs), const_cast<Operation *>(rhs),
        OperationEquivalence::IgnoreLocations);
  }
};

using Allocator = llvm::RecyclingAllocator<
    llvm::BumpPtrAllocator, llvm::ScopedHashTableVal<Operation *, Operation *>>;
using Table =
    llvm::ScopedHashTable<Operation *, Operation *, EquivalentOp, Allocator>;

/// A cast that computes nothing but its operand's value in another type.
/// Floating-point conversions stay, for code that reads the floating-point
/// environment.
bool isPlainCast(cir::CastOp cast) {
  switch (cast.getKind()) {
  case cir::CastKind::integral:
  case cir::CastKind::bitcast:
  case cir::CastKind::int_to_bool:
  case cir::CastKind::bool_to_int:
  case cir::CastKind::ptr_to_bool:
  case cir::CastKind::ptr_to_int:
  case cir::CastKind::int_to_ptr:
  case cir::CastKind::array_to_ptrdecay:
  case cir::CastKind::address_space:
    return true;
  default:
    return false;
  }
}

/// An op that computes an address, or a plain cast, from its operands alone.
bool isCandidate(Operation *op) {
  if (op->getNumResults() != 1 || op->getNumRegions() != 0)
    return false;
  if (auto cast = dyn_cast<cir::CastOp>(op))
    return isPlainCast(cast);
  if (auto global = dyn_cast<cir::GetGlobalOp>(op))
    return !global.getTls();
  return isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp,
             cir::BaseClassAddrOp, cir::DerivedClassAddrOp,
             cir::VTableGetVPtrOp>(op);
}

struct CIRAddressCSEPass : public impl::CIRAddressCSEBase<CIRAddressCSEPass> {
  using CIRAddressCSEBase::CIRAddressCSEBase;

  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    // A coroutine may resume on another thread, and its regions do not say
    // where it suspends. A goto, a label, or a case nested below its switch
    // enters a region in the middle, past ops of the blocks that hold it.
    bool noBody = func.getBody().empty(); // debug-ops: counts blocks, not ops
    if (noBody || func.getCoroutine() || cir::hasUnmodeledControlFlow(func)) {
      markAllAnalysesPreserved();
      return;
    }
    Table table;
    unsigned before = numReused;
    processRegion(func.getBody(), table);
    if (numReused == before)
      markAllAnalysesPreserved();
  }

  /// An op dominates the ops after it in its block and every op in the
  /// regions of the ops after it that are not isolated from above, in a
  /// function without unmodeled control flow. Blocks of one region do not
  /// share: a region with several blocks is a CFG whose dominance this does
  /// not compute.
  void processRegion(Region &region, Table &table) {
    for (Block &block : region) {
      llvm::ScopedHashTableScope<Operation *, Operation *, EquivalentOp,
                                 Allocator>
          scope(table);
      for (Operation &op : llvm::make_early_inc_range(block)) {
        if (isCandidate(&op)) {
          if (Operation *first = table.lookup(&op)) {
            op.getResult(0).replaceAllUsesWith(first->getResult(0));
            op.erase();
            ++numReused;
            continue;
          }
          table.insert(&op, &op);
          continue;
        }
        // A region isolated from above (OpenMP's `omp.target`) uses no
        // value from outside it.
        for (Region &nested : op.getRegions()) {
          if (op.hasTrait<OpTrait::IsIsolatedFromAbove>()) {
            Table isolated;
            processRegion(nested, isolated);
            continue;
          }
          processRegion(nested, table);
        }
      }
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRAddressCSEPass() {
  return std::make_unique<CIRAddressCSEPass>();
}
