//===- DeadSlots.cpp - Erase locals that nothing reads --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A local whose memory nothing reads is dead: its stores, copies and memsets
// and its lifetime markers can go with it. The address may pass through
// casts, member and element addresses, pointer strides and base-class
// addresses, as long as every one of them only leads to such writes. Any other
// use keeps the local: a load, a copy out of it, a call, a store of the
// address itself.
//
// CallConvLowering leaves many such locals: an empty record passed by value,
// such as a tag type, is not passed at all, and its argument temporary stays
// behind with nothing using it; a parameter that nothing reads keeps the slot
// the prolog stores it into. The pass keeps volatile and atomic writes. It
// erases source variables and the slots parameters are stored into too, as
// LLVM's SROA does: a variable the slot records (`cir.debug_local`) or that
// `cir.debug.declare` declares on it gets the value of each store with a
// `cir.debug.value` after it, as mem2reg gives it, and poison after a write
// it cannot describe. Debug information decides nothing, so that the code is
// the same with and without `-g`.
//
// With `keep-source-slots`, and in a coroutine, it erases only the temporaries
// CIRGen and the lowering create: a local that may be a source variable, one a
// parameter is stored into, one copied from a local a parameter is stored into,
// and one with debug information, stays. That is for the lowering of a compile
// that describes the variables from the allocas that survive it (without
// -fclangir-debug-info-at-cirgen): there the slot is the variable's only
// record, with or without `-g`.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/DeadSlots.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/BinaryFormat/Dwarf.h"

#define DEBUG_TYPE "cir-dead-slots"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DECL_CIRDEADSLOTS
#define GEN_PASS_DEF_CIRDEADSLOTS
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

ALWAYS_ENABLED_STATISTIC(NumDeadSlots, "dead-slots: locals erased");
ALWAYS_ENABLED_STATISTIC(NumDeadSlotWrites,
                         "dead-slots: writes and lifetime markers erased");
ALWAYS_ENABLED_STATISTIC(NumDeadSourceSlots,
                         "dead-slots: source variables and parameter slots "
                         "erased");

namespace {

/// Collects in `writes` the operations that only write into, or mark the
/// lifetime of, the memory at `addr`, and in `addresses` the operations that
/// derive another address from it. Returns false if any use may read the
/// memory or let the address escape.
bool collectWritesOnly(Value addr, llvm::SetVector<Operation *> &writes,
                       llvm::SetVector<Operation *> &addresses,
                       llvm::SetVector<Operation *> &debugUses) {
  for (OpOperand &use : addr.getUses()) {
    Operation *user = use.getOwner();
    // A declaration or a value of a variable reads nothing.
    if (cir::isDebugOp(user)) {
      debugUses.insert(user);
      continue;
    }
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) {
      writes.insert(user);
      continue;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() != addr || store.getValue() == addr ||
          store.getIsVolatile() || store.getMemOrder())
        return false;
      writes.insert(user);
      continue;
    }
    if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
      if (copy.getDst() != addr || copy.getSrc() == addr ||
          copy.getIsVolatile())
        return false;
      writes.insert(user);
      continue;
    }
    if (auto memcpy = mlir::dyn_cast<cir::MemCpyOp>(user)) {
      if (memcpy.getDst() != addr || memcpy.getSrc() == addr)
        return false;
      writes.insert(user);
      continue;
    }
    if (auto memset = mlir::dyn_cast<cir::MemSetOp>(user)) {
      if (memset.getDst() != addr)
        return false;
      writes.insert(user);
      continue;
    }
    if (auto memset = mlir::dyn_cast<cir::MemSetInlineOp>(user)) {
      if (memset.getDst() != addr || memset.getIsVolatile())
        return false;
      writes.insert(user);
      continue;
    }
    Value derived;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
      if (cast.getKind() == cir::CastKind::bitcast ||
          cast.getKind() == cir::CastKind::address_space)
        derived = cast.getResult();
    } else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(user)) {
      derived = member.getResult();
    } else if (auto element = mlir::dyn_cast<cir::GetElementOp>(user)) {
      if (element.getBase() == addr)
        derived = element.getResult();
    } else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
      if (stride.getBase() == addr)
        derived = stride.getResult();
    } else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(user)) {
      derived = base.getResult();
    }
    if (!derived)
      return false;
    if (!addresses.insert(user))
      continue;
    if (!collectWritesOnly(derived, writes, addresses, debugUses))
      return false;
  }
  return true;
}

/// Whether `alloca` may be a source variable or parameter: CIRGen marks
/// declared variables and parameters `init`, named or not, and their names
/// are C or C++ identifiers not reserved to the implementation. The
/// temporaries CIRGen and the lowering create are not `init` and have no name,
/// a name with a dot (`agg.tmp0`, `ref.tmp1`) or one that starts with two
/// underscores (`__retval`).
bool maySourceVariable(cir::AllocaOp alloca) {
  llvm::StringRef name = alloca.getName();
  return alloca.getInit() ||
         (!name.empty() && !name.contains('.') && !name.starts_with("__"));
}

/// Whether `value` is a parameter of `func`, or a cast or a part of one:
/// CallConvLowering stores a coerced parameter into a temporary that the
/// debug info then describes as the parameter.
bool fromParameter(Value value, cir::FuncOp func) {
  for (unsigned depth = 0; depth < 8; ++depth) {
    if (auto arg = mlir::dyn_cast<BlockArgument>(value))
      return arg.getOwner()->isEntryBlock() &&
             arg.getOwner()->getParentOp() == func;
    Operation *def = value.getDefiningOp();
    if (!def)
      return false;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def))
      value = cast.getSrc();
    else if (auto shift = mlir::dyn_cast<cir::ShiftOp>(def))
      value = shift.getValue();
    else if (auto extract = mlir::dyn_cast<cir::ExtractMemberOp>(def))
      value = extract.getRecord();
    else
      return false;
  }
  return false;
}

/// The address `addr` is computed from, through casts and member, element,
/// stride and base-class addresses.
Value getBase(Value addr) {
  while (Operation *def = addr.getDefiningOp()) {
    if (!mlir::isa<cir::CastOp, cir::GetMemberOp, cir::GetElementOp,
                   cir::PtrStrideOp, cir::BaseClassAddrOp>(def))
      break;
    addr = def->getOperand(0);
  }
  return addr;
}

/// Whether a store into the memory at `addr`, or at an address computed from
/// it, stores a parameter of `func`.
bool receivesParameter(Value addr, cir::FuncOp func) {
  for (Operation *user : addr.getUsers()) {
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() == addr && fromParameter(store.getValue(), func))
        return true;
      continue;
    }
    if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::GetElementOp,
                  cir::PtrStrideOp, cir::BaseClassAddrOp>(user) &&
        user->getOperand(0) == addr &&
        receivesParameter(user->getResult(0), func))
      return true;
  }
  return false;
}

/// Whether `write` copies into a local from a local that a parameter is
/// stored into: CallConvLowering receives a record whose coerced type is
/// larger than the record into a temporary, and copies it from there into
/// the slot that the debug info describes as the parameter.
bool copiesParameter(Operation *write, cir::FuncOp func) {
  Value src;
  if (auto copy = mlir::dyn_cast<cir::CopyOp>(write))
    src = copy.getSrc();
  else if (auto memcpy = mlir::dyn_cast<cir::MemCpyOp>(write))
    src = memcpy.getSrc();
  else
    return false;
  auto root = getBase(src).getDefiningOp<cir::AllocaOp>();
  return root && receivesParameter(root.getResult(), func);
}

/// `addr` with its bitcasts and address-space casts looked through: the
/// address it is at offset zero of.
Value lookThroughAddressCasts(Value addr) {
  while (auto cast = addr.getDefiningOp<cir::CastOp>()) {
    if (cast.getKind() != cir::CastKind::bitcast &&
        cast.getKind() != cir::CastKind::address_space)
      break;
    addr = cast.getSrc();
  }
  return addr;
}

/// Whether `expression` selects at most a fragment of the slot, so that the
/// values stored to the slot are the variable's, as mem2reg asks.
bool isFragmentOnly(Attribute expression) {
  if (!expression)
    return true;
  auto known = mlir::dyn_cast<LLVM::DIExpressionAttr>(expression);
  return known &&
         llvm::all_of(known.getOperations(), [](LLVM::DIExpressionElemAttr op) {
           return op.getOpcode() == llvm::dwarf::DW_OP_LLVM_fragment;
         });
}

/// The full entry of the composite type `type` names by its recId alone (a
/// `rec_self` attribute), as a module imported with flat composite types
/// names every composite type outside `llvm.di_composite_types`; `type`
/// itself otherwise, or a null attribute when no module above `op` has it.
LLVM::DICompositeTypeAttr resolveCompositeType(LLVM::DICompositeTypeAttr type,
                                               Operation *op) {
  if (!type.getIsRecSelf())
    return type;
  for (auto module = op->getParentOfType<ModuleOp>(); module;
       module = module->getParentOfType<ModuleOp>())
    if (auto types = module->getAttrOfType<ArrayAttr>(
            LLVM::LLVMDialect::getDebugCompositeTypesAttrName()))
      for (auto entry : types.getAsRange<LLVM::DICompositeTypeAttr>())
        if (entry.getRecId() == type.getRecId())
          return entry;
  return {};
}

/// The size in bits of the type of `variable`, a `DILocalVariableAttr` used
/// in the function of `op`; 0 when it is not known.
uint64_t getVariableSizeInBits(Attribute variable, Operation *op) {
  auto local = mlir::dyn_cast_if_present<LLVM::DILocalVariableAttr>(variable);
  if (!local)
    return 0;
  Attribute type = local.getType();
  while (type) {
    if (auto basic = mlir::dyn_cast<LLVM::DIBasicTypeAttr>(type))
      return basic.getSizeInBits();
    if (auto composite = mlir::dyn_cast<LLVM::DICompositeTypeAttr>(type)) {
      composite = resolveCompositeType(composite, op);
      return composite ? composite.getSizeInBits() : 0;
    }
    auto derived = mlir::dyn_cast<LLVM::DIDerivedTypeAttr>(type);
    if (!derived)
      return 0;
    if (derived.getSizeInBits())
      return derived.getSizeInBits();
    type = derived.getBaseType();
  }
  return 0;
}

/// A variable a dead slot describes: its `DILocalVariableAttr`, the location
/// of its declaration, its location expression (null for none), and whether
/// the values stored to the slot are the variable's, as mem2reg asks: the
/// declaration is on the slot itself, its expression selects at most a
/// fragment, and a variable with no expression is not smaller than the slot
/// (a structured binding's first).
struct SlotVariable {
  Attribute variable;
  Location loc;
  Attribute expression;
  bool describesStoredValues;
};

/// The variables `alloca` records and the ones the debug ops among
/// `debugUses` declare on it. A value of a variable that takes the slot's
/// address, or one of its derived addresses, as its value gets poison.
llvm::SmallVector<SlotVariable>
takeSlotVariables(cir::AllocaOp alloca,
                  const llvm::SetVector<Operation *> &debugUses) {
  llvm::SmallVector<SlotVariable> variables;
  DataLayout dataLayout = DataLayout::closest(alloca);
  uint64_t slotSize = dataLayout.getTypeSizeInBits(alloca.getAllocaType());
  auto add = [&](Attribute variable, Location loc, Attribute expression,
                 bool onSlot) {
    // An empty expression is no expression.
    if (auto known =
            mlir::dyn_cast_if_present<LLVM::DIExpressionAttr>(expression);
        known && known.getOperations().empty())
      expression = {};
    // cir-declare-recorded-locals declares a recorded variable and leaves the
    // record: describe it once.
    if (llvm::any_of(variables, [&](const SlotVariable &known) {
          return known.variable == variable && known.expression == expression;
        }))
      return;
    // A variable with no expression is the stored value only when it is
    // known to be no smaller than the slot.
    bool stored = onSlot && isFragmentOnly(expression);
    if (stored && !expression) {
      uint64_t size = getVariableSizeInBits(variable, alloca);
      stored = size && size >= slotSize;
    }
    variables.push_back({variable, loc, expression, stored});
  };
  auto recorded = [&](Attribute variable, Attribute loc, Attribute expression) {
    auto location = mlir::dyn_cast_if_present<LocationAttr>(loc);
    if (variable && location)
      add(variable, location, expression, /*onSlot=*/true);
  };
  recorded(alloca->getAttr("cir.debug_local"),
           alloca->getAttr("cir.debug_local_loc"),
           alloca->getAttr("cir.debug_local_expr"));
  if (auto more = alloca->getAttrOfType<ArrayAttr>("cir.debug_more_locals"))
    for (auto entry : more.getAsRange<ArrayAttr>())
      recorded(entry[0], entry[1],
               mlir::isa<UnitAttr>(entry[2]) ? Attribute() : entry[2]);
  for (Operation *use : debugUses) {
    if (auto declare = mlir::dyn_cast<cir::DebugDeclareOp>(use)) {
      // A declaration on an address inside the slot describes no stored
      // value: the variable gets poison.
      add(declare.getVarInfo(), declare.getLoc(), declare.getLocationExprAttr(),
          /*onSlot=*/lookThroughAddressCasts(declare.getAddr()) ==
              alloca.getResult());
      declare->erase();
      continue;
    }
    auto value = mlir::cast<cir::DebugValueOp>(use);
    value->setOperand(0, cir::poisonAtEntry(value, value.getValue().getType()));
  }
  return variables;
}

/// Gives each of `variables` the value each of `writes` leaves in `alloca`,
/// with a `cir.debug.value` after the write, as mem2reg does when it promotes
/// a declared slot: the stored value when a store writes the whole slot and
/// the variable is the stored value, poison otherwise.
void describeWrites(cir::AllocaOp alloca,
                    llvm::ArrayRef<SlotVariable> variables,
                    const llvm::SetVector<Operation *> &writes) {
  if (variables.empty())
    return;
  DataLayout dataLayout = DataLayout::closest(alloca);
  Type slotType = alloca.getAllocaType();
  for (Operation *write : writes) {
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(write))
      continue;
    Value stored;
    if (auto store = mlir::dyn_cast<cir::StoreOp>(write))
      if (lookThroughAddressCasts(store.getAddr()) == alloca.getResult() &&
          mlir::isa<DataLayoutTypeInterface>(store.getValue().getType()) &&
          dataLayout.getTypeSize(store.getValue().getType()) ==
              dataLayout.getTypeSize(slotType))
        stored = store.getValue();
    OpBuilder builder(write->getContext());
    builder.setInsertionPointAfter(write);
    for (const SlotVariable &variable : variables) {
      Value value = stored && variable.describesStoredValues
                        ? stored
                        : cir::poisonAtEntry(write, slotType);
      cir::DebugValueOp::create(builder, variable.loc, value, variable.variable,
                                variable.expression);
    }
  }
}

/// Whether `func` holds a `cir.await`. Only a coroutine should, and the pass
/// treats a function that does as one even without the `coroutine` flag.
bool hasAwait(cir::FuncOp func) {
  return func.walk([](cir::AwaitOp) { return mlir::WalkResult::interrupt(); })
      .wasInterrupted();
}

struct CIRDeadSlotsPass : public impl::CIRDeadSlotsBase<CIRDeadSlotsPass> {
  using CIRDeadSlotsBase::CIRDeadSlotsBase;

  void runOnOperation() override {
    // A coroutine keeps the rule of `keep-source-slots`. Once its slots are
    // gone, a parameter's only use can be a debug value, and LLVM's CoroSplit
    // gives each argument that a debug value describes a spill to an alloca,
    // at -g only: that store keeps the argument alive, so DeadArgElim drops
    // it without -g and keeps it with -g. A function with a `cir.await`
    // counts as a coroutine whether or not it has the flag.
    bool keep = keepSourceSlots || getOperation().getCoroutine() ||
                hasAwait(getOperation());
    // Erasing a slot can leave the local it copied from with nothing reading
    // it, as when CallConvLowering copies a parameter's temporary into its
    // slot: go again while a pass erases something. Under the rule of
    // `keep-source-slots`, once, as before the option.
    while (eraseDeadSlots(keep) && !keep)
      ;
  }

  /// Erases the dead slots of the function, keeping the ones `keep` keeps
  /// (`keep-source-slots`); returns whether it erased any.
  bool eraseDeadSlots(bool keep) {
    bool erased = false;
    llvm::SmallVector<cir::AllocaOp> allocas;
    getOperation().walk(
        [&](cir::AllocaOp alloca) { allocas.push_back(alloca); });
    for (cir::AllocaOp alloca : allocas) {
      // A dynamic alloca's size operand has its own users; leave it be.
      if (alloca.getDynAllocSize())
        continue;
      bool source = maySourceVariable(alloca);
      if (keep && (alloca->hasAttr("cir.debug_local") || source))
        continue;
      llvm::SetVector<Operation *> writes, addresses, debugUses;
      if (!collectWritesOnly(alloca.getResult(), writes, addresses, debugUses))
        continue;
      bool receivesParameter = llvm::any_of(writes, [&](Operation *write) {
        auto store = mlir::dyn_cast<cir::StoreOp>(write);
        return (store && fromParameter(store.getValue(), getOperation())) ||
               copiesParameter(write, getOperation());
      });
      if (keep && (receivesParameter || !debugUses.empty()))
        continue;
      describeWrites(alloca, takeSlotVariables(alloca, debugUses), writes);
      for (Operation *write : writes)
        write->erase();
      NumDeadSlotWrites += writes.size();
      // An address is erased after every address derived from it.
      for (Operation *address : llvm::reverse(addresses))
        address->erase();
      alloca->erase();
      erased = true;
      ++NumDeadSlots;
      if (source || receivesParameter)
        ++NumDeadSourceSlots;
    }
    return erased;
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRDeadSlotsPass() {
  return std::make_unique<CIRDeadSlotsPass>();
}

std::unique_ptr<Pass> mlir::createCIRDeadSlotsPass(bool keepSourceSlots) {
  CIRDeadSlotsOptions options;
  options.keepSourceSlots = keepSourceSlots;
  return std::make_unique<CIRDeadSlotsPass>(options);
}
