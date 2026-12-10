//===- MoveSemanticsUtils.h - shared move-semantics reasoning ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Helpers shared by the two move-semantics passes, cir-move-opt (copy->move)
// and cir-dead-moved-from-dtor. They are the vocabulary both passes reason in:
// where an operation effectively executes in structured CIR, which special
// member a call targets, and which storage a pointer ultimately refers to.
//
// Nothing here decides policy -- each pass keeps its own gates. See MoveOpt.h
// and DeadMovedFromDtor.h for the arguments those gates rest on.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_MOVESEMANTICSUTILS_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_MOVESEMANTICSUTILS_H

#include "mlir/IR/Operation.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/IR/Value.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/SmallPtrSet.h"

#include <optional>

namespace mlir {
class DominanceInfo;
} // namespace mlir

namespace cir {

/// Walk up the parent chain to the ancestor of `op` that is a direct child of
/// `targetBlock`, or null if there is none. In structured CIR an operation
/// nested in a cir.scope/cir.if/cir.loop effectively executes at the position
/// of that enclosing op in the parent region, and this is how that position is
/// found.
mlir::Operation *getAncestorInBlock(mlir::Operation *op,
                                    mlir::Block *targetBlock);

/// Whether `moveOp` executes on every dynamic path that reaches `dtorOp`.
/// Stricter than plain MLIR dominance because CIR's regions are structured: a
/// move under a conditional does not dominate anything after it. When the
/// answer is no *because* the move sits in a cleanup region, and
/// `blockedByCleanupRegion` is non-null, it is set so the caller can attribute
/// the rejection to that specific reason rather than to dominance in general.
bool effectivelyDominates(mlir::Operation *moveOp, mlir::Operation *dtorOp,
                          mlir::DominanceInfo &dom,
                          bool *blockedByCleanupRegion = nullptr);

/// Whether `opA` precedes `opB` in program order, comparing them at their
/// closest common block so that nesting does not confuse the ordering.
bool effectivelyPrecedes(mlir::Operation *opA, mlir::Operation *opB);

/// Whether `op` is inside a cleanup region enclosed by `stop` -- code that only
/// runs while unwinding, and so cannot be assumed to have run on a normal path.
bool isInCleanupRegion(mlir::Operation *op, mlir::Operation *stop);

/// Under -cir-object-ops a constructor or destructor call can sit in the body
/// of a cir.obj.init or cir.obj.destroy, which stands for it in the function:
/// the operation is where the call happens for ordering, dominance and cleanup
/// regions, and it is what goes when the call does. Returns that operation, or
/// `op` itself.
mlir::Operation *objectSite(mlir::Operation *op);

/// Whether `op` is the constructor call of `init`. A cir.obj.init of kind
/// aggregate names no constructor; the calls in its body build members.
bool isObjInitCall(cir::ObjInitOp init, mlir::Operation *op);

/// Whether `use` is an operand of a cir.obj.init or cir.obj.destroy. Such an
/// operation names its object only to say what its body does; the calls in the
/// body are the uses that matter.
bool isObjectOpOperand(mlir::OpOperand &use);

/// Whether `op` is one the object operations add around a call that the
/// module also has without them: a cir.obj.init or cir.obj.destroy, or the
/// terminator of its body. Analyses leave these out of their size budgets,
/// so that a budget decides the same with and without -cir-object-ops.
bool isObjectOpOverhead(mlir::Operation *op);

/// The FuncOp a call-like op (CallOp or TryCallOp) targets, or null for an
/// indirect call or an unresolvable symbol.
cir::FuncOp getCalleeFunc(mlir::Operation *op, mlir::SymbolTable &symTable);

/// The `special_member` attribute of the callee of a call-like op, if it has
/// one. This is what identifies a call as a constructor, destructor or
/// assignment operator.
std::optional<mlir::Attribute>
getCalleeSpecialMember(mlir::Operation *op, mlir::SymbolTable &symTable);

/// Whether a call-like op targets a constructor of any kind.
bool isAnyConstructor(mlir::Operation *op, mlir::SymbolTable &symTable);

/// Whether a call-like op targets a destructor of any kind.
bool isAnyDestructor(mlir::Operation *op, mlir::SymbolTable &symTable);

/// The alloca `v` ultimately refers to, looking through the pointer-forwarding
/// ops CIRGen emits, or null if it does not resolve to one.
cir::AllocaOp findAllocaRoot(mlir::Value v);

/// Whether a use of a pointer provably does not let the pointee escape.
bool isNonEscapingPointerUse(mlir::OpOperand &use);

/// Whether every use of `v` before `moveCall` is non-escaping, following
/// forwarded pointers. `visited` breaks cycles and `depth` bounds the walk.
bool allUsesSafeBeforeMove(mlir::Value v, mlir::Operation *moveCall,
                           llvm::SmallPtrSetImpl<mlir::Value> &visited,
                           unsigned depth);

} // namespace cir

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_MOVESEMANTICSUTILS_H
