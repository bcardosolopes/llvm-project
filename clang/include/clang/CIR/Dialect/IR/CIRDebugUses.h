//===- CIRDebugUses.h - Use queries that skip debug ops ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// With -g, `cir.debug.value` and `cir.debug.declare` are
// ordinary users of the values they describe, so MLIR's use queries
// (`use_empty`, `hasOneUse`, `getUsers`, the use counts) see them. A ClangIR
// pass that decides from a use query asks these instead, so that -g does not
// change the code it makes; and before it erases an op that only debug ops
// use, it releases their uses (`releaseDebugUses`), as LLVM kills a debug
// record. CIR/Lint/debug-uses.test counts the raw queries left in the
// transforms. A pass that decides from the shape of a block, such as its
// first op or the op after another, steps over debug ops the same way.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRDEBUGUSES_H
#define CLANG_CIR_DIALECT_IR_CIRDEBUGUSES_H

#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/Builders.h"
#include "mlir/Interfaces/FunctionInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "llvm/ADT/STLExtras.h"

namespace cir {

/// The ops that record where a variable's value is for the debugger. They
/// are not code: no decision of a pass counts them, so that `-g` does not
/// change what it does.
inline bool isDebugOp(mlir::Operation *op) {
  return mlir::isa<cir::DebugValueOp, cir::DebugDeclareOp>(op);
}

inline bool isNotDebugOp(mlir::Operation *op) { return !isDebugOp(op); }

/// The first op of `block` that is not a debug op, or null.
inline mlir::Operation *firstNonDebugOp(mlir::Block &block) {
  for (mlir::Operation &op : block)
    if (!isDebugOp(&op))
      return &op;
  return nullptr;
}

/// The first op after `op` in its block that is not a debug op, or null.
inline mlir::Operation *nextNonDebugOp(mlir::Operation *op) {
  do
    op = op->getNextNode();
  while (op && isDebugOp(op));
  return op;
}

/// The last op before `op` in its block that is not a debug op, or null.
inline mlir::Operation *prevNonDebugOp(mlir::Operation *op) {
  do
    op = op->getPrevNode();
  while (op && isDebugOp(op));
  return op;
}

inline auto nonDebugUsers(mlir::Value value) {
  return llvm::make_filter_range(value.getUsers(), isNotDebugOp);
}

inline auto nonDebugUsers(mlir::Operation *op) {
  return llvm::make_filter_range(op->getUsers(), isNotDebugOp);
}

inline bool hasOneNonDebugUse(mlir::Value value) {
  unsigned uses = 0;
  for (mlir::Operation *user : value.getUsers())
    if (!isDebugOp(user) && ++uses > 1)
      return false;
  return uses == 1;
}

inline bool hasOneNonDebugUse(mlir::Operation *op) {
  unsigned uses = 0;
  for (mlir::Operation *user : op->getUsers())
    if (!isDebugOp(user) && ++uses > 1)
      return false;
  return uses == 1;
}

inline bool hasNoNonDebugUses(mlir::Operation *op) {
  return llvm::all_of(op->getUsers(), isDebugOp);
}

inline bool hasNoNonDebugUses(mlir::Value value) {
  return llvm::all_of(value.getUsers(), isDebugOp);
}

inline bool hasNonDebugUses(mlir::Value value) {
  return !hasNoNonDebugUses(value);
}

inline bool hasNonDebugUses(mlir::Operation *op) {
  return !hasNoNonDebugUses(op);
}

/// `mlir::isMemoryEffectFree` with the debug ops nested in `op` skipped:
/// they go with it.
inline bool isMemoryEffectFreeIgnoringDebug(mlir::Operation *op) {
  if (auto memInterface = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
    if (!memInterface.hasNoEffect())
      return false;
    if (!op->hasTrait<mlir::OpTrait::HasRecursiveMemoryEffects>())
      return true;
  } else if (!op->hasTrait<mlir::OpTrait::HasRecursiveMemoryEffects>()) {
    return false;
  }
  for (mlir::Region &region : op->getRegions())
    for (mlir::Operation &nested : region.getOps())
      if (!isDebugOp(&nested) && !isMemoryEffectFreeIgnoringDebug(&nested))
        return false;
  return true;
}

/// `mlir::wouldOpBeTriviallyDead` with the debug ops nested in `op` skipped:
/// a debug op declares no memory effects, so MLIR counts it as one with
/// unknown effects, and a region op that holds one would never be dead.
inline bool wouldOpBeTriviallyDeadIgnoringDebug(mlir::Operation *op) {
  if (op->getNumRegions() == 0 ||
      !op->hasTrait<mlir::OpTrait::HasRecursiveMemoryEffects>())
    return mlir::wouldOpBeTriviallyDead(op);
  if (auto memInterface = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op))
    if (!memInterface.hasNoEffect())
      return mlir::wouldOpBeTriviallyDead(op);
  // As MLIR does for nested ops, only their effects count: a nested
  // terminator is no reason to keep `op`.
  for (mlir::Region &region : op->getRegions())
    for (mlir::Block &block : region)
      for (mlir::Operation &nested : block) {
        if (isDebugOp(&nested))
          continue;
        if (nested.hasTrait<mlir::OpTrait::IsTerminator>()
                ? !isMemoryEffectFreeIgnoringDebug(&nested)
                : !wouldOpBeTriviallyDeadIgnoringDebug(&nested))
          return false;
      }
  return true;
}

/// `mlir::isOpTriviallyDead` with debug ops skipped: `op` has no effects
/// that keep it, debug ops nested in it aside, and no user but debug ops.
inline bool isTriviallyDeadIgnoringDebug(mlir::Operation *op) {
  return hasNoNonDebugUses(op) && wouldOpBeTriviallyDeadIgnoringDebug(op);
}

/// A poison value of `type` at the start of the region of the function, or
/// other isolated op, that holds `op`, one for each type, never `excluded`
/// (the op being released). Outside an isolated op it goes just before `op`.
inline mlir::Value poisonAtEntry(mlir::Operation *op, mlir::Type type,
                                 mlir::Operation *excluded = nullptr) {
  mlir::Operation *isolated =
      op->getParentWithTrait<mlir::OpTrait::IsIsolatedFromAbove>();
  if (!isolated) {
    mlir::OpBuilder builder(op);
    return cir::ConstantOp::create(builder, op->getLoc(),
                                   cir::PoisonAttr::get(type));
  }
  mlir::Operation *child = op;
  while (child->getParentOp() != isolated)
    child = child->getParentOp();
  mlir::Block &entry = child->getParentRegion()->front();
  for (mlir::Operation &leading : entry) {
    auto constant = mlir::dyn_cast<cir::ConstantOp>(leading);
    if (!constant || !mlir::isa<cir::PoisonAttr>(constant.getValue()))
      break;
    if (constant.getType() == type && constant.getOperation() != excluded)
      return constant;
  }
  mlir::OpBuilder builder = mlir::OpBuilder::atBlockBegin(&entry);
  return cir::ConstantOp::create(builder, op->getLoc(),
                                 cir::PoisonAttr::get(type));
}

/// A constant equal to `constant` at the start of the region of the
/// function, or other isolated op, that holds `user`, reusing one there.
/// Outside an isolated op it goes just before `user`.
inline mlir::Value constantAtEntry(mlir::Operation *user,
                                   cir::ConstantOp constant) {
  mlir::TypedAttr value = constant.getValue();
  mlir::Operation *isolated =
      user->getParentWithTrait<mlir::OpTrait::IsIsolatedFromAbove>();
  if (!isolated) {
    mlir::OpBuilder builder(user);
    return cir::ConstantOp::create(builder, constant.getLoc(), value);
  }
  mlir::Operation *child = user;
  while (child->getParentOp() != isolated)
    child = child->getParentOp();
  mlir::Block &entry = child->getParentRegion()->front();
  for (mlir::Operation &leading : entry) {
    auto other = mlir::dyn_cast<cir::ConstantOp>(leading);
    if (!other)
      break;
    if (other != constant && other.getValue() == value)
      return other;
  }
  mlir::OpBuilder builder = mlir::OpBuilder::atBlockBegin(&entry);
  return cir::ConstantOp::create(builder, constant.getLoc(), value);
}

/// Lets `op` go while debug ops still use its results: a debug value takes
/// an equal constant when `op` is a constant (not poison or undef), as LLVM
/// keeps a constant in a debug record, and poison otherwise, as
/// ReleaseDebugOnlyValuesPass does; a declaration goes. The value goes at
/// the start of the function, where no check of a pass for code after an op
/// sees it. For passes on live IR; it is not a teardown hook.
inline void releaseDebugUses(mlir::Operation *op) {
  auto constant = mlir::dyn_cast<cir::ConstantOp>(op);
  if (constant &&
      mlir::isa<cir::PoisonAttr, cir::UndefAttr>(constant.getValue()))
    constant = {};
  for (mlir::Value result : op->getResults()) {
    for (mlir::OpOperand &use : llvm::make_early_inc_range(result.getUses())) {
      mlir::Operation *user = use.getOwner();
      if (mlir::isa<cir::DebugDeclareOp>(user)) {
        user->erase();
      } else if (auto debugValue = mlir::dyn_cast<cir::DebugValueOp>(user)) {
        debugValue.getValueMutable().assign(
            constant ? constantAtEntry(debugValue, constant)
                     : poisonAtEntry(debugValue, result.getType(), op));
      }
    }
  }
}

inline void eraseWithDebugUses(mlir::Operation *op) {
  releaseDebugUses(op);
  op->erase();
}

/// The file/line/column location an annotation names as its place: `loc`
/// read through every fused location (its first), call-site location (the
/// callee, the annotation's own place after the CIR inliner), name location
/// and opaque location, which key-instruction atoms, lexical scopes and
/// recorded subprograms wrap around it. Null when there is none.
inline mlir::FileLineColLoc annotationPlace(mlir::Location loc) {
  while (true) {
    if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
      if (fused.getLocations().empty())
        return {};
      loc = fused.getLocations()[0];
    } else if (auto callSite = mlir::dyn_cast<mlir::CallSiteLoc>(loc)) {
      loc = callSite.getCallee();
    } else if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc)) {
      loc = name.getChildLoc();
    } else if (auto opaque = mlir::dyn_cast<mlir::OpaqueLoc>(loc)) {
      loc = opaque.getFallbackLocation();
    } else {
      break;
    }
  }
  return mlir::dyn_cast<mlir::FileLineColLoc>(loc);
}

} // namespace cir

#endif // CLANG_CIR_DIALECT_IR_CIRDEBUGUSES_H
