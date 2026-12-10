//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements MemorySlot-related interfaces for CIR dialect
// operations.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/CommandLine.h"

using namespace mlir;

/// Conditions the deletion of the operation to the removal of all its uses.
static bool forwardToUsers(Operation *op,
                           SmallVectorImpl<OpOperand *> &newBlockingUses) {
  for (Value result : op->getResults())
    for (OpOperand &use : result.getUses())
      newBlockingUses.push_back(&use);
  return true;
}

/// Looks through bitcast chains to find the root value. If \p val is the
/// result of a chain of CastOp bitcasts, returns the ultimate source operand;
/// otherwise returns \p val unchanged.
static Value lookThroughBitcasts(Value val) {
  while (auto castOp = val.getDefiningOp<cir::CastOp>()) {
    if (castOp.getKind() != cir::CastKind::bitcast)
      break;
    val = castOp.getSrc();
  }
  return val;
}

// Off by default. With it, mem2reg also promotes a local that loads and stores
// reach through pointer bitcasts with another integer, floating-point or
// vector type of the local's size, as LLVM's mem2reg does, and a value bitcast
// takes the place of the memory: arm_neon.h's __builtin_bit_cast of a vector
// local reads it so.
static llvm::cl::opt<bool> clMem2RegBitcastAccess(
    "cir-mem2reg-bitcast-access",
    llvm::cl::desc("mem2reg promotes a local that loads and stores reach "
                   "through pointer bitcasts with another integer, "
                   "floating-point or vector type of its size"),
    llvm::cl::init(false));

/// Whether a value bitcast takes a value of `type` to and from another such
/// type of its size: an integer or floating-point type, or a vector of them,
/// whose bits fill its storage.
static bool isBitcastValueType(Type type, const DataLayout &dataLayout) {
  Type element = type;
  if (auto vector = mlir::dyn_cast<cir::VectorType>(type))
    element = vector.getElementType();
  if (!mlir::isa<cir::IntType, cir::FPTypeInterface>(element))
    return false;
  return dataLayout.getTypeSizeInBits(type) == dataLayout.getTypeSize(type) * 8;
}

/// Whether a load or a store of `type` at `address`, a chain of pointer
/// bitcasts of the slot, reads or writes the whole slot as a value that a
/// value bitcast takes to the slot's type.
static bool isBitcastAccess(const MemorySlot &slot, Value address, Type type,
                            const DataLayout &dataLayout) {
  if (!clMem2RegBitcastAccess || address == slot.ptr ||
      lookThroughBitcasts(address) != slot.ptr)
    return false;
  if (type == slot.elemType)
    return true;
  return isBitcastValueType(type, dataLayout) &&
         isBitcastValueType(slot.elemType, dataLayout) &&
         dataLayout.getTypeSizeInBits(type) ==
             dataLayout.getTypeSizeInBits(slot.elemType);
}

/// The source of `value` when `value` is a value bitcast of a value of
/// `type`, which a bitcast of `value` to `type` gives back; null otherwise.
static Value getBitcastSource(Value value, Type type) {
  auto cast = value.getDefiningOp<cir::CastOp>();
  if (cast && cast.getKind() == cir::CastKind::bitcast &&
      cast.getSrc().getType() == type)
    return cast.getSrc();
  return {};
}

/// Whether `value`, or a value bitcast of it, is stored to the slot: mem2reg
/// can then hold it as the slot's definition after the store.
static bool isStoredToSlot(Value value, const MemorySlot &slot) {
  auto storesValue = [&](Operation *user, Value stored) {
    auto store = mlir::dyn_cast<cir::StoreOp>(user);
    return store && store.getValue() == stored &&
           lookThroughBitcasts(store.getAddr()) == slot.ptr;
  };
  for (Operation *user : value.getUsers()) {
    if (storesValue(user, value))
      return true;
    auto cast = mlir::dyn_cast<cir::CastOp>(user);
    if (!cast || cast.getKind() != cir::CastKind::bitcast)
      continue;
    for (Operation *castUser : cast.getResult().getUsers())
      if (storesValue(castUser, cast.getResult()))
        return true;
  }
  return false;
}

/// Value bitcasts that stores into the slot being promoted wrote, for
/// handlePromotionComplete to erase once nothing reads them: a load through a
/// pointer bitcast takes a bitcast's source in its place, and then the bitcast
/// is read only by the stores mem2reg erases. Promotion runs one slot at a
/// time on a thread, so the list holds one slot's casts.
static thread_local llvm::SmallVector<Operation *> storedBitcasts;

/// Whether `address` is the slot or, with -cir-mem2reg-bitcast-access, a
/// chain of pointer bitcasts of it.
static bool isSlotAddress(const MemorySlot &slot, Value address) {
  if (address == slot.ptr)
    return true;
  return clMem2RegBitcastAccess && lookThroughBitcasts(address) == slot.ptr;
}

//===----------------------------------------------------------------------===//
// Interfaces for AllocaOp
//===----------------------------------------------------------------------===//

/// Whether \p value is the result of an asm goto with labels.
static bool isAsmGotoWithLabels(mlir::Value value) {
  auto asmGoto = value.getDefiningOp<cir::InlineAsmGotoOp>();
  return asmGoto && asmGoto->getNumSuccessors() > 1;
}

/// Whether \p value, through value-shaping casts, is the result of an asm goto
/// with labels or a field of it loaded from the temporary it is stored to.
static bool isAsmGotoOutput(mlir::Value value) {
  while (auto castOp = value.getDefiningOp<cir::CastOp>())
    value = castOp.getSrc();
  if (isAsmGotoWithLabels(value))
    return true;
  auto load = value.getDefiningOp<cir::LoadOp>();
  auto member =
      load ? load.getAddr().getDefiningOp<cir::GetMemberOp>() : nullptr;
  auto temp =
      member ? member.getAddr().getDefiningOp<cir::AllocaOp>() : nullptr;
  if (!temp)
    return false;
  for (mlir::Operation *user : temp.getResult().getUsers()) {
    auto storeOp = mlir::dyn_cast<cir::StoreOp>(user);
    if (storeOp && storeOp.getAddr() == temp.getResult() &&
        isAsmGotoWithLabels(storeOp.getValue()))
      return true;
  }
  return false;
}

/// Returns true if this alloca is the destination of a store whose value comes
/// (possibly through value-shaping casts) from the result of a `cir.asm.goto`
/// (an `asm goto` with register outputs). Such a slot must not be promoted by
/// the CIR mem2reg pass: at this point the asm result is stored into the slot
/// only on the fallthrough edge, while the stores on the indirect (label) edges
/// are materialized later, in split blocks, during LLVM-IR translation
/// (`convertInlineAsmGotoOp`). Promoting the slot now would compute the
/// reaching definition on an indirect edge from the pre-asm value rather than
/// the asm output, dropping the output on the branch-taken edge. Leaving the
/// slot in memory lets LLVM's own mem2reg promote it after the split-block
/// stores exist, matching classic codegen. An asm goto with several outputs
/// stores its result record into a temporary and each output slot takes a field
/// loaded through `cir.get_member` of it; those slots are output slots too.
static bool isAsmGotoOutputSlot(cir::AllocaOp alloca) {
  mlir::Value slotPtr = alloca.getResult();
  for (mlir::Operation *user : slotPtr.getUsers()) {
    auto storeOp = mlir::dyn_cast<cir::StoreOp>(user);
    if (storeOp && storeOp.getAddr() == slotPtr &&
        isAsmGotoOutput(storeOp.getValue()))
      return true;
  }
  return false;
}

/// Returns true if the type is, or transitively contains (by value), a
/// union record. Pointer elements are opaque: only inline storage can carry
/// another member's live data in padding.
static bool typeContainsUnion(mlir::Type ty,
                              llvm::SmallPtrSetImpl<mlir::Type> &seen) {
  if (!seen.insert(ty).second)
    return false;
  if (auto recordTy = mlir::dyn_cast<cir::RecordType>(ty)) {
    // Incomplete records have no visible members; bail out rather than
    // risk promoting a slot whose layout is still unknown.
    if (recordTy.isIncomplete() || recordTy.isUnion())
      return true;
    for (mlir::Type member : recordTy.getMembers())
      if (typeContainsUnion(member, seen))
        return true;
    return false;
  }
  if (auto arrayTy = mlir::dyn_cast<cir::ArrayType>(ty))
    return typeContainsUnion(arrayTy.getElementType(), seen);
  return false;
}

/// Returns true if this alloca holds a record that is, or contains, a union.
/// Such a slot must not be promoted by the CIR mem2reg pass: promotion
/// introduces whole-record `cir.load`/`cir.store` SSA values, which lower to
/// LLVM `load`/`store` of the union-as-first-member type. LLVM load/store do
/// not preserve padding bytes, but a union member's live data can sit in
/// another member's padding (e.g. a bitfield word packed next to a
/// pointer-sized member), so the round trip silently drops it. Leaving the
/// slot in memory keeps byte-wise `cir.copy` (memcpy) semantics; LLVM's own
/// passes still optimize the lowered code.
static bool isUnionRecordSlot(cir::AllocaOp alloca) {
  llvm::SmallPtrSet<mlir::Type, 8> seen;
  return typeContainsUnion(alloca.getAllocaType(), seen);
}

// LLVM keeps aggregates in memory: its SROA splits them into scalars and never
// makes a first-class aggregate of a local. Promoting a whole record or array
// slot makes one, which the lowering to LLVM IR turns into aggregate loads,
// stores and phis, split per element later for a large array member. With a
// limit, mem2reg leaves larger record and array slots in memory. The default,
// no limit, keeps the output as it was.
static llvm::cl::opt<int64_t> clMem2RegMaxAggregateBytes(
    "cir-mem2reg-max-aggregate-bytes",
    llvm::cl::desc("Do not let mem2reg promote record or array locals larger "
                   "than this many bytes (-1: no limit)"),
    llvm::cl::init(-1));

/// Whether the limit keeps `alloca`, a record or array slot, in memory.
static bool isAggregateSlotTooLarge(cir::AllocaOp alloca) {
  if (clMem2RegMaxAggregateBytes < 0)
    return false;
  mlir::Type type = alloca.getAllocaType();
  if (!mlir::isa<cir::RecordType, cir::ArrayType>(type))
    return false;
  uint64_t size = mlir::DataLayout::closest(alloca).getTypeSize(type);
  return size > uint64_t(clMem2RegMaxAggregateBytes);
}

llvm::SmallVector<MemorySlot> cir::AllocaOp::getPromotableSlots() {
  if (isAsmGotoOutputSlot(*this))
    return {};
  if (isUnionRecordSlot(*this))
    return {};
  if (isAggregateSlotTooLarge(*this))
    return {};
  return {MemorySlot{getResult(), getAllocaType()}};
}

Value cir::AllocaOp::getDefaultValue(const MemorySlot &slot,
                                     OpBuilder &builder) {
  return cir::ConstantOp::create(builder, getLoc(),
                                 cir::UndefAttr::get(slot.elemType));
}

static bool describesStoredValues(cir::DebugDeclareOp declare);
static void describeStoredValue(OpBuilder &builder, cir::DebugDeclareOp declare,
                                Value value);

void cir::AllocaOp::handleBlockArgument(const MemorySlot &slot,
                                        BlockArgument argument,
                                        OpBuilder &builder) {
  for (Operation *user : getOperation()->getUsers())
    if (auto declare = llvm::dyn_cast<cir::DebugDeclareOp>(user))
      if (describesStoredValues(declare))
        describeStoredValue(builder, declare, argument);
}

std::optional<PromotableAllocationOpInterface>
cir::AllocaOp::handlePromotionComplete(const MemorySlot &slot,
                                       Value defaultValue, OpBuilder &builder) {
  if (defaultValue && defaultValue.use_empty())
    defaultValue.getDefiningOp()->erase();
  for (Operation *cast : storedBitcasts)
    if (cast->use_empty())
      cast->erase();
  storedBitcasts.clear();
  this->erase();
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// Interfaces for DebugDeclareOp and DebugValueOp
//
// kDebugOnlyValueAttr: on an op mem2reg made only for debug values.
//===----------------------------------------------------------------------===//

static constexpr llvm::StringLiteral kDebugOnlyValueAttr =
    "cir.debug_only_value";

bool cir::DebugDeclareOp::canUsesBeRemoved(
    const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  return true;
}

DeletionKind cir::DebugDeclareOp::removeBlockingUses(
    const SmallPtrSetImpl<OpOperand *> &blockingUses, OpBuilder &builder) {
  return DeletionKind::Delete;
}

static bool isFragmentOnly(Attribute expression);

static uint64_t getVariableSizeInBits(Attribute variable);

/// Whether the values stored to the slot are the declared variable: its
/// expression selects no more than a fragment of the slot, and a variable
/// smaller than the slot with no expression (a structured binding's first)
/// is not the slot's value.
static std::optional<LLVM::DIExpressionAttr>
derefValueExpression(cir::DebugDeclareOp declare);

static bool describesStoredValues(cir::DebugDeclareOp declare) {
  Attribute expression = declare.getLocationExprAttr();
  // A slot that holds the variable's address (an aggregate parameter passed
  // indirectly, a reference binding) declares it with DW_OP_deref: a debug
  // value of the stored address describes it, or one of poison does
  // (derefValueExpression).
  if (derefValueExpression(declare))
    return true;
  if (!isFragmentOnly(expression))
    return false;
  auto known = dyn_cast_or_null<LLVM::DIExpressionAttr>(expression);
  if (known && !known.getOperations().empty())
    return true;
  uint64_t size = getVariableSizeInBits(declare.getVarInfo());
  if (!size)
    return true;
  auto pointer = dyn_cast<cir::PointerType>(
      lookThroughBitcasts(declare.getAddr()).getType());
  if (!pointer || !isa<DataLayoutTypeInterface>(pointer.getPointee()))
    return true;
  uint64_t slotSize = DataLayout::closest(declare.getOperation())
                          .getTypeSizeInBits(pointer.getPointee());
  return !slotSize || size >= slotSize;
}

bool cir::DebugDeclareOp::requiresReplacedValues() {
  return describesStoredValues(*this);
}

void cir::DebugDeclareOp::visitReplacedValues(
    ArrayRef<std::pair<Operation *, Value>> definitions, OpBuilder &builder) {
  if (!describesStoredValues(*this))
    return;
  for (auto [op, value] : definitions) {
    // mem2reg loads a copy's value again for its debug values alone (the
    // load, and a bitcast when the types differ). The mark lets
    // ReleaseDebugOnlyValuesPass delete what only debug values use of it,
    // so that the code is as without the declaration.
    if (isa<cir::CopyOp>(op))
      for (Operation *def = value.getDefiningOp();
           def && isa<cir::LoadOp, cir::CastOp>(def);
           def = def->getNumOperands() && isa<cir::CastOp>(def)
                     ? def->getOperand(0).getDefiningOp()
                     : nullptr)
        def->setAttr(kDebugOnlyValueAttr, UnitAttr::get(getContext()));
    // After the store, or after the value when a promotion rewrite makes it
    // there, as for llvm.intr.dbg.declare.
    Operation *insertAfter = op;
    if (Operation *defOp = value.getDefiningOp();
        defOp && defOp->getBlock() == op->getBlock() &&
        op->isBeforeInBlock(defOp))
      insertAfter = defOp;
    builder.setInsertionPointAfter(insertAfter);
    describeStoredValue(builder, *this, value);
  }
}

bool cir::DebugValueOp::canUsesBeRemoved(
    const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  return blockingUses.size() == 1 &&
         (*blockingUses.begin())->get() == getValue();
}

DeletionKind cir::DebugValueOp::removeBlockingUses(
    const SmallPtrSetImpl<OpOperand *> &blockingUses, OpBuilder &builder) {
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Interfaces for LoadOp
//===----------------------------------------------------------------------===//

bool cir::LoadOp::loadsFrom(const MemorySlot &slot) {
  return isSlotAddress(slot, getAddr());
}

bool cir::LoadOp::storesTo(const MemorySlot &slot) { return false; }

Value cir::LoadOp::getStored(const MemorySlot &slot, OpBuilder &builder,
                             Value reachingDef, const DataLayout &dataLayout) {
  llvm_unreachable("getStored should not be called on LoadOp");
}

bool cir::LoadOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  // A volatile load is an externally observable access that must survive
  // mem2reg, so it cannot be removed (this also blocks promotion of the slot).
  // Matches LLVM's isAllocaPromotable, which refuses any volatile user.
  if (getIsVolatile())
    return false;
  if (blockingUses.size() != 1)
    return false;
  Value blockingUse = (*blockingUses.begin())->get();
  if (blockingUse == slot.ptr && getAddr() == slot.ptr &&
      getType() == slot.elemType)
    return true;
  return *blockingUses.begin() == &getAddrMutable() && !getMemOrder() &&
         isBitcastAccess(slot, getAddr(), getType(), dataLayout);
}

DeletionKind cir::LoadOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, Value reachingDefinition,
    const DataLayout &dataLayout) {
  if (reachingDefinition.getType() == getType()) {
    getResult().replaceAllUsesWith(reachingDefinition);
    return DeletionKind::Delete;
  }
  // A load through pointer bitcasts: a value bitcast of the reaching
  // definition takes its place. A bitcast of the loaded value back to the
  // slot's type, as CIRGen emits after a __builtin_bit_cast through memory,
  // takes the reaching definition itself, unless it is stored to the slot:
  // mem2reg may then hold it as a later definition.
  auto takesReachingDefinition = [&](Operation *user) {
    auto cast = mlir::dyn_cast<cir::CastOp>(user);
    return cast && cast.getKind() == cir::CastKind::bitcast &&
           cast.getType() == reachingDefinition.getType() &&
           !isStoredToSlot(cast.getResult(), slot);
  };
  // The replacement is made first: the builder inserts before the op after
  // the load, which can be such a bitcast.
  Value value;
  if (!llvm::all_of(getResult().getUsers(), takesReachingDefinition)) {
    value = getBitcastSource(reachingDefinition, getType());
    if (!value)
      value = cir::CastOp::create(builder, getLoc(), getType(),
                                  cir::CastKind::bitcast, reachingDefinition);
  }
  for (Operation *user : llvm::make_early_inc_range(getResult().getUsers())) {
    if (!takesReachingDefinition(user))
      continue;
    user->getResult(0).replaceAllUsesWith(reachingDefinition);
    user->erase();
  }
  if (value)
    getResult().replaceAllUsesWith(value);
  return DeletionKind::Delete;
}

void cir::LoadOp::getEffects(
    SmallVectorImpl<SideEffects::EffectInstance<MemoryEffects::Effect>>
        &effects) {
  // All loads read from memory.
  effects.emplace_back(MemoryEffects::Read::get(), &getAddrMutable(),
                       SideEffects::DefaultResource::get());
  // Volatile loads are externally observable side effects that must not be
  // removed even if their result is unused. Model this by adding a write
  // effect, which prevents DCE from eliminating the operation.
  // An atomic load gets it too, unless unordered: LLVM keeps every load but
  // an unordered one when nothing uses it (LoadInst::mayWriteToMemory), and
  // an acquire or sequentially consistent load orders other accesses whatever
  // its value.
  if (getIsVolatile() ||
      (getMemOrder() && *getMemOrder() != cir::MemOrder::Unordered))
    effects.emplace_back(MemoryEffects::Write::get(),
                         SideEffects::DefaultResource::get());
}

//===----------------------------------------------------------------------===//
// Interfaces for StoreOp
//===----------------------------------------------------------------------===//

bool cir::StoreOp::loadsFrom(const MemorySlot &slot) { return false; }

bool cir::StoreOp::storesTo(const MemorySlot &slot) {
  return isSlotAddress(slot, getAddr());
}

Value cir::StoreOp::getStored(const MemorySlot &slot, OpBuilder &builder,
                              Value reachingDef, const DataLayout &dataLayout) {
  if (getValue().getType() == slot.elemType)
    return getValue();
  if (Value source = getBitcastSource(getValue(), slot.elemType))
    return source;
  return cir::CastOp::create(builder, getLoc(), slot.elemType,
                             cir::CastKind::bitcast, getValue());
}

bool cir::StoreOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  // A volatile store is an externally observable access that must survive
  // mem2reg, so it cannot be removed (this also blocks promotion of the slot).
  // Matches LLVM's isAllocaPromotable, which refuses any volatile user.
  if (getIsVolatile())
    return false;
  if (blockingUses.size() != 1)
    return false;
  Value blockingUse = (*blockingUses.begin())->get();
  if (blockingUse == slot.ptr && getAddr() == slot.ptr &&
      getValue() != slot.ptr && slot.elemType == getValue().getType())
    return true;
  return *blockingUses.begin() == &getAddrMutable() && !getMemOrder() &&
         lookThroughBitcasts(getValue()) != slot.ptr &&
         isBitcastAccess(slot, getAddr(), getValue().getType(), dataLayout);
}

DeletionKind cir::StoreOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, Value reachingDefinition,
    const DataLayout &dataLayout) {
  // A value bitcast from the slot's type to another type, that only this
  // store through pointer bitcasts reads, goes with it: the slot's definition
  // is the bitcast's source (getStored), not the bitcast.
  if (getAddr() != slot.ptr && getValue().getType() != slot.elemType &&
      getValue().hasOneUse())
    if (auto cast = getValue().getDefiningOp<cir::CastOp>();
        cast && getBitcastSource(cast, slot.elemType)) {
      getValueMutable().assign(cast.getSrc());
      cast.erase();
    }
  if (clMem2RegBitcastAccess)
    if (auto cast = getValue().getDefiningOp<cir::CastOp>();
        cast && cast.getKind() == cir::CastKind::bitcast &&
        !llvm::is_contained(storedBitcasts, cast.getOperation()))
      storedBitcasts.push_back(cast);
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Interfaces for CopyOp
//===----------------------------------------------------------------------===//

bool cir::CopyOp::loadsFrom(const MemorySlot &slot) {
  return lookThroughBitcasts(getSrc()) == slot.ptr;
}

bool cir::CopyOp::storesTo(const MemorySlot &slot) {
  return lookThroughBitcasts(getDst()) == slot.ptr;
}

Value cir::CopyOp::getStored(const MemorySlot &slot, OpBuilder &builder,
                             Value reachingDef, const DataLayout &dataLayout) {
  // Determine the element type of the source pointer.
  auto srcPtrTy = mlir::cast<cir::PointerType>(getSrc().getType());
  mlir::Type srcElemTy = srcPtrTy.getPointee();

  // Load from the source using its native element type.
  Value loaded = cir::LoadOp::create(builder, getLoc(), srcElemTy, getSrc(),
                                     /*isDeref=*/false, /*is_volatile=*/false,
                                     /*is_nontemporal=*/false,
                                     /*alignment=*/getSrcAlignmentAttr(),
                                     /*sync_scope=*/cir::SyncScopeKindAttr(),
                                     /*mem_order=*/cir::MemOrderAttr(),
                                     /*tbaa=*/cir::TBAAAttr{});

  // If the source element type differs from the slot element type (e.g. copy
  // through a bitcast), insert a bitcast to convert to the slot's type.
  if (srcElemTy != slot.elemType)
    loaded = cir::CastOp::create(builder, getLoc(), slot.elemType,
                                 cir::CastKind::bitcast, loaded);
  return loaded;
}

DeletionKind cir::CopyOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, mlir::Value reachingDefinition,
    const DataLayout &dataLayout) {
  if (loadsFrom(slot)) {
    auto dstPtrTy = mlir::cast<cir::PointerType>(getDst().getType());
    mlir::Type dstElemTy = dstPtrTy.getPointee();

    // If the destination element type differs from the reaching definition's
    // type (e.g. copy through a bitcast), insert a bitcast to convert.
    Value valToStore = reachingDefinition;
    if (dstElemTy != reachingDefinition.getType())
      valToStore = cir::CastOp::create(builder, getLoc(), dstElemTy,
                                       cir::CastKind::bitcast, valToStore);

    cir::StoreOp::create(builder, getLoc(), valToStore, getDst(),
                         /*isVolatile=*/false,
                         /*is_nontemporal=*/false,
                         /*alignment=*/getDstAlignmentAttr(),
                         /*sync_scope=*/cir::SyncScopeKindAttr(),
                         /*mem-order=*/cir::MemOrderAttr(),
                         /*tbaa=*/cir::TBAAAttr{});
  }
  return DeletionKind::Delete;
}

bool cir::CopyOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  // A volatile copy is an externally observable access that must survive
  // mem2reg, so it cannot be removed (this also blocks promotion of the slot).
  // Matches LoadOp/StoreOp above and LLVM's isAllocaPromotable, which refuses
  // any volatile user.
  if (getIsVolatile())
    return false;

  if (getDst() == getSrc())
    return false;

  // Only a copy of the slot's own type; like LLVM's mem2reg, leave a
  // type-punned slot in memory. A copy through a bitcast to another type is
  // not a direct user of the slot: only mem2reg's followPromotableChains mode,
  // which CIR's lowering turns on, counts its block as defining the slot (run
  // without it, a read past a merge sees the slot's undef default -- a bitfield
  // struct initialized through its constant's layout is such a copy).
  // Promoting it would need a record-to-record value bitcast, which the
  // lowering does through an alloca anyway.
  if (mlir::cast<cir::PointerType>(getDst().getType()).getPointee() !=
      slot.elemType)
    return false;

  return getLength(dataLayout) == dataLayout.getTypeSize(slot.elemType);
}

//===----------------------------------------------------------------------===//
// Interfaces for CastOp
//===----------------------------------------------------------------------===//

bool cir::CastOp::canUsesBeRemoved(
    const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  if (getKind() == cir::CastKind::bitcast)
    return forwardToUsers(*this, newBlockingUses);
  return false;
}

DeletionKind cir::CastOp::removeBlockingUses(
    const SmallPtrSetImpl<OpOperand *> &blockingUses, OpBuilder &builder) {
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Interfaces for LifetimeStartOp and LifetimeEndOp
//===----------------------------------------------------------------------===//

// A promoted slot is no longer on the stack, so its lifetime markers mean
// nothing and go with it. Without this, every local CIRGen marks -- all of
// them at -O1 and above -- blocks its own promotion.

bool cir::LifetimeStartOp::canUsesBeRemoved(
    const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  return true;
}

DeletionKind cir::LifetimeStartOp::removeBlockingUses(
    const SmallPtrSetImpl<OpOperand *> &blockingUses, OpBuilder &builder) {
  return DeletionKind::Delete;
}

bool cir::LifetimeEndOp::canUsesBeRemoved(
    const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  return true;
}

DeletionKind cir::LifetimeEndOp::removeBlockingUses(
    const SmallPtrSetImpl<OpOperand *> &blockingUses, OpBuilder &builder) {
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Destructuring of record and array slots (SROA)
//===----------------------------------------------------------------------===//
//
// A record or an array slot splits into one slot per member that its users
// reach. Only users that name a member at a constant index split it:
// `cir.get_member`, `cir.get_element` with a constant index, a `cir.copy` of
// the whole slot, a `cir.libc.memset` of the whole slot to zero, and the
// lifetime and debug markers. A load or a store of the whole record keeps the
// slot whole: before CallConvLowering such a value can be an argument or a
// result that the ABI coerces through the slot.

/// The sub-element index of member or element `index`.
static IntegerAttr getSubelementIndex(MLIRContext *context, uint64_t index) {
  return IntegerAttr::get(IntegerType::get(context, 32), index);
}

/// The offset in bytes of sub-element `index` of the aggregate `type`.
static uint64_t getSubelementOffset(Type type, uint64_t index,
                                    const DataLayout &dataLayout) {
  if (auto record = dyn_cast<cir::RecordType>(type))
    return record.getElementOffset(dataLayout, index);
  auto array = cast<cir::ArrayType>(type);
  Type element = array.getElementType();
  return index * llvm::alignTo(dataLayout.getTypeSize(element),
                               dataLayout.getTypeABIAlignment(element));
}

/// The sub-elements of `slot` in index order.
static SmallVector<std::pair<uint64_t, MemorySlot>>
sortedSubslots(const DenseMap<Attribute, MemorySlot> &subslots) {
  SmallVector<std::pair<uint64_t, MemorySlot>> sorted;
  for (auto &[index, subslot] : subslots)
    sorted.push_back({cast<IntegerAttr>(index).getInt(), subslot});
  llvm::sort(sorted, [](auto &a, auto &b) { return a.first < b.first; });
  return sorted;
}

/// A use of the whole slot splits into one access per scalar piece: it may
/// split a slot into at most this many.
static constexpr uint64_t maxPiecesForWholeAccess = 16;

/// The number of scalar pieces that splitting `type` all the way down gives,
/// or a number above `limit` once it passes it.
static uint64_t countPieces(Type type, uint64_t limit) {
  auto destructurable = dyn_cast<DestructurableTypeInterface>(type);
  std::optional<DenseMap<Attribute, Type>> map =
      destructurable ? destructurable.getSubelementIndexMap() : std::nullopt;
  if (!map)
    return 1;
  uint64_t pieces = 0;
  for (auto &[index, member] : *map) {
    pieces += countPieces(member, limit);
    if (pieces > limit)
      return limit + 1;
  }
  return pieces;
}

/// Registers every sub-element of `slot` as used, for a use of the whole
/// slot. Returns false, registering nothing, when the slot would split into
/// more than `maxPiecesForWholeAccess` pieces: then the use keeps it whole.
static bool useAllSubelements(const DestructurableMemorySlot &slot,
                              SmallPtrSetImpl<Attribute> &usedIndices) {
  if (countPieces(slot.elemType, maxPiecesForWholeAccess) >
      maxPiecesForWholeAccess)
    return false;
  for (auto &[index, type] : slot.subelementTypes)
    usedIndices.insert(index);
  return true;
}

/// The alignment of the slot `ptr` points to.
static uint64_t getSlotAlignment(Value ptr, Type elemType,
                                 const DataLayout &dataLayout) {
  if (auto alloca = ptr.getDefiningOp<cir::AllocaOp>())
    if (std::optional<uint64_t> alignment = alloca.getAlignment())
      return std::max<uint64_t>(*alignment, 1);
  return dataLayout.getTypeABIAlignment(elemType);
}

/// The name of member `index` that a `cir.get_member` of `ptr` gives, or
/// the index if none does.
static std::string getMemberName(Value ptr, uint64_t index) {
  for (Operation *user : ptr.getUsers())
    if (auto member = dyn_cast<cir::GetMemberOp>(user))
      if (member.getAddr() == ptr && member.getIndex() == index)
        return member.getName().str();
  return std::to_string(index);
}

/// The address of sub-element `index` of the aggregate that `base` points
/// to. `named` is a pointer to the same record type whose member accesses
/// name the member.
static Value createSubelementAddress(OpBuilder &builder, Location loc,
                                     Value base, Value named, Type aggregate,
                                     uint64_t index, Type elemType) {
  auto baseType = cast<cir::PointerType>(base.getType());
  auto resultType = cir::PointerType::get(elemType, baseType.getAddrSpace());
  if (isa<cir::RecordType>(aggregate))
    return cir::GetMemberOp::create(builder, loc, resultType, base,
                                    getMemberName(named, index), index);
  auto indexType =
      cir::IntType::get(builder.getContext(), 64, /*isSigned=*/true);
  Value indexValue = cir::ConstantOp::create(
      builder, loc, cir::IntAttr::get(indexType, index));
  return cir::GetElementOp::create(builder, loc, resultType, base, indexValue);
}

/// The zero of `type`, or null if there is none.
static TypedAttr getZeroAttr(Type type) {
  if (isa<cir::IntType>(type))
    return cir::IntAttr::get(type, 0);
  if (isa<cir::BoolType>(type))
    return cir::BoolAttr::get(type.getContext(), false);
  if (cir::isAnyFloatingPointType(type))
    return cir::FPAttr::getZero(type);
  if (isa<cir::PointerType>(type))
    return cir::ConstPtrAttr::get(type, int64_t(0));
  if (isa<cir::RecordType, cir::ArrayType, cir::ComplexType, cir::VectorType>(
          type))
    return cir::ZeroAttr::get(type);
  return {};
}

/// The bytes `type` occupies in memory: its size rounded up to its ABI
/// alignment, as LLVM allocates it. A 3-element vector has 12 bytes of
/// value in 16 of storage.
static uint64_t getAllocSize(Type type, const DataLayout &dataLayout) {
  return llvm::alignTo(dataLayout.getTypeSize(type),
                       dataLayout.getTypeABIAlignment(type));
}

/// Whether a typed store of `type` writes every byte the type occupies.
/// LLVM leaves the padding of an aggregate store undefined and does not
/// write the storage of a vector or a floating-point type beyond its value
/// bytes. So a record with gaps between or after its members does not, nor
/// does a union, whose other members' bytes are padding of the one the
/// store names, nor a 3-element vector, nor x86's 80-bit long double. Nor
/// does a padded record: its explicit padding members hold no data, a
/// constant gives them `#cir.undef`, and LLVM drops the store of an undefined
/// value, so a copy member by member would not write those bytes.
static bool storesEveryByte(Type type, const DataLayout &dataLayout) {
  if (dataLayout.getTypeSize(type) != getAllocSize(type, dataLayout))
    return false;
  if (isa<cir::IntType, cir::BoolType, cir::PointerType>(type))
    return true;
  if (auto fp = dyn_cast<cir::FPTypeInterface>(type))
    return fp.getWidth() == getAllocSize(type, dataLayout) * 8;
  if (auto complex = dyn_cast<cir::ComplexType>(type))
    return storesEveryByte(complex.getElementType(), dataLayout);
  if (auto array = dyn_cast<cir::ArrayType>(type))
    return storesEveryByte(array.getElementType(), dataLayout);
  if (auto vector = dyn_cast<cir::VectorType>(type))
    return storesEveryByte(vector.getElementType(), dataLayout) &&
           dataLayout.getTypeSize(type) ==
               vector.getSize() *
                   dataLayout.getTypeSize(vector.getElementType());
  auto record = dyn_cast<cir::RecordType>(type);
  if (!record || record.isUnion() || record.isIncomplete() ||
      record.getPadded())
    return false;
  uint64_t end = 0;
  for (auto [index, member] : llvm::enumerate(record.getMembers())) {
    if (record.getElementOffset(dataLayout, index) != end ||
        !storesEveryByte(member, dataLayout))
      return false;
    end += dataLayout.getTypeSize(member);
  }
  return end == getAllocSize(type, dataLayout);
}

/// Whether `expression`, the location expression of a variable on a slot,
/// describes the slot's bytes: it is absent, or an LLVM dialect expression
/// with nothing but a fragment. An expression that computes a location (an
/// offset, a dereference) cannot be split by member.
static bool isFragmentOnly(Attribute expression) {
  if (!expression)
    return true;
  auto known = dyn_cast<LLVM::DIExpressionAttr>(expression);
  return known &&
         llvm::all_of(known.getOperations(), [](LLVM::DIExpressionElemAttr op) {
           return op.getOpcode() == llvm::dwarf::DW_OP_LLVM_fragment;
         });
}

/// For a declaration whose expression starts with DW_OP_deref, the slot
/// holds the variable's address: the expression of a debug value of the
/// stored address that describes the variable, or null for none (a debug
/// value of poison with the declaration's expression, "optimized out", as
/// classic CodeGen's promotion gives every such declaration but the bare
/// DW_OP_deref). None for another expression.
/// - `[DW_OP_deref]` (an aggregate parameter passed indirectly, a reference
///   binding at offset 0) is the address itself, unchanged.
/// - `[DW_OP_deref, DW_OP_plus_uconst...]` (a reference binding at an
///   offset) becomes `[DW_OP_plus_uconst..., DW_OP_deref]`: the variable is
///   in memory at the offset address, as LLVM writes a trailing DW_OP_deref.
///   Only for a variable no wider than the address: when LLVM folds the
///   address into the expression, it reads one address-sized value.
/// - Anything else, a bit-field bound by reference included, is none.
static std::optional<LLVM::DIExpressionAttr>
derefValueExpression(cir::DebugDeclareOp declare) {
  auto known =
      dyn_cast_or_null<LLVM::DIExpressionAttr>(declare.getLocationExprAttr());
  if (!known)
    return std::nullopt;
  ArrayRef<LLVM::DIExpressionElemAttr> ops = known.getOperations();
  if (ops.empty() || ops.front().getOpcode() != llvm::dwarf::DW_OP_deref)
    return std::nullopt;
  if (ops.size() == 1)
    return known;
  if (!llvm::all_of(ops.drop_front(), [](LLVM::DIExpressionElemAttr op) {
        return op.getOpcode() == llvm::dwarf::DW_OP_plus_uconst;
      }))
    return LLVM::DIExpressionAttr();
  auto pointer = dyn_cast<cir::PointerType>(
      lookThroughBitcasts(declare.getAddr()).getType());
  if (!pointer || !isa<DataLayoutTypeInterface>(pointer.getPointee()))
    return LLVM::DIExpressionAttr();
  uint64_t addressSizeInBits = DataLayout::closest(declare.getOperation())
                                   .getTypeSizeInBits(pointer.getPointee());
  uint64_t sizeInBits = getVariableSizeInBits(declare.getVarInfo());
  if (!sizeInBits || sizeInBits > addressSizeInBits)
    return LLVM::DIExpressionAttr();
  SmallVector<LLVM::DIExpressionElemAttr> valueOps(ops.drop_front());
  valueOps.push_back(ops.front());
  return LLVM::DIExpressionAttr::get(known.getContext(), valueOps);
}

/// A debug value of `value` for `declare`, whose declaration the slot's
/// promotion turns into debug values of the values it stores. The poison of
/// an "optimized out" variable goes at the start of the function, as
/// cir::releaseDebugUses puts it: there it is in no block's code, which a
/// pass that compares or counts the ops of a block (tail merging) sees.
static void describeStoredValue(OpBuilder &builder, cir::DebugDeclareOp declare,
                                Value value) {
  Attribute expression = declare.getLocationExprAttr();
  if (std::optional<LLVM::DIExpressionAttr> deref =
          derefValueExpression(declare)) {
    if (*deref)
      expression = *deref;
    else
      value = cir::poisonAtEntry(declare, value.getType());
  }
  cir::DebugValueOp::create(
      builder, declare.getLoc(), value, declare.getVarInfo(),
      dyn_cast_or_null<LLVM::DIExpressionAttr>(expression));
}

/// The location expression of the piece of `sizeInBits` at `offsetInBits`
/// of a slot of `slotSizeInBits`, which `expression` describes; a null
/// attribute for no expression. None if there is no such expression: the
/// expression is not fragment-only, or the LLVM dialect is not loaded.
static std::optional<Attribute> getFragmentExpression(MLIRContext *context,
                                                      Attribute expression,
                                                      uint64_t offsetInBits,
                                                      uint64_t sizeInBits,
                                                      uint64_t slotSizeInBits) {
  if (!isFragmentOnly(expression))
    return std::nullopt;
  // A piece that is the whole slot is described as the slot was. A fragment
  // that covers the whole variable is invalid.
  if (offsetInBits == 0 && sizeInBits == slotSizeInBits)
    return expression;
  // Without the LLVM dialect there is no expression to make, and a pass
  // may not load a dialect while it runs.
  if (!context->getLoadedDialect<LLVM::LLVMDialect>())
    return std::nullopt;
  // A fragment of a fragment selects from the outer fragment.
  if (expression)
    for (LLVM::DIExpressionElemAttr operation :
         cast<LLVM::DIExpressionAttr>(expression).getOperations())
      offsetInBits += operation.getArguments()[0];
  return LLVM::DIExpressionAttr::get(
      context, {LLVM::DIExpressionElemAttr::get(
                   context, llvm::dwarf::DW_OP_LLVM_fragment,
                   {offsetInBits, sizeInBits})});
}

/// The size in bits of `variable`, an LLVM dialect local variable, from its
/// type; 0 when it is not known.
static uint64_t getVariableSizeInBits(Attribute variable) {
  auto local = dyn_cast_or_null<LLVM::DILocalVariableAttr>(variable);
  if (!local)
    return 0;
  Attribute type = local.getType();
  while (type) {
    if (auto basic = dyn_cast<LLVM::DIBasicTypeAttr>(type))
      return basic.getSizeInBits();
    if (auto composite = dyn_cast<LLVM::DICompositeTypeAttr>(type))
      return composite.getSizeInBits();
    auto derived = dyn_cast<LLVM::DIDerivedTypeAttr>(type);
    if (!derived)
      return 0;
    if (derived.getSizeInBits())
      return derived.getSizeInBits();
    type = derived.getBaseType();
  }
  return 0;
}

/// The offset in bits of a variable in its slot when `expression` places it
/// at a constant one: no expression, or a single DW_OP_plus_uconst.
static std::optional<uint64_t> getConstantOffsetInBits(Attribute expression) {
  if (!expression)
    return 0;
  auto known = dyn_cast<LLVM::DIExpressionAttr>(expression);
  if (!known)
    return std::nullopt;
  ArrayRef<LLVM::DIExpressionElemAttr> operations = known.getOperations();
  if (operations.empty())
    return 0;
  if (operations.size() == 1 &&
      operations[0].getOpcode() == llvm::dwarf::DW_OP_plus_uconst &&
      operations[0].getArguments().size() == 1)
    return operations[0].getArguments()[0] * 8;
  return std::nullopt;
}

/// The location expression of `variable` in the piece of `sizeInBits` at
/// `offsetInBits` of a slot of `slotSizeInBits`, where `expression` places
/// it. A variable of known size at a constant offset that does not fill the
/// slot (a structured binding's) is in the pieces it overlaps: whole at the
/// start of one (no expression), a fragment of it, or whole at an offset in
/// one; the other pieces hold none of it (none). Otherwise as
/// getFragmentExpression.
static std::optional<Attribute>
getPieceExpression(MLIRContext *context, Attribute variable,
                   Attribute expression, uint64_t offsetInBits,
                   uint64_t sizeInBits, uint64_t slotSizeInBits) {
  uint64_t variableSize = getVariableSizeInBits(variable);
  std::optional<uint64_t> variableBegin = getConstantOffsetInBits(expression);
  if (!variableSize || !variableBegin ||
      (*variableBegin == 0 && variableSize >= slotSizeInBits))
    return getFragmentExpression(context, expression, offsetInBits, sizeInBits,
                                 slotSizeInBits);
  uint64_t variableEnd = *variableBegin + variableSize;
  uint64_t pieceEnd = offsetInBits + sizeInBits;
  if (pieceEnd <= *variableBegin || offsetInBits >= variableEnd)
    return std::nullopt;
  if (offsetInBits >= *variableBegin) {
    uint64_t fragmentOffset = offsetInBits - *variableBegin;
    uint64_t fragmentSize = std::min(pieceEnd, variableEnd) - offsetInBits;
    if (fragmentOffset == 0 && fragmentSize == variableSize)
      return Attribute();
    if (!context->getLoadedDialect<LLVM::LLVMDialect>())
      return std::nullopt;
    return LLVM::DIExpressionAttr::get(
        context, {LLVM::DIExpressionElemAttr::get(
                     context, llvm::dwarf::DW_OP_LLVM_fragment,
                     {fragmentOffset, fragmentSize})});
  }
  if (variableEnd > pieceEnd || !context->getLoadedDialect<LLVM::LLVMDialect>())
    return std::nullopt;
  return LLVM::DIExpressionAttr::get(
      context,
      {LLVM::DIExpressionElemAttr::get(context, llvm::dwarf::DW_OP_plus_uconst,
                                       {(*variableBegin - offsetInBits) / 8})});
}

std::optional<DenseMap<Attribute, Type>>
cir::RecordType::getSubelementIndexMap() const {
  if (isIncomplete() || isUnion() || getMembers().empty())
    return std::nullopt;
  DenseMap<Attribute, Type> map;
  for (auto [index, member] : llvm::enumerate(getMembers()))
    map.insert({getSubelementIndex(getContext(), index), member});
  return map;
}

Type cir::RecordType::getTypeAtIndex(Attribute index) const {
  auto indexAttr = dyn_cast<IntegerAttr>(index);
  if (!indexAttr || !indexAttr.getType().isInteger(32) || isIncomplete())
    return {};
  int64_t i = indexAttr.getInt();
  if (i < 0 || uint64_t(i) >= getMembers().size())
    return {};
  return getMembers()[i];
}

/// Arrays larger than this stay whole, as in the LLVM dialect.
static constexpr uint64_t maxArraySizeForDestructuring = 16;

std::optional<DenseMap<Attribute, Type>>
cir::ArrayType::getSubelementIndexMap() const {
  if (getSize() == 0 || getSize() > maxArraySizeForDestructuring)
    return std::nullopt;
  DenseMap<Attribute, Type> map;
  for (uint64_t index = 0; index < getSize(); ++index)
    map.insert({getSubelementIndex(getContext(), index), getElementType()});
  return map;
}

Type cir::ArrayType::getTypeAtIndex(Attribute index) const {
  auto indexAttr = dyn_cast<IntegerAttr>(index);
  if (!indexAttr || !indexAttr.getType().isInteger(32))
    return {};
  int64_t i = indexAttr.getInt();
  if (i < 0 || uint64_t(i) >= getSize())
    return {};
  return getElementType();
}

//===----------------------------------------------------------------------===//
// The rules of cir-sroa
//===----------------------------------------------------------------------===//

static thread_local cir::SROARules activeRules;

const cir::SROARules &cir::activeSROARules() { return activeRules; }

cir::SROARulesScope::SROARulesScope(const SROARules &rules)
    : saved(activeRules) {
  activeRules = rules;
}

cir::SROARulesScope::~SROARulesScope() { activeRules = saved; }

/// Bounds of the walks below, so that each call is constant time. A walk
/// that reaches its bound answers that no argument data reaches the local,
/// which keeps it whole.
static constexpr unsigned kMaxMemberAddresses = 256;
static constexpr unsigned kMaxCopyJoinedLocals = 64;

bool cir::isArgumentMemory(Value value) {
  for (unsigned step = 0; step < 16 && value; ++step) {
    if (auto arg = dyn_cast<BlockArgument>(value))
      return isa<cir::FuncOp>(arg.getOwner()->getParentOp());
    Operation *def = value.getDefiningOp();
    if (auto member = dyn_cast_if_present<cir::GetMemberOp>(def))
      value = member.getAddr();
    else if (auto cast = dyn_cast_if_present<cir::CastOp>(def))
      value = cast.getSrc();
    else if (auto stride = dyn_cast_if_present<cir::PtrStrideOp>(def))
      value = stride.getBase();
    else if (auto base = dyn_cast_if_present<cir::BaseClassAddrOp>(def))
      value = base.getDerivedAddr();
    else if (auto load = dyn_cast_if_present<cir::LoadOp>(def))
      value = load.getAddr();
    else
      return false;
  }
  return false;
}

/// Whether a store into a member of `slot`, at any depth, stores a value an
/// argument reaches.
static bool storesArgumentIntoMember(Value slot) {
  SmallVector<Value> addresses{slot};
  for (unsigned i = 0; i < addresses.size() && i < kMaxMemberAddresses; ++i) {
    // debug-uses: only member addresses and stores count
    auto users = addresses[i].getUsers();
    for (Operation *user : users) {
      if (auto member = dyn_cast<cir::GetMemberOp>(user)) {
        if (member.getAddr() == addresses[i])
          addresses.push_back(member.getResult());
      } else if (auto element = dyn_cast<cir::GetElementOp>(user)) {
        if (element.getBase() == addresses[i])
          addresses.push_back(element.getResult());
      } else if (auto store = dyn_cast<cir::StoreOp>(user)) {
        if (i > 0 && store.getAddr() == addresses[i] &&
            cir::isArgumentMemory(store.getValue()))
          return true;
      }
    }
  }
  return false;
}

/// Whether no member access reaches `slot` and a `cir.copy` uses it.
static bool onlyCopiedWhole(Value slot) {
  bool copied = false;
  // debug-uses: only member accesses and copies count
  auto users = slot.getUsers();
  for (Operation *user : users) {
    if (isa<cir::GetMemberOp, cir::GetElementOp>(user))
      return false;
    if (isa<cir::CopyOp>(user))
      copied = true;
  }
  return copied;
}

/// Whether argument data reaches `slot`: a member store of a value an
/// argument reaches, or a `cir.copy` from memory an argument reaches, in
/// `slot` or in a local that a chain of `cir.copy`s, in either direction,
/// joins to it.
static bool argumentDataReaches(Value slot) {
  SmallVector<Value> locals{slot};
  llvm::SmallPtrSet<void *, 16> seen;
  seen.insert(slot.getAsOpaquePointer());
  for (unsigned i = 0; i < locals.size() && i < kMaxCopyJoinedLocals; ++i) {
    if (storesArgumentIntoMember(locals[i]))
      return true;
    auto users = locals[i].getUsers(); // debug-uses: only copies count
    for (Operation *user : users) {
      auto copy = dyn_cast<cir::CopyOp>(user);
      if (!copy)
        continue;
      Value other = copy.getDst() == locals[i] ? copy.getSrc() : copy.getDst();
      if (copy.getDst() == locals[i] && cir::isArgumentMemory(other))
        return true;
      if (other.getDefiningOp<cir::AllocaOp>() &&
          seen.insert(other.getAsOpaquePointer()).second)
        locals.push_back(other);
    }
  }
  return false;
}

SmallVector<DestructurableMemorySlot> cir::AllocaOp::getDestructurableSlots() {
  if (isDynamic())
    return {};
  // A local that only whole copies move would split into one copy per leaf
  // (a byte array into one copy per byte). Only argument data gains from such
  // a split: mem2reg can then take the argument's members out of memory.
  if (cir::activeSROARules().wholeCopySlices && onlyCopiedWhole(getResult()) &&
      !argumentDataReaches(getResult()))
    return {};
  auto type = dyn_cast<DestructurableTypeInterface>(getAllocaType());
  if (!type)
    return {};
  std::optional<DenseMap<Attribute, Type>> map = type.getSubelementIndexMap();
  if (!map)
    return {};
  return {DestructurableMemorySlot{{getResult(), getAllocaType()}, *map}};
}

DenseMap<Attribute, MemorySlot> cir::AllocaOp::destructure(
    const DestructurableMemorySlot &slot,
    const SmallPtrSetImpl<Attribute> &usedIndices, OpBuilder &builder,
    SmallVectorImpl<DestructurableAllocationOpInterface> &newAllocators) {
  assert(slot.ptr == getResult());
  builder.setInsertionPointAfter(*this);
  DataLayout dataLayout = DataLayout::closest(*this);
  Type aggregate = getAllocaType();
  auto type = cast<DestructurableTypeInterface>(aggregate);
  uint64_t alignment = getSlotAlignment(getResult(), aggregate, dataLayout);
  auto addrSpace = cast<cir::PointerType>(getType()).getAddrSpace();

  // In index order, so that the output does not depend on the set's order.
  SmallVector<uint64_t> indices;
  for (Attribute index : usedIndices)
    indices.push_back(cast<IntegerAttr>(index).getInt());
  llvm::sort(indices);

  Attribute debugVariable = (*this)->getAttr("cir.debug_local");
  DenseMap<Attribute, MemorySlot> subslots;
  for (uint64_t index : indices) {
    Attribute indexAttr = getSubelementIndex(getContext(), index);
    Type elemType = type.getTypeAtIndex(indexAttr);
    assert(elemType && "used index must exist");
    uint64_t offset = getSubelementOffset(aggregate, index, dataLayout);
    uint64_t subAlignment = std::max<uint64_t>(
        dataLayout.getTypeABIAlignment(elemType),
        llvm::commonAlignment(llvm::Align(alignment), offset).value());
    std::string member = isa<cir::RecordType>(aggregate)
                             ? getMemberName(getResult(), index)
                             : std::to_string(index);
    auto subslot = cir::AllocaOp::create(
        builder, getLoc(), cir::PointerType::get(elemType, addrSpace), elemType,
        (getName() + "." + member).str(),
        builder.getI64IntegerAttr(subAlignment));
    if (getInit())
      subslot.setInit(true);
    // A variable that the slot records describes its member's bits in the
    // member's slot. One whose expression computes a location is optimized
    // out.
    if (debugVariable)
      if (std::optional<Attribute> expression = getPieceExpression(
              getContext(), debugVariable,
              (*this)->getAttr("cir.debug_local_expr"), offset * 8,
              dataLayout.getTypeSizeInBits(elemType),
              dataLayout.getTypeSizeInBits(aggregate))) {
        subslot->setAttr("cir.debug_local", debugVariable);
        if (Attribute loc = (*this)->getAttr("cir.debug_local_loc"))
          subslot->setAttr("cir.debug_local_loc", loc);
        if (*expression)
          subslot->setAttr("cir.debug_local_expr", *expression);
      }
    // The slot's other variables (-fclangir-debug-info-at-cirgen's
    // `cir.debug_more_locals`, [variable, location, expression or unit]),
    // each the same way; the first that describes the member when the
    // slot's first variable does not takes its place.
    if (auto more =
            (*this)->getAttrOfType<ArrayAttr>("cir.debug_more_locals")) {
      SmallVector<Attribute> subMore;
      for (auto entry : more.getAsRange<ArrayAttr>()) {
        Attribute entryExpression =
            isa<UnitAttr>(entry[2]) ? Attribute() : entry[2];
        std::optional<Attribute> expression = getPieceExpression(
            getContext(), entry[0], entryExpression, offset * 8,
            dataLayout.getTypeSizeInBits(elemType),
            dataLayout.getTypeSizeInBits(aggregate));
        if (!expression)
          continue;
        if (!subslot->hasAttr("cir.debug_local")) {
          subslot->setAttr("cir.debug_local", entry[0]);
          subslot->setAttr("cir.debug_local_loc", entry[1]);
          if (*expression)
            subslot->setAttr("cir.debug_local_expr", *expression);
          continue;
        }
        subMore.push_back(ArrayAttr::get(
            getContext(),
            {entry[0], entry[1],
             *expression ? *expression
                         : Attribute(UnitAttr::get(getContext()))}));
      }
      if (!subMore.empty())
        subslot->setAttr("cir.debug_more_locals",
                         ArrayAttr::get(getContext(), subMore));
    }
    newAllocators.push_back(subslot);
    subslots.try_emplace(indexAttr, MemorySlot{subslot.getResult(), elemType});
  }
  return subslots;
}

std::optional<DestructurableAllocationOpInterface>
cir::AllocaOp::handleDestructuringComplete(const DestructurableMemorySlot &slot,
                                           OpBuilder &builder) {
  assert(slot.ptr == getResult());
  this->erase();
  return std::nullopt;
}

bool cir::GetMemberOp::canRewire(const DestructurableMemorySlot &slot,
                                 SmallPtrSetImpl<Attribute> &usedIndices,
                                 SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                                 const DataLayout &dataLayout) {
  if (getAddr() != slot.ptr || !isa<cir::RecordType>(slot.elemType))
    return false;
  Attribute index = getSubelementIndex(getContext(), getIndex());
  Type memberType = slot.subelementTypes.lookup(index);
  if (!memberType || getType().getPointee() != memberType)
    return false;
  usedIndices.insert(index);
  mustBeSafelyUsed.push_back({getResult(), memberType});
  return true;
}

/// Points the uses of `address`, a member's address in the slot, at the
/// member's own slot. Two addresses of one member then become one value, so
/// a copy between them copies the member onto itself: it does nothing and
/// goes.
static void rewireMemberAddress(Value address, Value subslot) {
  address.replaceAllUsesWith(subslot);
  // A self-copy uses the member's slot twice: collect it once.
  llvm::SmallSetVector<Operation *, 2> selfCopies;
  for (Operation *user : subslot.getUsers())
    if (auto copy = dyn_cast<cir::CopyOp>(user);
        copy && copy.getSrc() == copy.getDst() && !copy.getIsVolatile())
      selfCopies.insert(copy);
  for (Operation *copy : selfCopies)
    copy->erase();
}

DeletionKind cir::GetMemberOp::rewire(const DestructurableMemorySlot &slot,
                                      DenseMap<Attribute, MemorySlot> &subslots,
                                      OpBuilder &builder,
                                      const DataLayout &dataLayout) {
  const MemorySlot &subslot =
      subslots.at(getSubelementIndex(getContext(), getIndex()));
  rewireMemberAddress(getResult(), subslot.ptr);
  return DeletionKind::Delete;
}

LogicalResult cir::GetMemberOp::ensureOnlySafeAccesses(
    const MemorySlot &slot, SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  auto record = dyn_cast<cir::RecordType>(slot.elemType);
  if (getAddr() != slot.ptr || !record || record.isIncomplete() ||
      getIndex() >= record.getMembers().size())
    return failure();
  mustBeSafelyUsed.push_back({getResult(), getType().getPointee()});
  return success();
}

/// The constant index of `op`, if it has one.
static std::optional<uint64_t> getConstantIndex(cir::GetElementOp op) {
  auto constant = op.getIndex().getDefiningOp<cir::ConstantOp>();
  if (!constant)
    return std::nullopt;
  auto value = dyn_cast<cir::IntAttr>(constant.getValue());
  if (!value || value.getValue().isNegative() ||
      value.getValue().getActiveBits() > 63)
    return std::nullopt;
  return value.getValue().getZExtValue();
}

bool cir::GetElementOp::canRewire(const DestructurableMemorySlot &slot,
                                  SmallPtrSetImpl<Attribute> &usedIndices,
                                  SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                                  const DataLayout &dataLayout) {
  std::optional<uint64_t> constant = getConstantIndex(*this);
  if (getBase() != slot.ptr || !constant)
    return false;
  Attribute index = getSubelementIndex(getContext(), *constant);
  Type elemType = slot.subelementTypes.lookup(index);
  if (!elemType)
    return false;
  usedIndices.insert(index);
  mustBeSafelyUsed.push_back({getResult(), elemType});
  return true;
}

DeletionKind
cir::GetElementOp::rewire(const DestructurableMemorySlot &slot,
                          DenseMap<Attribute, MemorySlot> &subslots,
                          OpBuilder &builder, const DataLayout &dataLayout) {
  const MemorySlot &subslot =
      subslots.at(getSubelementIndex(getContext(), *getConstantIndex(*this)));
  rewireMemberAddress(getResult(), subslot.ptr);
  return DeletionKind::Delete;
}

LogicalResult cir::GetElementOp::ensureOnlySafeAccesses(
    const MemorySlot &slot, SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  auto array = dyn_cast<cir::ArrayType>(slot.elemType);
  std::optional<uint64_t> constant = getConstantIndex(*this);
  if (getBase() != slot.ptr || !array || !constant ||
      *constant >= array.getSize())
    return failure();
  mustBeSafelyUsed.push_back({getResult(), array.getElementType()});
  return success();
}

LogicalResult cir::LoadOp::ensureOnlySafeAccesses(
    const MemorySlot &slot, SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  return success(getAddr() != slot.ptr || getType() == slot.elemType);
}

LogicalResult cir::StoreOp::ensureOnlySafeAccesses(
    const MemorySlot &slot, SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  // Storing the slot's address lets it escape.
  if (getValue() == slot.ptr)
    return failure();
  return success(getAddr() != slot.ptr ||
                 getValue().getType() == slot.elemType);
}

LogicalResult cir::CopyOp::ensureOnlySafeAccesses(
    const MemorySlot &slot, SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  return success(getType().getPointee() == slot.elemType);
}

bool cir::CopyOp::canRewire(const DestructurableMemorySlot &slot,
                            SmallPtrSetImpl<Attribute> &usedIndices,
                            SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                            const DataLayout &dataLayout) {
  if (getIsVolatile() || getSrc() == getDst() ||
      getType().getPointee() != slot.elemType ||
      cast<cir::PointerType>(getDst().getType()).getPointee() != slot.elemType)
    return false;
  // A copy out of the slot copies every byte of it, as zero under
  // -ftrivial-auto-var-init. One copy per member would leave the
  // destination's gap bytes as they were, and mem2reg may turn a member's
  // copy into a typed store that skips that member's own padding or storage.
  // So the slot splits for a copy out only if a typed store of it writes
  // every byte.
  if (getSrc() == slot.ptr && !storesEveryByte(slot.elemType, dataLayout))
    return false;
  return useAllSubelements(slot, usedIndices);
}

/// `address`, a pointer to a `bool`, as a pointer to its byte.
static Value toBytePointer(OpBuilder &builder, Location loc, Value address) {
  auto pointer = cast<cir::PointerType>(address.getType());
  auto byteType =
      cir::IntType::get(builder.getContext(), 8, /*isSigned=*/false);
  return cir::CastOp::create(
      builder, loc, cir::PointerType::get(byteType, pointer.getAddrSpace()),
      cir::CastKind::bitcast, address);
}

DeletionKind cir::CopyOp::rewire(const DestructurableMemorySlot &slot,
                                 DenseMap<Attribute, MemorySlot> &subslots,
                                 OpBuilder &builder,
                                 const DataLayout &dataLayout) {
  bool intoSlot = getDst() == slot.ptr;
  Value other = intoSlot ? getSrc() : getDst();
  std::optional<uint64_t> otherAlignment =
      intoSlot ? getSrcAlignment() : getDstAlignment();
  uint64_t baseAlignment = otherAlignment
                               ? std::max<uint64_t>(*otherAlignment, 1)
                               : dataLayout.getTypeABIAlignment(slot.elemType);
  builder.setInsertionPoint(*this);
  for (auto &[index, subslot] : sortedSubslots(subslots)) {
    Value member =
        createSubelementAddress(builder, getLoc(), other, slot.ptr,
                                slot.elemType, index, subslot.elemType);
    uint64_t offset = getSubelementOffset(slot.elemType, index, dataLayout);
    IntegerAttr memberAlignment = builder.getI64IntegerAttr(
        llvm::commonAlignment(llvm::Align(baseAlignment), offset).value());
    IntegerAttr subslotAlignment = builder.getI64IntegerAttr(
        getSlotAlignment(subslot.ptr, subslot.elemType, dataLayout));
    // A `bool` moves as its byte, as the copy moved it. Copied as a `bool`,
    // its slot would be promoted, and a `!cir.bool` load or store makes a
    // byte other than 0 or 1 one of them. A load and a store through byte
    // pointers keep the slot in memory, where the byte stays as it is.
    if (isa<cir::BoolType>(subslot.elemType)) {
      Value src =
          toBytePointer(builder, getLoc(), intoSlot ? member : subslot.ptr);
      Value dst =
          toBytePointer(builder, getLoc(), intoSlot ? subslot.ptr : member);
      auto byte = cir::LoadOp::create(
          builder, getLoc(), cast<cir::PointerType>(src.getType()).getPointee(),
          src, /*isDeref=*/false, /*is_volatile=*/false,
          /*is_nontemporal=*/false,
          intoSlot ? memberAlignment : subslotAlignment,
          cir::SyncScopeKindAttr(), cir::MemOrderAttr(), cir::TBAAAttr());
      cir::StoreOp::create(builder, getLoc(), byte, dst, /*isVolatile=*/false,
                           /*is_nontemporal=*/false,
                           intoSlot ? subslotAlignment : memberAlignment,
                           cir::SyncScopeKindAttr(), cir::MemOrderAttr(),
                           cir::TBAAAttr());
      continue;
    }
    cir::CopyOp::create(builder, getLoc(), intoSlot ? subslot.ptr : member,
                        intoSlot ? member : subslot.ptr,
                        /*isVolatile=*/false,
                        intoSlot ? subslotAlignment : memberAlignment,
                        intoSlot ? memberAlignment : subslotAlignment);
  }
  return DeletionKind::Delete;
}

/// The memset that sets every byte of `slot` to zero through `cast`, if
/// `cast` is the bitcast that feeds only such a memset.
static cir::MemSetOp getZeroingMemset(cir::CastOp cast,
                                      const DestructurableMemorySlot &slot,
                                      const DataLayout &dataLayout) {
  if (cast.getKind() != cir::CastKind::bitcast || cast.getSrc() != slot.ptr ||
      !cast.getResult().hasOneUse())
    return {};
  auto memset = dyn_cast<cir::MemSetOp>(*cast.getResult().user_begin());
  if (!memset || memset.getDst() != cast.getResult())
    return {};
  auto len = memset.getLen().getDefiningOp<cir::ConstantOp>();
  auto val = memset.getVal().getDefiningOp<cir::ConstantOp>();
  if (!len || !val)
    return {};
  auto lenAttr = dyn_cast<cir::IntAttr>(len.getValue());
  auto valAttr = dyn_cast<cir::IntAttr>(val.getValue());
  if (!lenAttr || !valAttr || !valAttr.getValue().isZero() ||
      lenAttr.getValue() != dataLayout.getTypeSize(slot.elemType))
    return {};
  return memset;
}

bool cir::CastOp::canRewire(const DestructurableMemorySlot &slot,
                            SmallPtrSetImpl<Attribute> &usedIndices,
                            SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                            const DataLayout &dataLayout) {
  if (!getZeroingMemset(*this, slot, dataLayout))
    return false;
  for (auto &[index, type] : slot.subelementTypes)
    if (!getZeroAttr(type))
      return false;
  return useAllSubelements(slot, usedIndices);
}

DeletionKind cir::CastOp::rewire(const DestructurableMemorySlot &slot,
                                 DenseMap<Attribute, MemorySlot> &subslots,
                                 OpBuilder &builder,
                                 const DataLayout &dataLayout) {
  // SROA also rewires a bitcast that it took as a blocking use, which
  // forwarded its uses (see canUsesBeRemoved): those users are gone, and so
  // is the bitcast.
  cir::MemSetOp memset = getZeroingMemset(*this, slot, dataLayout);
  if (!memset)
    return DeletionKind::Delete;
  // A memset to zero of the whole slot stores zero in each member. A member
  // that a typed store would not cover byte for byte (a union, a record with
  // padding, a 3-element vector) gets a memset of its own storage instead.
  // That memset writes the member's subslot, a separate alloca of the
  // member's type (AllocaOp::destructure), which LLVM allocates at the
  // type's storage size, so it stays inside that alloca even when the
  // member sits in a packed record. The gaps between members, which no
  // member reaches, are not set: a copy out of a slot with gaps keeps it
  // whole (CopyOp::canRewire).
  builder.setInsertionPoint(memset);
  for (auto &[index, subslot] : sortedSubslots(subslots)) {
    Location loc = memset.getLoc();
    if (!storesEveryByte(subslot.elemType, dataLayout)) {
      auto subslotPtr = cast<cir::PointerType>(subslot.ptr.getType());
      auto voidPtr = cir::PointerType::get(
          cir::VoidType::get(builder.getContext()), subslotPtr.getAddrSpace());
      Value dst = cir::CastOp::create(builder, loc, voidPtr,
                                      cir::CastKind::bitcast, subslot.ptr);
      Value len = cir::ConstantOp::create(
          builder, loc,
          cir::IntAttr::get(memset.getLen().getType(),
                            getAllocSize(subslot.elemType, dataLayout)));
      Value zero = cir::ConstantOp::create(
          builder, loc, cir::IntAttr::get(memset.getVal().getType(), 0));
      auto memberMemset = cir::MemSetOp::create(builder, loc, dst, zero, len);
      memberMemset->setAttr("cir.dst_align",
                            builder.getI64IntegerAttr(getSlotAlignment(
                                subslot.ptr, subslot.elemType, dataLayout)));
      continue;
    }
    Value zero =
        cir::ConstantOp::create(builder, loc, getZeroAttr(subslot.elemType));
    cir::StoreOp::create(builder, loc, zero, subslot.ptr,
                         /*isVolatile=*/false, /*isNontemporal=*/false,
                         /*alignment=*/IntegerAttr(),
                         /*syncScope=*/cir::SyncScopeKindAttr(),
                         /*memOrder=*/cir::MemOrderAttr(), cir::TBAAAttr());
  }
  // The memset is this cast's only user and no accessor of the slot.
  memset->erase();
  return DeletionKind::Delete;
}

bool cir::DebugDeclareOp::canRewire(
    const DestructurableMemorySlot &slot,
    SmallPtrSetImpl<Attribute> &usedIndices,
    SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  return getAddr() == slot.ptr;
}

DeletionKind
cir::DebugDeclareOp::rewire(const DestructurableMemorySlot &slot,
                            DenseMap<Attribute, MemorySlot> &subslots,
                            OpBuilder &builder, const DataLayout &dataLayout) {
  // SROA also rewires a declare that it took as a blocking use, through a
  // bitcast of the slot or a member's address. One on a member's address
  // goes, as when the slot is promoted.
  if (lookThroughBitcasts(getAddr()) != slot.ptr)
    return DeletionKind::Delete;
  // The variable lives in its members' slots, one fragment in each. One
  // whose expression computes a location is optimized out.
  builder.setInsertionPoint(*this);
  uint64_t slotSizeInBits = dataLayout.getTypeSizeInBits(slot.elemType);
  for (auto &[index, subslot] : sortedSubslots(subslots)) {
    std::optional<Attribute> expression = getPieceExpression(
        getContext(), getVarInfo(), getLocationExprAttr(),
        getSubelementOffset(slot.elemType, index, dataLayout) * 8,
        dataLayout.getTypeSizeInBits(subslot.elemType), slotSizeInBits);
    if (!expression)
      continue;
    cir::DebugDeclareOp::create(builder, getLoc(), subslot.ptr, getVarInfo(),
                                *expression);
  }
  return DeletionKind::Delete;
}

bool cir::DebugValueOp::canRewire(const DestructurableMemorySlot &slot,
                                  SmallPtrSetImpl<Attribute> &usedIndices,
                                  SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                                  const DataLayout &dataLayout) {
  return getValue() == slot.ptr;
}

DeletionKind
cir::DebugValueOp::rewire(const DestructurableMemorySlot &slot,
                          DenseMap<Attribute, MemorySlot> &subslots,
                          OpBuilder &builder, const DataLayout &dataLayout) {
  // A pointer variable that held the slot's address, or a member's, is
  // optimized out from here.
  builder.setInsertionPoint(*this);
  getValueMutable().assign(cir::ConstantOp::create(
      builder, getLoc(), cir::PoisonAttr::get(getValue().getType())));
  return DeletionKind::Keep;
}

/// Marks the lifetime of each member's slot where `op` marked the slot's.
template <typename MarkerOp>
static DeletionKind
rewireLifetimeMarker(MarkerOp op, const DestructurableMemorySlot &slot,
                     DenseMap<Attribute, MemorySlot> &subslots,
                     OpBuilder &builder) {
  // SROA also rewires a marker that it took as a blocking use, through a
  // bitcast of the slot or a member's address. One on a member's address
  // goes, as when the slot is promoted.
  if (lookThroughBitcasts(op.getAddr()) != slot.ptr)
    return DeletionKind::Delete;
  builder.setInsertionPoint(op);
  for (auto &[index, subslot] : sortedSubslots(subslots))
    MarkerOp::create(builder, op.getLoc(), subslot.ptr);
  return DeletionKind::Delete;
}

bool cir::LifetimeStartOp::canRewire(
    const DestructurableMemorySlot &slot,
    SmallPtrSetImpl<Attribute> &usedIndices,
    SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  return getAddr() == slot.ptr;
}

DeletionKind
cir::LifetimeStartOp::rewire(const DestructurableMemorySlot &slot,
                             DenseMap<Attribute, MemorySlot> &subslots,
                             OpBuilder &builder, const DataLayout &dataLayout) {
  return rewireLifetimeMarker(*this, slot, subslots, builder);
}

bool cir::LifetimeEndOp::canRewire(
    const DestructurableMemorySlot &slot,
    SmallPtrSetImpl<Attribute> &usedIndices,
    SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
    const DataLayout &dataLayout) {
  return getAddr() == slot.ptr;
}

DeletionKind
cir::LifetimeEndOp::rewire(const DestructurableMemorySlot &slot,
                           DenseMap<Attribute, MemorySlot> &subslots,
                           OpBuilder &builder, const DataLayout &dataLayout) {
  return rewireLifetimeMarker(*this, slot, subslots, builder);
}

//===----------------------------------------------------------------------===//
// Whole-record loads and stores that only move a value between memory
//===----------------------------------------------------------------------===//
//
// A whole load of the slot splits when its value only goes to stores into
// other memory and to `cir.extract_member`; a whole store into the slot
// splits when it stores a value loaded from other memory or a constant. No
// record value that reaches a call, a return or an argument is split, so
// CallConvLowering, which coerces such values through slots, sees the same
// slots as before.

/// Whether `op` is a plain access: not volatile, atomic or nontemporal.
template <typename AccessOp> static bool isPlainAccess(AccessOp op) {
  return !op.getIsVolatile() && !op.getMemOrder() && !op.getIsNontemporal();
}

/// The alignment of member `index` of the aggregate that a plain access with
/// `alignment` reaches.
static IntegerAttr getMemberAccessAlignment(OpBuilder &builder,
                                            std::optional<uint64_t> alignment,
                                            Type aggregate, uint64_t index,
                                            const DataLayout &dataLayout) {
  uint64_t base = alignment ? std::max<uint64_t>(*alignment, 1)
                            : dataLayout.getTypeABIAlignment(aggregate);
  uint64_t offset = getSubelementOffset(aggregate, index, dataLayout);
  return builder.getI64IntegerAttr(
      llvm::commonAlignment(llvm::Align(base), offset).value());
}

static cir::LoadOp createPlainLoad(OpBuilder &builder, Location loc, Type type,
                                   Value addr, IntegerAttr alignment) {
  return cir::LoadOp::create(builder, loc, type, addr, /*isDeref=*/false,
                             /*is_volatile=*/false, /*is_nontemporal=*/false,
                             alignment, cir::SyncScopeKindAttr(),
                             cir::MemOrderAttr(), cir::TBAAAttr());
}

static void createPlainStore(OpBuilder &builder, Location loc, Value value,
                             Value addr, IntegerAttr alignment) {
  cir::StoreOp::create(builder, loc, value, addr, /*isVolatile=*/false,
                       /*isNontemporal=*/false, alignment,
                       cir::SyncScopeKindAttr(), cir::MemOrderAttr(),
                       cir::TBAAAttr());
}

/// Whether every use of the value of `load`, a whole load of `slot`, is a
/// plain store of it into other memory or a `cir.extract_member`.
static bool onlyMovesBetweenMemory(cir::LoadOp load,
                                   const DestructurableMemorySlot &slot) {
  for (Operation *user : load.getResult().getUsers()) {
    if (auto extract = dyn_cast<cir::ExtractMemberOp>(user))
      continue;
    auto store = dyn_cast<cir::StoreOp>(user);
    if (!store || store.getValue() != load.getResult() ||
        store.getAddr() == slot.ptr || !isPlainAccess(store))
      return false;
  }
  return true;
}

bool cir::LoadOp::canRewire(const DestructurableMemorySlot &slot,
                            SmallPtrSetImpl<Attribute> &usedIndices,
                            SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                            const DataLayout &dataLayout) {
  if (getAddr() != slot.ptr || getType() != slot.elemType ||
      !isPlainAccess(*this) || !onlyMovesBetweenMemory(*this, slot))
    return false;
  return useAllSubelements(slot, usedIndices);
}

DeletionKind cir::LoadOp::rewire(const DestructurableMemorySlot &slot,
                                 DenseMap<Attribute, MemorySlot> &subslots,
                                 OpBuilder &builder,
                                 const DataLayout &dataLayout) {
  // Each member's value, read where the whole load read it.
  builder.setInsertionPoint(*this);
  SmallVector<std::pair<uint64_t, Value>> members;
  for (auto &[index, subslot] : sortedSubslots(subslots))
    members.push_back(
        {index, createPlainLoad(builder, getLoc(), subslot.elemType,
                                subslot.ptr, IntegerAttr())});
  // The users are this load's own; SROA does not track them.
  for (Operation *user : llvm::make_early_inc_range(getResult().getUsers())) {
    if (auto extract = dyn_cast<cir::ExtractMemberOp>(user)) {
      extract.getResult().replaceAllUsesWith(
          llvm::find_if(members, [&](auto &m) {
            return m.first == extract.getIndex();
          })->second);
      extract->erase();
      continue;
    }
    auto store = cast<cir::StoreOp>(user);
    builder.setInsertionPoint(store);
    for (auto &[index, value] : members) {
      Value member = createSubelementAddress(
          builder, store.getLoc(), store.getAddr(), slot.ptr, slot.elemType,
          index, value.getType());
      createPlainStore(builder, store.getLoc(), value, member,
                       getMemberAccessAlignment(builder, store.getAlignment(),
                                                slot.elemType, index,
                                                dataLayout));
    }
    store->erase();
  }
  return DeletionKind::Delete;
}

/// The member values of the constant `value`, or none.
static std::optional<SmallVector<TypedAttr>>
getConstantMembers(Value value, const DestructurableMemorySlot &slot) {
  auto constant = value.getDefiningOp<cir::ConstantOp>();
  if (!constant)
    return std::nullopt;
  SmallVector<std::pair<uint64_t, Type>> types;
  for (auto &[index, type] : slot.subelementTypes)
    types.push_back({uint64_t(cast<IntegerAttr>(index).getInt()), type});
  llvm::sort(types, [](auto &a, auto &b) { return a.first < b.first; });
  SmallVector<TypedAttr> members;
  Attribute attr = constant.getValue();
  for (auto &[index, type] : types) {
    TypedAttr member;
    if (isa<cir::ZeroAttr>(attr))
      member = getZeroAttr(type);
    else if (isa<cir::UndefAttr>(attr))
      member = cir::UndefAttr::get(type);
    else if (auto record = dyn_cast<cir::ConstRecordAttr>(attr)) {
      if (index < record.getMembers().size())
        member = dyn_cast<TypedAttr>(record.getMembers()[index]);
    }
    if (!member || member.getType() != type)
      return std::nullopt;
    members.push_back(member);
  }
  return members;
}

bool cir::StoreOp::canRewire(const DestructurableMemorySlot &slot,
                             SmallPtrSetImpl<Attribute> &usedIndices,
                             SmallVectorImpl<MemorySlot> &mustBeSafelyUsed,
                             const DataLayout &dataLayout) {
  if (getAddr() != slot.ptr || getValue() == slot.ptr ||
      getValue().getType() != slot.elemType || !isPlainAccess(*this))
    return false;
  // A value loaded from other memory, or a constant. A call result or an
  // argument is not split.
  auto load = getValue().getDefiningOp<cir::LoadOp>();
  bool fromMemory = load && load.getAddr() != slot.ptr && isPlainAccess(load);
  if (!fromMemory && !getConstantMembers(getValue(), slot))
    return false;
  return useAllSubelements(slot, usedIndices);
}

DeletionKind cir::StoreOp::rewire(const DestructurableMemorySlot &slot,
                                  DenseMap<Attribute, MemorySlot> &subslots,
                                  OpBuilder &builder,
                                  const DataLayout &dataLayout) {
  SmallVector<std::pair<uint64_t, MemorySlot>> sorted =
      sortedSubslots(subslots);
  SmallVector<Value> values;
  if (auto load = getValue().getDefiningOp<cir::LoadOp>()) {
    // Each member's value, read where the whole load read it. The whole
    // load stays for its other uses, or goes away as dead code.
    builder.setInsertionPoint(load);
    for (auto &[index, subslot] : sorted) {
      Value member = createSubelementAddress(
          builder, load.getLoc(), load.getAddr(), slot.ptr, slot.elemType,
          index, subslot.elemType);
      values.push_back(createPlainLoad(
          builder, load.getLoc(), subslot.elemType, member,
          getMemberAccessAlignment(builder, load.getAlignment(), slot.elemType,
                                   index, dataLayout)));
    }
  } else {
    builder.setInsertionPoint(*this);
    std::optional<SmallVector<TypedAttr>> members =
        getConstantMembers(getValue(), slot);
    // Only the used members have a slot.
    SmallVector<std::pair<uint64_t, Type>> types;
    for (auto &[index, type] : slot.subelementTypes)
      types.push_back({uint64_t(cast<IntegerAttr>(index).getInt()), type});
    llvm::sort(types, [](auto &a, auto &b) { return a.first < b.first; });
    for (auto &[index, subslot] : sorted) {
      auto it = llvm::find_if(types, [&](auto &t) { return t.first == index; });
      values.push_back(cir::ConstantOp::create(builder, getLoc(),
                                               (*members)[it - types.begin()]));
    }
  }
  builder.setInsertionPoint(*this);
  for (auto [entry, value] : llvm::zip(sorted, values))
    createPlainStore(builder, getLoc(), value, entry.second.ptr, IntegerAttr());
  return DeletionKind::Delete;
}
