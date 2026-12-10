//===- OverwrittenVPtrStores.cpp - Erase vptr stores overwritten ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A constructor first runs its base classes' constructors, then stores its own
// class's vtable address points into the object's vtable pointers, then
// initializes its members. Each base constructor stores the base's address
// point into the same vtable pointer first, so that virtual calls made while
// the base is under construction reach the base's functions. When nothing
// reads the vtable pointer between the two stores, the first one does
// nothing.
//
// LLVM's pre-link pipeline inlines a small base constructor and its
// dead-store elimination erases the first store, and then nothing in the unit
// names the base's vtable. ClangIR's structured inliner does not inline a
// callee that touches a vtable, which keeps it from the class-hierarchy
// analyses, so the base constructor stays a call. Whatever stays names the
// base's vtable, and the vtable's available_externally copy names the base's
// destructors and type information: a whole-app step that decides exports
// from the units' references then exports all of them from the base's
// library.
//
// This pass erases, within one block:
// - a call to a constructor whose body only stores its class's address point
//   into the vtable pointer of its `this`, and
// - a store of a vtable address point into a vtable pointer,
// when a later store into the same vtable pointer follows with nothing in
// between that may read it: only address computations and operations without
// memory effects, and stores into, or such constructor calls on, a vtable
// pointer of the same object at another offset. The later store may open the
// body of a `cir.scope` or `cir.cleanup.scope` that follows, as when the class
// has members to destroy if its constructor throws. A vtable pointer is the
// address `cir.vtable.get_vptr` takes, followed through non-virtual
// base-class and derived-class addresses and bit casts to an object address
// and a constant byte offset. A constructor that then only stores its own
// address point is such a constructor for its callers in turn, so the pass
// repeats until nothing changes. The address points left without a use go too.
//
// A constructor with a VTT parameter (a class with a virtual base) is never
// such a constructor, a volatile or atomic store is kept, and so is a call
// with a cleanup region or to a definition another library may replace, or
// a `noinline` one. An `optnone` function, or one with the hooks of
// `-finstrument-functions`, is neither changed nor dropped. Debug ops read
// nothing, so the code is the same with and without `-g`.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/OverwrittenVPtrStores.h"

#include "StructuredInliner.h"

#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"

#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"

#include <optional>

#define DEBUG_TYPE "cir-overwritten-vptr-stores"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIROVERWRITTENVPTRSTORES
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

ALWAYS_ENABLED_STATISTIC(
    NumStores, "overwritten-vptr-stores: vtable pointer stores erased");
ALWAYS_ENABLED_STATISTIC(
    NumCalls, "overwritten-vptr-stores: base constructor calls erased");

namespace {

/// A vtable pointer: an object address and a constant byte offset into it.
struct Slot {
  Value object;
  int64_t offset;
  bool operator==(const Slot &other) const {
    return object == other.object && offset == other.offset;
  }
};

/// The object address `addr` starts from, through non-virtual base-class and
/// derived-class addresses and bit casts, and the byte offset into it.
Slot slotOf(Value addr) {
  int64_t offset = 0;
  while (Operation *def = addr.getDefiningOp()) {
    if (auto base = dyn_cast<cir::BaseClassAddrOp>(def)) {
      offset += base.getOffset().getSExtValue();
      addr = base.getDerivedAddr();
      continue;
    }
    if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(def)) {
      offset -= derived.getOffset().getSExtValue();
      addr = derived.getBaseAddr();
      continue;
    }
    if (auto cast = dyn_cast<cir::CastOp>(def);
        cast && cast.getKind() == cir::CastKind::bitcast) {
      addr = cast.getSrc();
      continue;
    }
    break;
  }
  return {addr, offset};
}

/// The vtable pointer `store` writes, if it writes one and neither volatile
/// nor atomic.
std::optional<Slot> vptrStoreSlot(cir::StoreOp store) {
  if (store.getIsVolatile() || store.getMemOrder())
    return std::nullopt;
  auto vptr = store.getAddr().getDefiningOp<cir::VTableGetVPtrOp>();
  if (!vptr)
    return std::nullopt;
  return slotOf(vptr.getSrc());
}

/// Whether the functions `func` holds, or holds calls of, may be changed as
/// the structured inliner may change them: not `optnone`, and without the
/// entry and exit hooks of `-finstrument-functions`, which a call keeps and
/// its erasure would lose.
bool mayChange(cir::FuncOp func) {
  if (func.getOptNone())
    return false;
  std::optional<cir::ExtraFuncAttributesAttr> extra = func.getExtraAttrs();
  return !extra ||
         llvm::none_of(extra->getElements(), [](mlir::NamedAttribute attr) {
           return attr.getName().getValue().starts_with("instrument-function");
         });
}

/// Whether `func` is a constructor whose body only stores a vtable address
/// point into the vtable pointer at offset 0 of its `this` parameter, the
/// first. On ARM's 32-bit ABI a constructor returns `this` too. Like the
/// structured inliner, it skips a `noinline` constructor, whose call LLVM's
/// pre-link pipeline keeps.
bool onlyStoresOwnVPtr(cir::FuncOp func) {
  if (!func || func.isDeclaration() || !func.isCxxConstructor() ||
      cir::isInterposableDefinition(func) || func.getAliasee() ||
      func.getInlineKind() == cir::InlineKind::NoInline || !mayChange(func))
    return false;
  Region &body = func.getBody();
  if (!body.hasOneBlock() || body.front().getNumArguments() != 1)
    return false;
  Value self = body.front().getArgument(0);
  bool stored = false;
  for (Operation &op : body.front()) {
    if (auto ret = dyn_cast<cir::ReturnOp>(op)) {
      if (ret.getNumOperands() > 1 ||
          (ret.getNumOperands() == 1 && ret.getOperand(0) != self))
        return false;
      continue;
    }
    if (cir::isDebugOp(&op))
      continue;
    if (auto store = dyn_cast<cir::StoreOp>(op)) {
      std::optional<Slot> slot = vptrStoreSlot(store);
      if (stored || !slot || slot->object != self || slot->offset != 0 ||
          !store.getValue().getDefiningOp<cir::VTableAddrPointOp>())
        return false;
      stored = true;
      continue;
    }
    if (!isa<cir::VTableAddrPointOp, cir::VTableGetVPtrOp, cir::BaseClassAddrOp,
             cir::CastOp>(op))
      return false;
  }
  return stored;
}

/// The vtable pointer `op` writes and nothing else, if it is a store into a
/// vtable pointer or a call to a constructor in `vptrOnly`; with `erasable`,
/// only one this pass may erase.
std::optional<Slot> writtenSlot(Operation *op,
                                const llvm::DenseSet<Operation *> &vptrOnly,
                                SymbolTable &symbols, bool erasable) {
  if (auto store = dyn_cast<cir::StoreOp>(op)) {
    std::optional<Slot> slot = vptrStoreSlot(store);
    if (slot && erasable &&
        !store.getValue().getDefiningOp<cir::VTableAddrPointOp>())
      return std::nullopt;
    return slot;
  }
  auto call = dyn_cast<cir::CallOp>(op);
  if (!call || !call.getCleanup().empty() ||
      (call.getNumResults() &&
       !call->use_empty()) || // debug-uses: no variable holds a ctor's result
      call.getArgOperands().size() != 1)
    return std::nullopt;
  auto callee = call.getCalleeAttr();
  if (!callee)
    return std::nullopt;
  Operation *target = symbols.lookup(callee.getValue());
  if (!target || !vptrOnly.contains(target))
    return std::nullopt;
  return slotOf(call.getArgOperands().front());
}

/// Whether `op` only computes an address or a vtable address point. A
/// base-class or derived-class address declares a read of its operand for
/// its null check, which compares the address and reads no memory.
bool isAddressComputation(Operation *op) {
  return isa<cir::VTableAddrPointOp, cir::VTableGetVPtrOp, cir::BaseClassAddrOp,
             cir::DerivedClassAddrOp>(op) ||
         (isa<cir::CastOp>(op) && isMemoryEffectFree(op));
}

/// Erases `op` and the address computations only it used.
void eraseWithAddresses(Operation *op) {
  llvm::SmallVector<Value> operands(op->getOperands());
  op->erase();
  while (!operands.empty()) {
    Value value = operands.pop_back_val();
    Operation *def = value.getDefiningOp();
    if (!def ||
        !value.use_empty() || // debug-uses: no variable holds these addresses
        !isAddressComputation(def))
      continue;
    operands.append(def->operand_begin(), def->operand_end());
    def->erase();
  }
}

/// Whether a store into `slot` follows `op` with nothing between that may
/// read it: scanning from `op` to the end of its block, and into the body of
/// a `cir.scope` or `cir.cleanup.scope` met on the way, whose cleanup runs
/// only after the body (or on an unwind, which nothing allowed here causes).
bool overwrittenAfter(Operation *op, const Slot &slot,
                      const llvm::DenseSet<Operation *> &vptrOnly,
                      SymbolTable &symbols) {
  for (Operation *next = op; next;
       next = next->getNextNode()) { // debug-ops: skipped below
    if (std::optional<Slot> other =
            writtenSlot(next, vptrOnly, symbols, /*erasable=*/false)) {
      if (*other == slot)
        return true;
      // Another vtable pointer of the same object: a write that leaves
      // this one alone.
      if (other->object == slot.object)
        continue;
      return false;
    }
    Region *body = nullptr;
    if (auto scope = dyn_cast<cir::ScopeOp>(next))
      body = &scope.getScopeRegion();
    else if (auto scope = dyn_cast<cir::CleanupScopeOp>(next))
      body = &scope.getBody();
    if (body)
      return !body->empty() &&         // debug-ops: a region without blocks
             !body->front().empty() && // debug-ops: the scan skips them
             overwrittenAfter(&body->front().front(), slot, vptrOnly, symbols);
    if (next->getNumRegions() ||
        !(isAddressComputation(next) || isMemoryEffectFree(next) ||
          cir::isDebugOp(next)))
      return false;
  }
  return false;
}

/// Erases in `func` the vtable pointer stores and constructor calls a later
/// store into the same vtable pointer overwrites. Returns whether it erased
/// any.
bool eraseOverwritten(cir::FuncOp func,
                      const llvm::DenseSet<Operation *> &vptrOnly,
                      SymbolTable &symbols) {
  llvm::SmallVector<Operation *> dead;
  func.walk([&](Block *block) {
    for (Operation &op : *block)
      if (std::optional<Slot> slot =
              writtenSlot(&op, vptrOnly, symbols, /*erasable=*/true);
          slot && op.getNextNode() &&        // debug-ops: the scan skips them
          overwrittenAfter(op.getNextNode(), // debug-ops: the scan skips them
                           *slot, vptrOnly, symbols))
        dead.push_back(&op);
  });
  for (Operation *op : dead) {
    if (isa<cir::CallOp>(op))
      ++NumCalls;
    else
      ++NumStores;
    eraseWithAddresses(op);
  }
  return !dead.empty();
}

struct CIROverwrittenVPtrStoresPass
    : public impl::CIROverwrittenVPtrStoresBase<CIROverwrittenVPtrStoresPass> {
  using CIROverwrittenVPtrStoresBase::CIROverwrittenVPtrStoresBase;

  void runOnOperation() override {
    ModuleOp module = getOperation();
    SymbolTable symbols(module);
    llvm::SmallVector<cir::FuncOp> funcs(module.getOps<cir::FuncOp>());
    // A constructor left only storing its own address point is one its
    // callers may drop in turn.
    for (bool changed = true; changed;) {
      changed = false;
      llvm::DenseSet<Operation *> vptrOnly;
      for (cir::FuncOp func : funcs)
        if (onlyStoresOwnVPtr(func))
          vptrOnly.insert(func);
      for (cir::FuncOp func : funcs)
        if (!func.isDeclaration() && mayChange(func))
          changed |= eraseOverwritten(func, vptrOnly, symbols);
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIROverwrittenVPtrStoresPass() {
  return std::make_unique<CIROverwrittenVPtrStoresPass>();
}
