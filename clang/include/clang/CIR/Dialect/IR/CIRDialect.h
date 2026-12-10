//===- CIRDialect.h - CIR dialect -------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the CIR dialect.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRDIALECT_H
#define CLANG_CIR_DIALECT_IR_CIRDIALECT_H

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Dialect.h"
#include "mlir/IR/OpDefinition.h"
#include "mlir/Interfaces/CallInterfaces.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/FunctionInterfaces.h"
#include "mlir/Interfaces/InferTypeOpInterface.h"
#include "mlir/Interfaces/LoopLikeInterface.h"
#include "mlir/Interfaces/MemorySlotInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIROpsDialect.h.inc"
#include "clang/CIR/Dialect/IR/CIROpsEnums.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "clang/CIR/MissingFeatures.h"

using BuilderCallbackRef =
    llvm::function_ref<void(mlir::OpBuilder &, mlir::Location)>;
using BuilderOpStateCallbackRef = llvm::function_ref<void(
    mlir::OpBuilder &, mlir::Location, mlir::OperationState &)>;

namespace cir {
void buildTerminatedBody(mlir::OpBuilder &builder, mlir::Location loc);

/// Drop what this thread remembers about `module`'s functions, for call
/// verification; the lowering does so around each module it lowers.
void forgetModuleFuncSymbolCache(mlir::Operation *module);
/// The end of a call's own operands (callee, arguments and hidden operands).
/// A `cir.try_call` keeps the values it passes to its destinations after
/// them; for any other call this is the number of operands.
unsigned getCallOperandsEnd(mlir::Operation *call);
/// Add to `state`, a `cir.try_call` being built after its call operands, the
/// values it passes to its normal and unwind destinations.
void addTryCallDestOperands(mlir::Builder &builder, mlir::OperationState &state,
                            mlir::ValueRange normalDestOperands,
                            mlir::ValueRange unwindDestOperands);

/// -fclangir-classic-loop-layout. On a loop op: classic CodeGen stages the
/// condition's exit through a block laid out right after the condition
/// ("for.cond.cleanup", "while.exit"). FlattenCFG moves the attribute to the
/// condition's `cir.brcond` and then lays the exit out there.
inline constexpr llvm::StringLiteral ClassicExitAfterCondAttrName =
    "cir.classic_exit_after_cond";
/// -fclangir-classic-loop-layout. On a `cir.do`: lay the body out before the
/// condition, as classic CodeGen does ("do.body" before "do.cond").
inline constexpr llvm::StringLiteral ClassicBodyFirstAttrName =
    "cir.classic_body_first";
/// -fclangir-classic-tail-merge. On the module: tail merging only folds
/// copies of one source construct (the per-exit cleanup copies CIRGen emits),
/// not distinct statements that happen to compute the same thing.
inline constexpr llvm::StringLiteral ClassicTailMergeAttrName =
    "cir.classic_tail_merge";
/// -fclangir-classic-branches. On the module: FlattenCFG folds a logical not
/// feeding a `cir.brcond` into the branch by swapping its destinations.
inline constexpr llvm::StringLiteral ClassicBranchesAttrName =
    "cir.classic_branches";
/// -fclangir-classic-returns. On the module: FlattenCFG gives a function with
/// several `cir.return`s one return block at the end, and lays terminate
/// landing pads out last.
inline constexpr llvm::StringLiteral ClassicReturnsAttrName =
    "cir.classic_returns";
/// -fclangir-classic-cleanups. On the module: scope exits share one cleanup
/// block per scope that dispatches on a destination index, as classic
/// CodeGen's EmitBranchThroughCleanup does.
inline constexpr llvm::StringLiteral ClassicCleanupsAttrName =
    "cir.classic_cleanups";
/// -fclangir-classic-cleanups. On an alloca, set before allocas are hoisted:
/// ids of the regions enclosing it, innermost first, ending with 0 for the
/// function body.
inline constexpr llvm::StringLiteral ClassicScopePathAttrName =
    "cir.classic_scope_path";
/// -fclangir-classic-alloca-order. On the module: the entry block lists its
/// allocas in classic CodeGen's order (the return slot, then every variable
/// in program order) once HoistAllocas has hoisted them.
inline constexpr llvm::StringLiteral ClassicAllocaOrderAttrName =
    "cir.classic_alloca_order";
/// Whether `op` holds control flow that the region-branch interfaces do not
/// describe: a `cir.break` or `cir.continue` with no region successor (nested
/// in an op other than the loop or switch it leaves; see `cir::BreakOp`), a
/// `cir.goto`, a `cir.label`, or a `cir.switch` with a case that is not a
/// direct child of the switch, or with other ops beside its cases, which a
/// dispatch enters in the middle of a region. An analysis that follows only
/// the interfaces must give up on such an op, or treat it conservatively.
bool hasUnmodeledControlFlow(mlir::Operation *op);

/// The rules that `cir-sroa` adds to MLIR's SROA. Off unless a
/// `SROARulesScope` on this thread turns them on.
struct SROARules {
  /// Keep whole a local with a `cir.copy` whose other side is neither a local
  /// that splits too nor memory an argument reaches, so that no copy becomes
  /// a member-by-member write-back.
  bool refuseUnsplitCopies = false;
  /// Keep whole a local that no member access reaches and that a `cir.copy`
  /// uses, unless argument data reaches it: a member store of a value an
  /// argument reaches, or a copy from memory an argument reaches, in it or in
  /// a local that a chain of copies joins to it.
  bool wholeCopySlices = false;
};
/// The rules of the SROA that runs on this thread.
const SROARules &activeSROARules();
/// Whether an argument of its function reaches `value`: the argument itself,
/// or a value that member, base-class, cast, stride and pointer-load steps
/// derive from it, at most 16 steps from it. A load from a local's slot ends
/// the walk, so a parameter still held in its own slot is not seen. mem2reg
/// keeps a pointer parameter's slot when the loaded pointer feeds a
/// `cir.copy`, so a copy through such a parameter does not count.
bool isArgumentMemory(mlir::Value value);
/// Sets the rules of the SROA that runs on this thread while it lives.
class SROARulesScope {
public:
  explicit SROARulesScope(const SROARules &rules);
  ~SROARulesScope();
  SROARulesScope(const SROARulesScope &) = delete;
  SROARulesScope &operator=(const SROARulesScope &) = delete;

private:
  SROARules saved;
};

} // namespace cir

// TableGen'erated files for MLIR dialects require that a macro be defined when
// they are included.  GET_OP_CLASSES tells the file to define the classes for
// the operations of that dialect.
#define GET_OP_CLASSES
#include "clang/CIR/Dialect/IR/CIROps.h.inc"

#endif // CLANG_CIR_DIALECT_IR_CIRDIALECT_H
