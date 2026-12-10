//===- UnmodeledControlFlow.h - Unmodeled control flow ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Which functions a pass that reads the region structure must leave alone.
//
// In C++ a case label can sit inside a compound statement of an earlier case,
// as in Duff's device. CIRGen then places that `cir.case` below the top level
// of its `cir.switch`, inside another region (a `cir.scope`, a `cir.if`, a
// loop body), and the switch enters it past the ops before it in the
// enclosing blocks. A pass that takes block order to mean "A runs before B on
// every path" is wrong in such a function: a read after a store in block
// order can run without the store. A goto, a label, an indirect branch, an
// asm goto, a block address, a coroutine await and a setjmp break the same
// assumption.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_UNMODELEDCONTROLFLOW_H
#define CLANG_CIR_DIALECT_TRANSFORMS_UNMODELEDCONTROLFLOW_H

#include "mlir/IR/Operation.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"

namespace cir {

/// Whether `switchOp` is flat: its body is one block of `cir.case` ops ended
/// by a `cir.yield`, so the switch enters exactly one case, or none, and each
/// case falls through into the next. A debug op (-g) between the cases
/// changes no control flow, so the answer is the same with and without -g.
inline bool isFlatSwitch(cir::SwitchOp switchOp) {
  mlir::Region &body = switchOp.getBody();
  if (!body.hasOneBlock())
    return false;
  mlir::Block &block = body.front();
  for (mlir::Operation &op : block.without_terminator())
    if (!mlir::isa<cir::CaseOp>(op) && !cir::isDebugOp(&op))
      return false;
  return mlir::isa<cir::YieldOp>(block.getTerminator());
}

/// Whether `call` can return twice, as `setjmp` does. CIRGen puts
/// `returns_twice` on a call to a builtin or a declaration with the
/// attribute. Under -fno-builtin it puts it only on the callee when the
/// name is one of these (CIRGenCall.cpp), so the direct callee's name is
/// checked too, without a symbol lookup.
inline bool callReturnsTwice(cir::CallOp call) {
  auto extra = call->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  if (extra && extra.getElements().contains("returns_twice"))
    return true;
  mlir::FlatSymbolRefAttr callee = call.getCalleeAttr();
  return callee && llvm::is_contained({"_setjmpex", "setjmp", "_setjmp",
                                       "vfork", "sigsetjmp", "__sigsetjmp",
                                       "savectx", "getcontext"},
                                      callee.getValue());
}

/// The first op of `func` with control flow that the region structure does
/// not describe, null if there is none: a goto, a label, an indirect branch,
/// an asm goto, a block address, a `cir.await`, a `cir.eh.setjmp`, or a
/// switch that is not flat, such as one with a case nested in another case's
/// statement (see the file comment).
inline mlir::Operation *findUnmodeledControlFlow(cir::FuncOp func) {
  mlir::Operation *found = nullptr;
  func.walk([&](mlir::Operation *op) {
    bool unmodeled = false;
    if (mlir::isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp,
                  cir::InlineAsmGotoOp, cir::BlockAddressOp, cir::AwaitOp,
                  cir::EhSetjmpOp>(op)) {
      unmodeled = true;
    } else if (auto caseOp = mlir::dyn_cast<cir::CaseOp>(op)) {
      auto switchOp =
          mlir::dyn_cast_if_present<cir::SwitchOp>(caseOp->getParentOp());
      unmodeled = !switchOp || !isFlatSwitch(switchOp);
    } else if (auto switchOp = mlir::dyn_cast<cir::SwitchOp>(op)) {
      unmodeled = !isFlatSwitch(switchOp);
    }
    if (!unmodeled)
      return mlir::WalkResult::advance();
    found = op;
    return mlir::WalkResult::interrupt();
  });
  return found;
}

/// findUnmodeledControlFlow, or else the first call that returns twice. A
/// pass that reasons about which ops run after which (a last use, a copy
/// that can become a move, a destructor of a moved-from object) must also
/// leave such a function alone: `longjmp` returns into the `setjmp` call
/// again, so an op after another in block order can run before it. GVN and
/// mem2reg only reuse values the program already computed. They follow the
/// C rule that a local changed between `setjmp` and `longjmp` has an
/// indeterminate value, as LLVM's passes do, and use
/// findUnmodeledControlFlow.
inline mlir::Operation *
findUnmodeledControlFlowOrReturnsTwice(cir::FuncOp func) {
  if (mlir::Operation *found = findUnmodeledControlFlow(func))
    return found;
  mlir::Operation *found = nullptr;
  func.walk([&](cir::CallOp call) {
    if (!callReturnsTwice(call))
      return mlir::WalkResult::advance();
    found = call;
    return mlir::WalkResult::interrupt();
  });
  return found;
}

/// findUnmodeledControlFlowOrReturnsTwice, kept per function, for a pass
/// that asks about many ops. An answer stays valid while the function lives
/// and its control flow does not change; ask
/// findUnmodeledControlFlowOrReturnsTwice directly about a function made and
/// erased during the pass.
class UnmodeledControlFlowCache {
public:
  /// Whether `func` has control flow the region structure does not describe.
  bool has(cir::FuncOp func) {
    auto [it, inserted] = known.try_emplace(func.getOperation(), false);
    if (inserted)
      it->second = findUnmodeledControlFlowOrReturnsTwice(func) != nullptr;
    return it->second;
  }

  /// Whether `op` is, or is in, such a function.
  bool isInside(mlir::Operation *op) {
    auto func = mlir::dyn_cast<cir::FuncOp>(op);
    if (!func)
      func = op->getParentOfType<cir::FuncOp>();
    return func && has(func);
  }

private:
  llvm::DenseMap<mlir::Operation *, bool> known;
};

} // namespace cir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_UNMODELEDCONTROLFLOW_H
