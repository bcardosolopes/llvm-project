//===- NonDominatingValues.h - Uses that a jump into a scope breaks -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A goto, a computed goto or a switch case can enter a scope after the
// declaration of a static local. CIRGen builds the variable's address once,
// at the declaration, and every later use in the scope reads that value. In
// structured ClangIR the uses are nested after the declaration, but once the
// jumps are branches, the address no longer dominates the uses that a jump
// reaches. For a thread-local variable the address is not a constant, and the
// LLVM IR would read it on a path that never computed it. FlattenCFG (for
// switch cases) and GotoSolver (for gotos) build such a value again in each
// block that uses it where it does not dominate, with any cast of it.
//
//===----------------------------------------------------------------------===//

#ifndef CIR_DIALECT_TRANSFORMS_NONDOMINATINGVALUES_H
#define CIR_DIALECT_TRANSFORMS_NONDOMINATINGVALUES_H

#include "mlir/IR/Builders.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/IRMapping.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallVector.h"

namespace cir {

/// Whether `op` can be built again next to a use: a constant, the address of
/// a global (a thread-local one included), or an address computed from such
/// values by a cast, a member access or a pointer offset, such as the cast
/// CIRGen makes when the initializer of a static gives the global another
/// type. Other pure operations are not rebuilt: a copy of `cir.freeze` need
/// not give the same value, and a division would run where it did not.
inline bool isRematerializable(mlir::Operation *op, unsigned depth = 0) {
  if (op->getNumRegions() != 0 || op->getNumResults() != 1 || depth > 4)
    return false;
  if (op->getNumOperands() == 0)
    return op->hasTrait<mlir::OpTrait::ConstantLike>() ||
           mlir::isa<cir::GetGlobalOp>(op);
  if (!mlir::isa<cir::CastOp, cir::GetMemberOp, cir::PtrStrideOp>(op))
    return false;
  return llvm::all_of(op->getOperands(), [&](mlir::Value operand) {
    mlir::Operation *def = operand.getDefiningOp();
    return def && isRematerializable(def, depth + 1);
  });
}

/// Builds `value` again at the builder's insertion point, with the
/// operations that compute its operands; `mapping` holds what is already
/// built, so an operand used twice is built once.
inline mlir::Value rematerialize(mlir::OpBuilder &builder, mlir::Value value,
                                 mlir::IRMapping &mapping) {
  if (mlir::Value built = mapping.lookupOrNull(value))
    return built;
  mlir::Operation *def = value.getDefiningOp();
  for (mlir::Value operand : def->getOperands())
    rematerialize(builder, operand, mapping);
  mlir::Value built = builder.clone(*def, mapping)->getResult(0);
  mapping.map(value, built);
  return built;
}

/// Builds each value that isRematerializable accepts again, before the first
/// use in each block where the value does not dominate the use.
inline void rematerializeNonDominatingValues(cir::FuncOp func) {
  mlir::DominanceInfo dominance(func);
  llvm::MapVector<std::pair<mlir::Operation *, mlir::Block *>,
                  llvm::SmallVector<mlir::OpOperand *, 2>>
      uses;
  func.getBody().walk([&](mlir::Operation *user) {
    for (mlir::OpOperand &use : user->getOpOperands()) {
      // An operand whose value was erased is null.
      if (!use.get())
        continue;
      mlir::Operation *def = use.get().getDefiningOp();
      if (!def || def->getBlock() == user->getBlock() ||
          !isRematerializable(def) || dominance.dominates(use.get(), user))
        continue;
      uses[{def, user->getBlock()}].push_back(&use);
    }
  });
  for (auto &[key, blockUses] : uses) {
    mlir::Operation *def = key.first;
    mlir::Operation *first = blockUses.front()->getOwner();
    for (mlir::OpOperand *use : blockUses)
      if (use->getOwner()->isBeforeInBlock(first))
        first = use->getOwner();
    mlir::OpBuilder builder(first);
    mlir::IRMapping mapping;
    mlir::Value clone = rematerialize(builder, def->getResult(0), mapping);
    for (mlir::OpOperand *use : blockUses)
      use->set(clone);
  }
}

} // namespace cir

#endif // CIR_DIALECT_TRANSFORMS_NONDOMINATINGVALUES_H
