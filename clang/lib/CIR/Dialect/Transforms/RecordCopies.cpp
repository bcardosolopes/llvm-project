//===- RecordCopies.cpp - Record values the way clang emits them ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The lowering to the LLVM dialect turns every whole-record `cir.load` and
// `cir.store` into a first-class aggregate load or store, and a record-typed
// block argument into an aggregate phi. Clang emits none of these: it writes
// nothing for an empty record, a memcpy for a copy and a memset for a zero
// initialization, and it reads members one by one. LLVM's SROA and InstCombine
// then split the aggregates again, per element for a large array member.
//
// This pass gives whole-record values clang's forms on flat ClangIR, just
// before the conversion:
//
// - A record-typed block argument becomes a local: each predecessor stores its
//   value into it before the branch, and the block loads it at its start.
// - A load of an empty record becomes `#cir.undef`, and a store of one goes.
// - A load whose value nothing uses goes.
// - A store of a loaded value becomes a copy from the loaded address, where
//   nothing between the two may write the source, or, for a loaded value used
//   only there, may touch the destination. The copy is `cir.copy` where the
//   two are provably disjoint, and a memmove where they may partly overlap.
// - A store of `#cir.zero` becomes a memset, and a store of `#cir.undef` or
//   `#cir.poison` goes.
// - A member read of a loaded value becomes a load of the member.
//
// Values this does not cover (a record passed to or returned from a call that
// the calling convention gives the record type, a record constant other than
// zero) keep their form, as do atomic, volatile and nontemporal accesses.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/RecordCopies.h"

#include "mlir/IR/Dominance.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/Alignment.h"

#define DEBUG_TYPE "cir-record-copies"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRRECORDCOPIES
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

ALWAYS_ENABLED_STATISTIC(NumRecordArgsDemoted,
                         "record-copies: record block arguments made locals");
ALWAYS_ENABLED_STATISTIC(NumRecordCopies,
                         "record-copies: whole-record stores made cir.copy");
ALWAYS_ENABLED_STATISTIC(NumRecordMoves,
                         "record-copies: whole-record stores made memmoves");
ALWAYS_ENABLED_STATISTIC(NumEmptyRecordAccesses,
                         "record-copies: loads and stores of empty records "
                         "erased");
ALWAYS_ENABLED_STATISTIC(NumDeadRecordLoads,
                         "record-copies: unused whole-record loads erased");
ALWAYS_ENABLED_STATISTIC(NumZeroRecordStores,
                         "record-copies: zero record stores made memsets");
ALWAYS_ENABLED_STATISTIC(NumUndefRecordStores,
                         "record-copies: undefined record stores erased");
ALWAYS_ENABLED_STATISTIC(NumMemberReads,
                         "record-copies: member reads of loaded records made "
                         "member loads");

namespace {

/// Whether `type` is a complete record, the type this pass rewrites.
cir::RecordType getRecord(Type type) {
  auto record = mlir::dyn_cast<cir::RecordType>(type);
  return record && record.isComplete() ? record : cir::RecordType();
}

/// A complete record or an array: the aggregate values this pass rewrites.
bool isAggregate(Type type) {
  return getRecord(type) || mlir::isa<cir::ArrayType>(type);
}

/// An empty class or struct: CIRGen gives it one padding byte.
bool isEmptyRecord(cir::RecordType record) {
  return !record.isUnion() && record.getPadded() &&
         record.getNumElements() == 1;
}

/// The address `addr` is computed from, through casts, member and element
/// addresses, pointer strides and base-class addresses.
Value getBase(Value addr) {
  while (Operation *def = addr.getDefiningOp()) {
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() != cir::CastKind::bitcast)
        break;
      addr = cast.getSrc();
    } else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
      addr = member.getAddr();
    } else if (auto element = mlir::dyn_cast<cir::GetElementOp>(def)) {
      addr = element.getBase();
    } else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
      addr = stride.getBase();
    } else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
      addr = base.getDerivedAddr();
    } else {
      break;
    }
  }
  return addr;
}

/// The local `addr` points into, through address computations, if any.
cir::AllocaOp getRootAlloca(Value addr) {
  return getBase(addr).getDefiningOp<cir::AllocaOp>();
}

/// The operations that use the memory of a local `alloca`, if its address goes
/// nowhere but into loads, stores into it, copies, memsets, lifetime markers,
/// debug declarations and further address computations. Returns false if the
/// address may escape.
bool collectLocalUsers(Value addr, llvm::SmallPtrSetImpl<Operation *> &users) {
  for (OpOperand &use : addr.getUses()) {
    Operation *user = use.getOwner();
    if (mlir::isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp,
                  cir::DebugDeclareOp, cir::MemSetOp, cir::MemSetInlineOp>(
            user)) {
      users.insert(user);
      continue;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getValue() == addr)
        return false;
      users.insert(user);
      continue;
    }
    if (mlir::isa<cir::CopyOp>(user)) {
      users.insert(user);
      continue;
    }
    Value derived;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
      if (cast.getKind() == cir::CastKind::bitcast)
        derived = cast.getResult();
    } else if (mlir::isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp,
                         cir::BaseClassAddrOp>(user)) {
      derived = user->getResult(0);
    }
    if (!derived)
      return false;
    users.insert(user);
    if (!collectLocalUsers(derived, users))
      return false;
  }
  return true;
}

/// A load that is not volatile, atomic or nontemporal.
bool isPlain(cir::LoadOp load) {
  return !load.getIsVolatile() && !load.getMemOrder() &&
         !load.getIsNontemporal();
}

/// Whether `op` may write memory: it has a write effect, or effects it does not
/// declare.
bool mayWriteMemory(Operation *op) {
  auto effects = mlir::dyn_cast<MemoryEffectOpInterface>(op);
  if (!effects)
    return !op->hasTrait<OpTrait::HasRecursiveMemoryEffects>() ||
           op->getNumRegions() != 0;
  return effects.hasEffect<MemoryEffects::Write>() ||
         effects.hasEffect<MemoryEffects::Free>();
}

class RecordCopies {
public:
  RecordCopies(cir::FuncOp func)
      : func(func), layout(DataLayout::closest(func)), dominance(func) {}

  void run() {
    demoteRecordBlockArguments();
    llvm::SmallVector<cir::LoadOp> loads;
    llvm::SmallVector<cir::StoreOp> stores;
    func.walk([&](Operation *op) {
      if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (isAggregate(load.getType()) && isPlain(load))
          loads.push_back(load);
      } else if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (isAggregate(store.getValue().getType()) && !store.getIsVolatile() &&
            !store.getMemOrder() && !store.getIsNontemporal())
          stores.push_back(store);
      }
    });
    for (cir::StoreOp store : stores)
      rewriteStore(store);
    for (cir::LoadOp load : loads)
      rewriteLoad(load);
  }

private:
  /// A record block argument becomes a local in the entry block. A block whose
  /// predecessor reaches it on two edges keeps its arguments: one store before
  /// that branch cannot hold both values.
  void demoteRecordBlockArguments() {
    llvm::SmallVector<Block *> blocks;
    for (Block &block : func.getBody())
      if (!block.isEntryBlock() &&
          llvm::any_of(block.getArgumentTypes(),
                       [](Type type) { return isAggregate(type); }))
        blocks.push_back(&block);
    for (Block *block : blocks)
      demoteRecordBlockArguments(block);
  }

  void demoteRecordBlockArguments(Block *block) {
    llvm::SmallPtrSet<Operation *, 4> terminators;
    for (Block *pred : block->getPredecessors()) {
      auto branch = mlir::dyn_cast<BranchOpInterface>(pred->getTerminator());
      if (!branch || !terminators.insert(branch).second)
        return;
      unsigned edges = 0;
      for (Block *succ : branch->getSuccessors())
        edges += succ == block;
      if (edges != 1)
        return;
    }
    OpBuilder builder(func.getContext());
    for (int index = block->getNumArguments() - 1; index >= 0; --index) {
      BlockArgument arg = block->getArgument(index);
      if (!isAggregate(arg.getType()))
        continue;
      builder.setInsertionPointToStart(&func.getBody().front());
      uint64_t alignment = layout.getTypeABIAlignment(arg.getType());
      auto slot = cir::AllocaOp::create(
          builder, arg.getLoc(), cir::PointerType::get(arg.getType()),
          arg.getType(), "record.phi", builder.getI64IntegerAttr(alignment));
      for (Operation *terminator : terminators) {
        auto branch = mlir::cast<BranchOpInterface>(terminator);
        for (unsigned succ = 0; succ < branch->getNumSuccessors(); ++succ) {
          if (branch->getSuccessor(succ) != block)
            continue;
          SuccessorOperands operands = branch.getSuccessorOperands(succ);
          Value incoming = operands[index];
          builder.setInsertionPoint(terminator);
          cir::StoreOp::create(builder, terminator->getLoc(), incoming, slot,
                               /*isVolatile=*/false, /*isNontemporal=*/false,
                               builder.getI64IntegerAttr(alignment),
                               cir::SyncScopeKindAttr{}, cir::MemOrderAttr{},
                               cir::TBAAAttr{});
          operands.erase(index);
        }
      }
      builder.setInsertionPointToStart(block);
      auto load = cir::LoadOp::create(builder, arg.getLoc(), slot.getResult());
      load.setAlignmentAttr(builder.getI64IntegerAttr(alignment));
      arg.replaceAllUsesWith(load);
      block->eraseArgument(index);
      ++NumRecordArgsDemoted;
    }
  }

  void rewriteStore(cir::StoreOp store) {
    Type type = store.getValue().getType();
    auto record = getRecord(type);
    if (record && isEmptyRecord(record)) {
      store->erase();
      ++NumEmptyRecordAccesses;
      return;
    }
    Value value = store.getValue();
    if (auto constant = value.getDefiningOp<cir::ConstantOp>()) {
      if (mlir::isa<cir::ZeroAttr>(constant.getValue())) {
        storeZero(store, type);
      } else if (mlir::isa<cir::UndefAttr, cir::PoisonAttr>(
                     constant.getValue())) {
        // Memory that keeps its old bytes is one of the values an undefined
        // store may leave.
        store->erase();
        ++NumUndefRecordStores;
      }
      return;
    }
    if (auto load = value.getDefiningOp<cir::LoadOp>())
      if (isPlain(load))
        tryCopy(load, store);
  }

  /// A store of `#cir.zero` becomes a memset of the record's size.
  void storeZero(cir::StoreOp store, Type type) {
    OpBuilder builder(store);
    Location loc = store.getLoc();
    auto dst = toVoidPtr(builder, loc, store.getAddr());
    auto zero = cir::ConstantOp::create(
        builder, loc,
        cir::IntAttr::get(cir::IntType::get(func.getContext(), 32, true), 0));
    auto size = cir::ConstantOp::create(
        builder, loc,
        cir::IntAttr::get(cir::IntType::get(func.getContext(), 64, false),
                          layout.getTypeSize(type)));
    auto memset = cir::MemSetOp::create(builder, loc, dst, zero, size);
    if (auto alignment = store.getAlignmentAttr())
      memset->setAttr("cir.dst_align", alignment);
    store->erase();
    ++NumZeroRecordStores;
  }

  /// `ptr` as a void pointer in its address space.
  Value toVoidPtr(OpBuilder &builder, Location loc, Value ptr) {
    MLIRContext *context = func.getContext();
    auto type = mlir::cast<cir::PointerType>(ptr.getType());
    return cir::CastOp::create(
        builder, loc,
        cir::PointerType::get(context, cir::VoidType::get(context),
                              type.getAddrSpace()),
        cir::CastKind::bitcast, ptr);
  }

  /// `store (load src), dst` becomes a copy from `src` to `dst`: at the store
  /// if nothing between the two may write `src`, or at the load if the load
  /// has no other use and `dst` is in a local, other than the one `src` is in,
  /// that nothing between touches. The copy is `cir.copy`, which lowers to
  /// memcpy, where the two are provably disjoint, and a memmove otherwise:
  /// `t = *src; *dst = t;` is valid C for partly overlapping `src` and `dst`.
  void tryCopy(cir::LoadOp load, cir::StoreOp store) {
    Value src = load.getAddr(), dst = store.getAddr();
    if (load->getBlock() != store->getBlock() ||
        !load->isBeforeInBlock(store) || src == dst ||
        src.getType() != dst.getType())
      return;
    Operation *at = nullptr;
    cir::AllocaOp dstRoot = getRootAlloca(dst);
    if (!mayWriteBetween(load, store, src))
      at = store;
    else if (load->hasOneUse() && dstRoot && dstRoot != getRootAlloca(src) &&
             !mayTouchBetween(load, store, dst) &&
             dominance.properlyDominates(dst, load))
      at = load;
    if (!at)
      return;
    OpBuilder builder(at);
    Location loc = store.getLoc();
    if (mayOverlap(src, dst)) {
      auto size = cir::ConstantOp::create(
          builder, loc,
          cir::IntAttr::get(cir::IntType::get(func.getContext(), 64, false),
                            layout.getTypeSize(load.getType())));
      Value dstPtr = toVoidPtr(builder, loc, dst);
      Value srcPtr = toVoidPtr(builder, loc, src);
      auto memmove = cir::MemMoveOp::create(builder, loc, dstPtr, srcPtr, size);
      if (auto alignment = store.getAlignmentAttr())
        memmove->setAttr("cir.dst_align", alignment);
      if (auto alignment = load.getAlignmentAttr())
        memmove->setAttr("cir.src_align", alignment);
      ++NumRecordMoves;
    } else {
      cir::CopyOp::create(builder, loc, dst, src, /*isVolatile=*/false,
                          store.getAlignmentAttr(), load.getAlignmentAttr());
      ++NumRecordCopies;
    }
    store->erase();
  }

  /// Whether `op` is a lifetime marker of a local that `addr` cannot point
  /// into: another local, while `addr` is in a local, a global or reached from
  /// a parameter.
  bool isOtherLifetimeMarker(Operation *op, Value addr) {
    Value marked;
    if (auto start = mlir::dyn_cast<cir::LifetimeStartOp>(op))
      marked = start.getAddr();
    else if (auto end = mlir::dyn_cast<cir::LifetimeEndOp>(op))
      marked = end.getAddr();
    else
      return false;
    auto markedAlloca = getBase(marked).getDefiningOp<cir::AllocaOp>();
    if (!markedAlloca)
      return false;
    Value base = getBase(addr);
    if (auto alloca = base.getDefiningOp<cir::AllocaOp>())
      return alloca != markedAlloca;
    return isOutside(base);
  }

  /// Whether `base` is a global or a parameter, which cannot point into a
  /// local the function creates.
  bool isOutside(Value base) {
    auto arg = mlir::dyn_cast<BlockArgument>(base);
    return base.getDefiningOp<cir::GetGlobalOp>() ||
           (arg && arg.getOwner()->isEntryBlock() &&
            arg.getOwner()->getParentOp() == func);
  }

  /// Whether the memory at `a` and at `b`, two different addresses, may
  /// partly overlap. They do not if they are in two different locals; if one
  /// is in a local and the other in a global or reached from a parameter,
  /// which cannot point into a local the function creates; or if one is in a
  /// local whose address does not escape and the other is not.
  bool mayOverlap(Value a, Value b) {
    Value baseA = getBase(a), baseB = getBase(b);
    auto allocaA = baseA.getDefiningOp<cir::AllocaOp>();
    auto allocaB = baseB.getDefiningOp<cir::AllocaOp>();
    if (allocaA && allocaB)
      return allocaA == allocaB;
    if ((allocaA && isOutside(baseB)) || (allocaB && isOutside(baseA)))
      return false;
    llvm::SmallPtrSet<Operation *, 16> users;
    if (allocaA && collectLocalUsers(allocaA.getResult(), users))
      return false;
    users.clear();
    return !(allocaB && collectLocalUsers(allocaB.getResult(), users));
  }

  /// Whether an operation strictly between `from` and `to` may write the
  /// memory at `addr`.
  bool mayWriteBetween(Operation *from, Operation *to, Value addr) {
    llvm::SmallPtrSet<Operation *, 16> localUsers;
    cir::AllocaOp root = getRootAlloca(addr);
    bool local = root && collectLocalUsers(root.getResult(), localUsers);
    for (Operation *op = from->getNextNode(); op != to;
         op = op->getNextNode()) {
      if (!local) {
        if (mayWriteMemory(op) && !isOtherLifetimeMarker(op, addr))
          return true;
        continue;
      }
      // A stack restore frees dynamic locals, and a use of the local may be
      // nested in a region of `op`.
      WalkResult result = op->walk([&](Operation *nested) {
        if (mlir::isa<cir::StackRestoreOp>(nested) ||
            (localUsers.contains(nested) && !mlir::isa<cir::LoadOp>(nested) &&
             mayWriteMemory(nested)))
          return WalkResult::interrupt();
        return WalkResult::advance();
      });
      if (result.wasInterrupted())
        return true;
    }
    return false;
  }

  /// Whether an operation strictly between `from` and `to` may read or write
  /// the memory at `addr`. Only a local whose address does not escape can be
  /// shown untouched.
  bool mayTouchBetween(Operation *from, Operation *to, Value addr) {
    llvm::SmallPtrSet<Operation *, 16> localUsers;
    cir::AllocaOp root = getRootAlloca(addr);
    if (!root || !collectLocalUsers(root.getResult(), localUsers))
      return true;
    for (Operation *op = from->getNextNode(); op != to;
         op = op->getNextNode()) {
      WalkResult result = op->walk([&](Operation *nested) {
        if (mlir::isa<cir::StackRestoreOp>(nested) ||
            (localUsers.contains(nested) &&
             !mlir::isa<cir::GetMemberOp, cir::GetElementOp, cir::CastOp,
                        cir::PtrStrideOp, cir::BaseClassAddrOp>(nested)))
          return WalkResult::interrupt();
        return WalkResult::advance();
      });
      if (result.wasInterrupted())
        return true;
    }
    return false;
  }

  void rewriteLoad(cir::LoadOp load) {
    auto record = getRecord(load.getType());
    if (record && isEmptyRecord(record)) {
      OpBuilder builder(load);
      auto undef = cir::ConstantOp::create(builder, load.getLoc(),
                                           cir::UndefAttr::get(load.getType()));
      load.getResult().replaceAllUsesWith(undef);
      load->erase();
      ++NumEmptyRecordAccesses;
      return;
    }
    readMembers(load);
    if (load->use_empty()) {
      load->erase();
      ++NumDeadRecordLoads;
    }
  }

  /// A `cir.extract_member` of a loaded record, where nothing between the load
  /// and the read may write the record's memory, becomes a load of the member.
  void readMembers(cir::LoadOp load) {
    for (Operation *user : llvm::make_early_inc_range(load->getUsers())) {
      auto extract = mlir::dyn_cast<cir::ExtractMemberOp>(user);
      if (!extract || extract->getBlock() != load->getBlock() ||
          mayWriteBetween(load, extract, load.getAddr()))
        continue;
      auto record = getRecord(load.getType());
      if (!record || record.isUnion())
        continue;
      OpBuilder builder(extract);
      unsigned index = extract.getIndex();
      Type memberType = record.getMembers()[index];
      auto addrType = mlir::cast<cir::PointerType>(load.getAddr().getType());
      auto memberAddr = cir::GetMemberOp::create(
          builder, extract.getLoc(),
          cir::PointerType::get(memberType, addrType.getAddrSpace()),
          load.getAddr(), "", index);
      auto memberLoad = cir::LoadOp::create(builder, extract.getLoc(),
                                            memberAddr.getResult());
      // The member is as aligned as the record and its offset allow.
      uint64_t recordAlignment = load.getAlignment()
                                     ? *load.getAlignment()
                                     : layout.getTypeABIAlignment(record);
      uint64_t offset = record.getElementOffset(layout, index);
      memberLoad.setAlignmentAttr(builder.getI64IntegerAttr(
          llvm::commonAlignment(llvm::Align(recordAlignment), offset).value()));
      extract.getResult().replaceAllUsesWith(memberLoad);
      extract->erase();
      ++NumMemberReads;
      // A member that is itself a record is read the same way.
      if (getRecord(memberType)) {
        readMembers(memberLoad);
        if (memberLoad->use_empty())
          memberLoad->erase();
      }
    }
  }

  cir::FuncOp func;
  DataLayout layout;
  DominanceInfo dominance;
};

struct CIRRecordCopiesPass
    : public impl::CIRRecordCopiesBase<CIRRecordCopiesPass> {
  using CIRRecordCopiesBase::CIRRecordCopiesBase;

  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    if (func.isDeclaration())
      return;
    RecordCopies(func).run();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRRecordCopiesPass() {
  return std::make_unique<CIRRecordCopiesPass>();
}
