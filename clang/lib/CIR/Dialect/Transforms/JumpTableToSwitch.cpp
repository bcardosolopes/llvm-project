//===- JumpTableToSwitch.cpp - JumpTableToSwitch on structured ClangIR ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// cir-jump-table-to-switch does on structured ClangIR what LLVM's
// JumpTableToSwitch does in the pre-link function simplification pipeline
// (-enable-jump-table-to-switch, which some Android builds pass). A call
// through a function pointer loaded from a small constant table, as libc++'s
// std::variant visitation emits (`__fdiagonal[__index](...)`), becomes a
// `cir.switch` on the index whose cases call each table entry directly, so the
// inliner can inline them. The rules are LLVM's:
//
// - the call is an indirect, non-musttail `cir.call` that does not unwind to a
//   handler or cleanup of the function (LLVM handles calls, not invokes);
// - its callee is a simple (non-volatile, non-atomic) load of an element of a
//   table at one variable index and no constant offset;
// - the table is a constant global with a definitive initializer, at most
//   `size-threshold` entries, the whole global;
// - every entry is a function defined in the module (not an alias), of the
//   call's type, of at most `function-size-threshold` operations;
// - an index outside the table has no case and reaches `cir.unreachable`, as
//   loading past the table is undefined.
//
// ClangIR copies a constant local, such as libc++'s `constexpr auto
// __fdiagonal`, from its constant global into the local before it reads it,
// as classic codegen does with a memcpy that LLVM's InstCombine later sees
// through. The pass reads the global for a `const` local that one `cir.copy`
// from that global writes before the load, and that nothing else writes.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/IR/CIROpsEnums.h"
#include "clang/CIR/Dialect/Passes.h"

#include "mlir/IR/Dominance.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"

#include "llvm/ADT/SmallVector.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRJUMPTABLETOSWITCH
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// A table call the pass expands: the index and the functions in order.
struct JumpTable {
  Value index;
  SmallVector<cir::FuncOp, 10> funcs;
};

/// The number of operations in `func`'s body, as LLVM counts a function's
/// instructions.
unsigned operationCount(cir::FuncOp func) {
  unsigned count = 0;
  func.getBody().walk([&](Operation *) { ++count; });
  return count;
}

/// Whether `call` may unwind to a handler or a cleanup of its function: a
/// call LLVM would emit as an invoke, which JumpTableToSwitch leaves alone.
bool mayUnwindLocally(cir::CallOp call) {
  if (call.getNothrow())
    return false;
  if (!call.getCleanup().empty())
    return true;
  for (Operation *op = call->getParentOp(); op && !isa<cir::FuncOp>(op);
       op = op->getParentOp())
    if (isa<cir::TryOp, cir::CleanupScopeOp>(op))
      return true;
  return false;
}

class CIRJumpTableToSwitchPass
    : public impl::CIRJumpTableToSwitchBase<CIRJumpTableToSwitchPass> {
public:
  using CIRJumpTableToSwitchBase::CIRJumpTableToSwitchBase;
  void runOnOperation() override;

private:
  std::optional<JumpTable> parse(cir::CallOp call, DominanceInfo &dom);
  Value globalBehindCopy(cir::AllocaOp alloca, Operation *load,
                         DominanceInfo &dom);
  void expand(cir::CallOp call, const JumpTable &table);

  std::optional<DataLayout> layout;
};

/// Whether every user of `ptr` (a local or a pointer into it) only reads it,
/// apart from `copy`, which writes it whole.
bool onlyRead(Value ptr, cir::CopyOp copy) {
  for (Operation *user : ptr.getUsers()) { // debug-uses: skipped below
    if (isa<cir::DebugDeclareOp, cir::DebugValueOp>(user))
      continue;
    if (user == copy.getOperation())
      continue;
    if (auto load = dyn_cast<cir::LoadOp>(user)) {
      if (load.getIsVolatile())
        return false;
      continue;
    }
    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    if (auto other = dyn_cast<cir::CopyOp>(user)) {
      // A copy out of the local reads it.
      if (other.getDst() == ptr || other.getIsVolatile())
        return false;
      continue;
    }
    if (isa<cir::GetMemberOp, cir::GetElementOp>(user)) {
      if (!onlyRead(user->getResult(0), copy))
        return false;
      continue;
    }
    return false;
  }
  return true;
}

/// The constant global that one `cir.copy` copies whole into `alloca`, a
/// `const` local nothing else writes, before `load` reads it; null if none.
Value CIRJumpTableToSwitchPass::globalBehindCopy(cir::AllocaOp alloca,
                                                 Operation *load,
                                                 DominanceInfo &dom) {
  if (!alloca.getConstant() || alloca.getDynAllocSize())
    return {};
  cir::CopyOp copy;
  for (Operation *user : alloca->getUsers()) // debug-uses: copies only
    if (auto c = dyn_cast<cir::CopyOp>(user); c && c.getDst() == alloca) {
      if (copy)
        return {};
      copy = c;
    }
  if (!copy || copy.getIsVolatile() ||
      !dom.properlyDominates(copy.getOperation(), load))
    return {};
  auto global = copy.getSrc().getDefiningOp<cir::GetGlobalOp>();
  if (!global || global.getType() != alloca.getType())
    return {};
  if (!onlyRead(alloca.getResult(), copy))
    return {};
  return global.getResult();
}

std::optional<JumpTable> CIRJumpTableToSwitchPass::parse(cir::CallOp call,
                                                         DominanceInfo &dom) {
  if (!call.isIndirect() || call.getMustTail() || mayUnwindLocally(call))
    return std::nullopt;
  // The static chain and pointer-authentication operands have no direct form.
  if (call.getArgOperands().size() + 1 != call.getArgs().size())
    return std::nullopt;
  auto load = call.getIndirectCall().getDefiningOp<cir::LoadOp>();
  if (!load || load.getIsVolatile() || load.getMemOrder())
    return std::nullopt;
  auto element = load.getAddr().getDefiningOp<cir::GetElementOp>();
  if (!element)
    return std::nullopt;
  auto fnPtrType = dyn_cast<cir::PointerType>(load.getType());
  auto fnType =
      fnPtrType ? dyn_cast<cir::FuncType>(fnPtrType.getPointee()) : nullptr;
  if (!fnType)
    return std::nullopt;

  // Walk from the array to its global through members. An array at a nonzero
  // offset is smaller than its global, which the size test below refuses.
  SmallVector<unsigned, 4> members;
  Value base = element.getBase();
  while (auto member = base.getDefiningOp<cir::GetMemberOp>()) {
    members.push_back(member.getIndex());
    base = member.getAddr();
  }
  std::reverse(members.begin(), members.end());
  bool throughCopy = false;
  if (auto alloca = base.getDefiningOp<cir::AllocaOp>()) {
    base = globalBehindCopy(alloca, load, dom);
    if (!base)
      return std::nullopt;
    throughCopy = true;
  }
  auto getGlobal = base.getDefiningOp<cir::GetGlobalOp>();
  if (!getGlobal || getGlobal.getTls())
    return std::nullopt;
  auto global = dyn_cast_or_null<cir::GlobalOp>(
      SymbolTable::lookupNearestSymbolFrom(call, getGlobal.getNameAttr()));
  if (!global || !global.getConstant() || global.isDeclaration() ||
      cir::isInterposableLinkage(global.getLinkage()))
    return std::nullopt;
  std::optional<Attribute> init = global.getInitialValue();
  if (!init)
    return std::nullopt;

  // The table is the whole global: LLVM divides the global's size by the
  // stride.
  auto arrayPtr = cast<cir::PointerType>(element.getBase().getType());
  auto array = cast<cir::ArrayType>(arrayPtr.getPointee());
  if (layout->getTypeSize(global.getSymType()) != layout->getTypeSize(array))
    return std::nullopt;
  uint64_t n = array.getSize();
  if (n == 0 || n > sizeThreshold)
    return std::nullopt;

  Attribute value = *init;
  for (unsigned index : members) {
    // Through a union only its active member is known.
    if (auto unionAttr = dyn_cast<cir::ConstUnionAttr>(value)) {
      if (unionAttr.getMember() != index)
        return std::nullopt;
      value = unionAttr.getValue();
      continue;
    }
    auto record = dyn_cast<cir::ConstRecordAttr>(value);
    if (!record || index >= record.getMembers().size())
      return std::nullopt;
    value = record.getMembers()[index];
  }
  auto elements = dyn_cast<cir::ConstArrayAttr>(value);
  if (!elements || elements.getTrailingZerosNum())
    return std::nullopt;
  auto entries = dyn_cast<ArrayAttr>(elements.getElts());
  if (!entries || entries.size() != n)
    return std::nullopt;

  JumpTable table;
  table.index = element.getIndex();
  for (Attribute entry : entries) {
    auto view = dyn_cast<cir::GlobalViewAttr>(entry);
    if (!view || (view.getIndices() && !view.getIndices().empty()))
      return std::nullopt;
    auto func = dyn_cast_or_null<cir::FuncOp>(
        SymbolTable::lookupNearestSymbolFrom(call, view.getSymbol()));
    if (!func || func.getAliasee() || func.isDeclaration() ||
        func.getFunctionType() != fnType ||
        operationCount(func) > functionSizeThreshold)
      return std::nullopt;
    table.funcs.push_back(func);
  }
  if (throughCopy)
    ++numThroughCopy;
  return table;
}

void CIRJumpTableToSwitchPass::expand(cir::CallOp call,
                                      const JumpTable &table) {
  cir::CIRBaseBuilderTy builder(*call->getContext());
  builder.setInsertionPoint(call);
  Location loc = call.getLoc();
  Value result;
  Value slot;
  if (call->getNumResults() == 1 && call.getResult()) {
    result = call.getResult();
    // The local goes at the start of the region of the nearest allocation
    // scope that holds the call: an if's else region, a ternary's false
    // region or a handler is not its op's first region.
    Region *region = call->getParentRegion();
    while (
        !region->getParentOp()->hasTrait<OpTrait::AutomaticAllocationScope>())
      region = region->getParentOp()->getParentRegion();
    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(&region->front());
    uint64_t align = layout->getTypeABIAlignment(result.getType());
    slot = cir::AllocaOp::create(
        builder, loc, cir::PointerType::get(result.getType()), result.getType(),
        "jump.table.result", builder.getI64IntegerAttr(align));
  }

  auto indexType = cast<cir::IntType>(table.index.getType());
  cir::SwitchOp::create(
      builder, loc, table.index,
      [&](OpBuilder &, Location switchLoc, OperationState &) {
        Block *switchBlock = builder.getBlock();
        for (auto [i, f] : llvm::enumerate(table.funcs)) {
          cir::FuncOp func = f;
          OpBuilder::InsertPoint insertPoint;
          cir::CaseOp::create(
              builder, switchLoc,
              builder.getArrayAttr({cir::IntAttr::get(indexType, i)}),
              cir::CaseOpKind::Equal, insertPoint);
          builder.restoreInsertionPoint(insertPoint);
          auto direct = cast<cir::CallOp>(builder.clone(*call));
          direct->eraseOperand(0);
          direct.setCalleeAttr(FlatSymbolRefAttr::get(func.getSymNameAttr()));
          if (slot)
            builder.createStore(switchLoc, direct.getResult(), slot);
          builder.createBreak(switchLoc);
          builder.setInsertionPointToEnd(switchBlock);
        }
        OpBuilder::InsertPoint insertPoint;
        cir::CaseOp::create(builder, switchLoc, builder.getArrayAttr({}),
                            cir::CaseOpKind::Default, insertPoint);
        builder.restoreInsertionPoint(insertPoint);
        cir::UnreachableOp::create(builder, switchLoc);
        builder.setInsertionPointToEnd(switchBlock);
        builder.createYield(switchLoc);
      });
  if (slot) {
    Value value = builder.createLoad(loc, slot);
    result.replaceAllUsesWith(value);
  }
  if (remarks)
    call.emitRemark() << "expanded indirect call into a switch over "
                      << table.funcs.size() << " functions";
  call.erase();
  ++numSwitches;
}

void CIRJumpTableToSwitchPass::runOnOperation() {
  cir::FuncOp func = getOperation();
  if (func.isDeclaration())
    return markAllAnalysesPreserved();
  layout.emplace(func->getParentOfType<ModuleOp>());
  DominanceInfo &dom = getAnalysis<DominanceInfo>();
  SmallVector<std::pair<cir::CallOp, JumpTable>> found;
  func.getBody().walk([&](cir::CallOp call) {
    if (std::optional<JumpTable> table = parse(call, dom))
      found.push_back({call, std::move(*table)});
  });
  if (found.empty())
    return markAllAnalysesPreserved();
  for (auto &[call, table] : found)
    expand(call, table);
}

} // namespace

std::unique_ptr<Pass> mlir::createCIRJumpTableToSwitchPass() {
  return std::make_unique<CIRJumpTableToSwitchPass>();
}
