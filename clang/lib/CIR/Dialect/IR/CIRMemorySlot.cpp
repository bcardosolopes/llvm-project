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

#include "clang/CIR/Dialect/IR/CIRDialect.h"

using namespace mlir;

/// Conditions the deletion of the operation to the removal of all its uses.
static bool forwardToUsers(Operation *op,
                           SmallVectorImpl<OpOperand *> &newBlockingUses) {
  for (Value result : op->getResults())
    for (OpOperand &use : result.getUses())
      newBlockingUses.push_back(&use);
  return true;
}

//===----------------------------------------------------------------------===//
// Interfaces for AllocaOp
//===----------------------------------------------------------------------===//

llvm::SmallVector<MemorySlot> cir::AllocaOp::getPromotableSlots() {
  return {MemorySlot{getResult(), getAllocaType()}};
}

Value cir::AllocaOp::getDefaultValue(const MemorySlot &slot,
                                     OpBuilder &builder) {
  return cir::ConstantOp::create(builder, getLoc(),
                                 cir::UndefAttr::get(slot.valueType));
}

void cir::AllocaOp::handleBlockArgument(const MemorySlot &slot,
                                        BlockArgument argument,
                                        OpBuilder &builder) {}

std::optional<PromotableAllocationOpInterface>
cir::AllocaOp::handlePromotionComplete(const MemorySlot &slot,
                                       Value defaultValue, OpBuilder &builder) {
  if (defaultValue && defaultValue.use_empty())
    defaultValue.getDefiningOp()->erase();
  this->erase();
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// Interfaces for LoadOp
//===----------------------------------------------------------------------===//

bool cir::LoadOp::loadsFrom(const MemorySlot &slot) {
  return getAddr() == slot.ptr;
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
  if (blockingUses.size() != 1)
    return false;

  if (isVolatileOrAtomic())
    return false;

  Value blockingUse = (*blockingUses.begin())->get();
  return blockingUse == slot.ptr && getAddr() == slot.ptr &&
         getType() == slot.valueType;
}

DeletionKind cir::LoadOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, Value reachingDefinition,
    const DataLayout &dataLayout) {
  getResult().replaceAllUsesWith(reachingDefinition);
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Interfaces for StoreOp
//===----------------------------------------------------------------------===//

bool cir::StoreOp::loadsFrom(const MemorySlot &slot) { return false; }

bool cir::StoreOp::storesTo(const MemorySlot &slot) {
  return getAddr() == slot.ptr;
}

Value cir::StoreOp::getStored(const MemorySlot &slot, OpBuilder &builder,
                              Value reachingDef, const DataLayout &dataLayout) {
  return getValue();
}

bool cir::StoreOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  if (blockingUses.size() != 1)
    return false;

  if (isVolatileOrAtomic())
    return false;

  Value blockingUse = (*blockingUses.begin())->get();
  return blockingUse == slot.ptr && getAddr() == slot.ptr &&
         getValue() != slot.ptr && slot.valueType == getValue().getType();
}

DeletionKind cir::StoreOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, Value reachingDefinition,
    const DataLayout &dataLayout) {
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Interfaces for CopyOp
//===----------------------------------------------------------------------===//

bool cir::CopyOp::loadsFrom(const MemorySlot &slot) {
  return getSrc() == slot.ptr;
}

bool cir::CopyOp::storesTo(const MemorySlot &slot) {
  return getDst() == slot.ptr;
}

Value cir::CopyOp::getStored(const MemorySlot &slot, OpBuilder &builder,
                             Value reachingDef, const DataLayout &dataLayout) {
  return cir::LoadOp::create(builder, getLoc(), slot.valueType, getSrc(),
                             /*isDeref=*/false, /*is_volatile=*/false,
                             /*is_nontemporal=*/false, getSrcAlignmentAttr(),
                             /*sync_scope=*/cir::SyncScopeKindAttr(),
                             /*mem_order=*/cir::MemOrderAttr(),
                             /*invariant=*/false, /*tbaa=*/{});
}

DeletionKind cir::CopyOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, mlir::Value reachingDefinition,
    const DataLayout &dataLayout) {
  if (loadsFrom(slot))
    cir::StoreOp::create(builder, getLoc(), reachingDefinition, getDst(),
                         /*is_volatile=*/false,
                         /*is_nontemporal=*/false, getDstAlignmentAttr(),
                         /*sync_scope=*/cir::SyncScopeKindAttr(),
                         /*mem-order=*/cir::MemOrderAttr(), /*tbaa=*/{});
  return DeletionKind::Delete;
}

// Whether the type holds a union by value; only structs and arrays can.
static bool containsUnion(mlir::Type ty) {
  if (mlir::isa<cir::UnionType>(ty))
    return true;
  if (auto structTy = mlir::dyn_cast<cir::StructType>(ty))
    return llvm::any_of(structTy.getMembers(), containsUnion);
  if (auto arrayTy = mlir::dyn_cast<cir::ArrayType>(ty))
    return containsUnion(arrayTy.getElementType());
  return false;
}

bool cir::CopyOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  // loadsFrom/storesTo only recognize the slot pointer itself, so a copy
  // through a cast exposing no alias would be erased without its effect.
  if (blockingUses.size() != 1 || (*blockingUses.begin())->get() != slot.ptr)
    return false;

  // Volatile copies must stay in memory, like volatile loads and stores.
  if (getIsVolatile())
    return false;

  // A union lowers to one member plus padding: a typed load or store of the
  // value would drop bytes another member keeps in that padding.
  if (containsUnion(slot.valueType))
    return false;

  return getCopySizeInBytes(dataLayout) ==
         dataLayout.getTypeSize(slot.valueType);
}

//===----------------------------------------------------------------------===//
// Interfaces for MatrixColumnMajorLoadOp
//===----------------------------------------------------------------------===//

bool cir::MatrixColumnMajorLoadOp::loadsFrom(const MemorySlot &slot) {
  return getValue() == slot.ptr;
}

bool cir::MatrixColumnMajorLoadOp::storesTo(const MemorySlot &slot) {
  return false;
}

Value cir::MatrixColumnMajorLoadOp::getStored(const MemorySlot &slot,
                                              OpBuilder &builder,
                                              Value reachingDef,
                                              const DataLayout &dataLayout) {
  llvm_unreachable("getStored should not be called on MatrixColumnMajorLoadOp");
}

bool cir::MatrixColumnMajorLoadOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  if (blockingUses.size() != 1)
    return false;

  // Volatile load should not be removed.
  if (getIsVolatile())
    return false;

  Value blockingUse = (*blockingUses.begin())->get();
  return blockingUse == slot.ptr && getValue() == slot.ptr &&
         getType() == slot.valueType;
}

DeletionKind cir::MatrixColumnMajorLoadOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, Value reachingDefinition,
    const DataLayout &dataLayout) {
  getResult().replaceAllUsesWith(reachingDefinition);
  return DeletionKind::Delete;
}

//===----------------------------------------------------------------------===//
// Interfaces for MatrixColumnMajorStoreOp
//===----------------------------------------------------------------------===//

bool cir::MatrixColumnMajorStoreOp::loadsFrom(const MemorySlot &slot) {
  return false;
}

bool cir::MatrixColumnMajorStoreOp::storesTo(const MemorySlot &slot) {
  return getValue() == slot.ptr;
}

Value cir::MatrixColumnMajorStoreOp::getStored(const MemorySlot &slot,
                                               OpBuilder &builder,
                                               Value reachingDef,
                                               const DataLayout &dataLayout) {
  return getMatrix();
}

bool cir::MatrixColumnMajorStoreOp::canUsesBeRemoved(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    SmallVectorImpl<OpOperand *> &newBlockingUses,
    const DataLayout &dataLayout) {
  if (blockingUses.size() != 1)
    return false;

  // Volatile store should not be removed.
  if (getIsVolatile())
    return false;

  Value blockingUse = (*blockingUses.begin())->get();
  return blockingUse == slot.ptr && getValue() == slot.ptr &&
         getValue() != slot.ptr && slot.valueType == getValue().getType();
}

DeletionKind cir::MatrixColumnMajorStoreOp::removeBlockingUses(
    const MemorySlot &slot, const SmallPtrSetImpl<OpOperand *> &blockingUses,
    OpBuilder &builder, Value reachingDefinition,
    const DataLayout &dataLayout) {
  return DeletionKind::Delete;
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

namespace {
/// A non-record value at some byte offset of a value.
struct ValueLeaf {
  uint64_t offset;
  mlir::Type type;
};
} // namespace

/// Members holding no bytes (zero-width bit-fields, empty records, zero-length
/// arrays) have no leaves.
static bool isZeroSized(mlir::Type member, const DataLayout &dataLayout) {
  return dataLayout.getTypeSize(member) == 0;
}

/// Flattens \p ty into the leaves holding its bytes, in member order. Fails on
/// types that cannot be moved as values, and on unions, as for copies.
static bool collectLeaves(mlir::Type ty, uint64_t offset,
                          const DataLayout &dataLayout,
                          SmallVectorImpl<ValueLeaf> &leaves) {
  if (auto structTy = mlir::dyn_cast<cir::StructType>(ty)) {
    if (structTy.isIncomplete())
      return false;
    for (auto [idx, member] : llvm::enumerate(structTy.getMembers())) {
      if (isZeroSized(member, dataLayout))
        continue;
      if (!collectLeaves(member,
                         offset + structTy.getElementOffset(dataLayout, idx),
                         dataLayout, leaves))
        return false;
    }
    return true;
  }
  if (containsUnion(ty) ||
      !mlir::isa<cir::IntType, cir::BoolType, cir::FPTypeInterface,
                 cir::PointerType, cir::VectorType, cir::ComplexType,
                 cir::ArrayType>(ty))
    return false;
  leaves.push_back({offset, ty});
  return true;
}

/// Whether every bit of \p ty's storage is part of its value, so a value
/// bitcast to another such type of the same size is exact.
static bool isBitCastableScalar(mlir::Type ty, const DataLayout &dataLayout) {
  mlir::Type elt = ty;
  uint64_t count = 1;
  if (auto vecTy = mlir::dyn_cast<cir::VectorType>(ty)) {
    if (vecTy.isScalable())
      return false;
    elt = vecTy.getElementType();
    count = vecTy.getFixedSize();
  }
  uint64_t bits;
  if (auto intTy = mlir::dyn_cast<cir::IntType>(elt))
    bits = intTy.getWidth();
  else if (auto fpTy = mlir::dyn_cast<cir::FPTypeInterface>(elt))
    bits = fpTy.getWidth();
  else
    return false;
  return bits * count == dataLayout.getTypeSize(ty) * 8;
}

/// Whether a value bitcast converts leaf \p a to leaf \p b exactly.
static bool areLeavesCompatible(mlir::Type a, mlir::Type b,
                                const DataLayout &dataLayout) {
  if (a == b)
    return true;
  auto ptrA = mlir::dyn_cast<cir::PointerType>(a);
  auto ptrB = mlir::dyn_cast<cir::PointerType>(b);
  if (ptrA || ptrB)
    return ptrA && ptrB && ptrA.getAddrSpace() == ptrB.getAddrSpace();
  return isBitCastableScalar(a, dataLayout) &&
         isBitCastableScalar(b, dataLayout) &&
         dataLayout.getTypeSize(a) == dataLayout.getTypeSize(b);
}

/// Whether a value of type \p from converts exactly to \p to by moving each
/// leaf to the leaf at the same offset, bitcasting it if needed.
static bool areLayoutCompatible(mlir::Type from, mlir::Type to,
                                const DataLayout &dataLayout) {
  if (from == to)
    return true;
  SmallVector<ValueLeaf> fromLeaves, toLeaves;
  if (!collectLeaves(from, 0, dataLayout, fromLeaves) ||
      !collectLeaves(to, 0, dataLayout, toLeaves) ||
      fromLeaves.size() != toLeaves.size() ||
      dataLayout.getTypeSize(from) != dataLayout.getTypeSize(to))
    return false;
  for (auto [a, b] : llvm::zip_equal(fromLeaves, toLeaves))
    if (a.offset != b.offset ||
        !areLeavesCompatible(a.type, b.type, dataLayout))
      return false;
  return true;
}

static void extractLeaves(OpBuilder &builder, Location loc, Value value,
                          const DataLayout &dataLayout,
                          SmallVectorImpl<Value> &leaves) {
  auto structTy = mlir::dyn_cast<cir::StructType>(value.getType());
  if (!structTy) {
    leaves.push_back(value);
    return;
  }
  for (auto [idx, member] : llvm::enumerate(structTy.getMembers()))
    if (!isZeroSized(member, dataLayout))
      extractLeaves(builder, loc,
                    cir::ExtractMemberOp::create(builder, loc, value, idx),
                    dataLayout, leaves);
}

static Value buildFromLeaves(OpBuilder &builder, Location loc, mlir::Type ty,
                             const DataLayout &dataLayout,
                             ArrayRef<Value> &leaves) {
  auto structTy = mlir::dyn_cast<cir::StructType>(ty);
  if (!structTy) {
    Value leaf = leaves.front();
    leaves = leaves.drop_front();
    if (leaf.getType() == ty)
      return leaf;
    bool signOnly =
        mlir::isa<cir::IntType>(ty) && mlir::isa<cir::IntType>(leaf.getType());
    return cir::CastOp::create(
        builder, loc, ty,
        signOnly ? cir::CastKind::integral : cir::CastKind::bitcast, leaf);
  }
  // Every byte outside the leaves belongs to no value, so undef is exact.
  Value result =
      cir::ConstantOp::create(builder, loc, cir::UndefAttr::get(structTy));
  for (auto [idx, member] : llvm::enumerate(structTy.getMembers()))
    if (!isZeroSized(member, dataLayout))
      result = cir::InsertMemberOp::create(
          builder, loc, result, idx,
          buildFromLeaves(builder, loc, member, dataLayout, leaves));
  return result;
}

static Value convertLayoutCompatible(OpBuilder &builder, Operation *op,
                                     Value value, mlir::Type to) {
  if (value.getType() == to)
    return value;
  Location loc = op->getLoc();
  // Mem2reg projects the slot's undef default eagerly; keep that cheap.
  if (auto cst = value.getDefiningOp<cir::ConstantOp>();
      cst && mlir::isa<cir::UndefAttr>(cst.getValue()))
    return cir::ConstantOp::create(builder, loc, cir::UndefAttr::get(to));
  DataLayout dataLayout = DataLayout::closest(op);
  SmallVector<Value> leafValues;
  extractLeaves(builder, loc, value, dataLayout, leafValues);
  ArrayRef<Value> leaves = leafValues;
  Value result = buildFromLeaves(builder, loc, to, dataLayout, leaves);
  assert(leaves.empty() && "layouts must have matched");
  return result;
}

// A pointer bitcast aliases the slot at its pointee type when values convert
// between the two types exactly, leaf by leaf.
void cir::CastOp::getPromotableSlotAliases(
    OpOperand &aliasedSlotPointerOperand, const MemorySlot &parentSlot,
    SmallVectorImpl<MemorySlot> &newMemorySlots) {
  if (getKind() != cir::CastKind::bitcast)
    return;
  auto resTy = mlir::dyn_cast<cir::PointerType>(getType());
  if (!resTy)
    return;
  if (areLayoutCompatible(parentSlot.valueType, resTy.getPointee(),
                          DataLayout::closest(*this)))
    newMemorySlots.push_back({getResult(), resTy.getPointee()});
}

Value cir::CastOp::projectSlotValueToAliasValue(
    OpOperand &aliasedSlotPointerOperand, const MemorySlot &parentSlot,
    const MemorySlot &aliasSlot, Value slotValue, OpBuilder &builder) {
  return convertLayoutCompatible(builder, *this, slotValue,
                                 aliasSlot.valueType);
}

Value cir::CastOp::projectAliasValueToSlotValue(
    OpOperand &aliasedSlotPointerOperand, const MemorySlot &parentSlot,
    const MemorySlot &aliasSlot, Value aliasValue, Value reachingDef,
    OpBuilder &builder) {
  return convertLayoutCompatible(builder, *this, aliasValue,
                                 parentSlot.valueType);
}

//===----------------------------------------------------------------------===//
// Interfaces for IfOp
//===----------------------------------------------------------------------===//

bool cir::IfOp::isRegionPromotable(const MemorySlot &slot, Region *region,
                                   bool hasValueStores) {
  // A definition produced inside a region has to leave through a result, and
  // cir.if has none. Parameters and enclosing locals have their alloca
  // outside and are only read here; those promote. A variable declared inside
  // the region (`if (c) { int x = 42; use(x); }`) has its initializing store
  // inside after cir-hoist-allocas, which is hasValueStores, so it is refused.
  return !hasValueStores;
}

void cir::IfOp::setupPromotion(
    const MemorySlot &slot, Value reachingDef, bool hasValueStores,
    llvm::SmallMapVector<Region *, Value, 2> &regionsToProcess) {
  // Exactly one region executes, exactly once, entered from before the op, so
  // both see the same reaching definition.
  regionsToProcess.insert({&getThenRegion(), reachingDef});
  regionsToProcess.insert({&getElseRegion(), reachingDef});
}

Value cir::IfOp::finalizePromotion(
    const MemorySlot &slot, Value reachingDef, bool hasValueStores,
    const llvm::DenseMap<Block *, Value> &reachingAtBlockEnd,
    OpBuilder &builder) {
  assert(!hasValueStores && "cir.if cannot yield a new definition");
  return reachingDef;
}

//===----------------------------------------------------------------------===//
// Interfaces for ScopeOp
//===----------------------------------------------------------------------===//

bool cir::ScopeOp::isRegionPromotable(const MemorySlot &slot, Region *region,
                                      bool hasValueStores) {
  // cir.scope yields at most one value, which it may already be using for the
  // scope's own result. Same load-only restriction as cir.if.
  return !hasValueStores;
}

void cir::ScopeOp::setupPromotion(
    const MemorySlot &slot, Value reachingDef, bool hasValueStores,
    llvm::SmallMapVector<Region *, Value, 2> &regionsToProcess) {
  regionsToProcess.insert({&getScopeRegion(), reachingDef});
}

Value cir::ScopeOp::finalizePromotion(
    const MemorySlot &slot, Value reachingDef, bool hasValueStores,
    const llvm::DenseMap<Block *, Value> &reachingAtBlockEnd,
    OpBuilder &builder) {
  assert(!hasValueStores && "cir.scope cannot yield a new definition");
  return reachingDef;
}

//===----------------------------------------------------------------------===//
// Interfaces for TernaryOp
//===----------------------------------------------------------------------===//

bool cir::TernaryOp::isRegionPromotable(const MemorySlot &slot, Region *region,
                                        bool hasValueStores) {
  // Same load-only restriction as cir.if. The existing result is the
  // ternary's own yielded value; a store would need an extra result.
  return !hasValueStores;
}

void cir::TernaryOp::setupPromotion(
    const MemorySlot &slot, Value reachingDef, bool hasValueStores,
    llvm::SmallMapVector<Region *, Value, 2> &regionsToProcess) {
  // Exactly one region executes, exactly once, entered from before the op, so
  // both see the same reaching definition.
  regionsToProcess.insert({&getTrueRegion(), reachingDef});
  regionsToProcess.insert({&getFalseRegion(), reachingDef});
}

Value cir::TernaryOp::finalizePromotion(
    const MemorySlot &slot, Value reachingDef, bool hasValueStores,
    const llvm::DenseMap<Block *, Value> &reachingAtBlockEnd,
    OpBuilder &builder) {
  assert(!hasValueStores && "cir.ternary cannot yield a new definition");
  return reachingDef;
}

//===----------------------------------------------------------------------===//
// Interfaces for LifetimeStartOp and LifetimeEndOp
//===----------------------------------------------------------------------===//

// A promoted slot is no longer on the stack, so its lifetime markers go away
// with it.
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
