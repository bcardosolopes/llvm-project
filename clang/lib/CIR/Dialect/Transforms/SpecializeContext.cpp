//===- SpecializeContext.cpp - Where a clone's parameters reach -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The part of the specialization engine (StdSpecialize.h) that reads a
// clone's body: which values may point into the object a parameter points
// to, which operations may write that object, and whether one runs before a
// given operation. A fact about the object holds only up to its first
// writer.
//
//===----------------------------------------------------------------------===//

#include "StdQueries.h"
#include "StdSpecialize.h"

#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"

using namespace mlir;

namespace cir::stdlib {

//===----------------------------------------------------------------------===//
// SpecializeContext
//===----------------------------------------------------------------------===//

SpecializeContext::SpecializeContext(FactSpecializer &specializer,
                                     cir::FuncOp clone, unsigned depth,
                                     bool objectsEscaped)
    : specializer(specializer), clone(clone), depth(depth),
      escaped(objectsEscaped) {}

mlir::SymbolTableCollection &SpecializeContext::getSymbols() {
  return specializer.getSymbols();
}

WriteFreeCache &SpecializeContext::getWriteFreeCache() {
  return specializer.getWriteFreeCache();
}

/// The block argument a local spill slot holds, if every store into the slot
/// stores that argument and the slot is only loaded and stored.
static std::optional<unsigned> slotParam(cir::AllocaOp slot) {
  std::optional<unsigned> param;
  for (mlir::OpOperand &use : slot.getResult().getUses()) {
    mlir::Operation *user = use.getOwner();
    if (mlir::isa<cir::LoadOp>(user))
      continue;
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() != slot.getResult())
        return std::nullopt;
      auto arg = mlir::dyn_cast<mlir::BlockArgument>(store.getValue());
      if (!arg || !arg.getOwner()->isEntryBlock() ||
          !mlir::isa<cir::FuncOp>(arg.getOwner()->getParentOp()))
        return std::nullopt;
      if (param && *param != arg.getArgNumber())
        return std::nullopt;
      param = arg.getArgNumber();
      continue;
    }
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    return std::nullopt;
  }
  return param;
}

struct ByValueSlot {
  cir::AllocaOp slot;
  cir::StoreOp initStore;
};

/// For a by-value record parameter (`!cir.record<...>`), returns its
/// entry-block parameter spill slot and initial prologue store when the
/// argument's sole non-debug use is that single entry-block store before any
/// other use of the slot.
static std::optional<ByValueSlot> byValueParamSlot(cir::FuncOp clone,
                                                   unsigned param) {
  if (clone.isDeclaration())
    return std::nullopt;
  mlir::Block &entry =
      clone.getFunctionBody().front(); // debug-ops: entry block address only
  if (param >= entry.getNumArguments())
    return std::nullopt;
  mlir::BlockArgument arg = entry.getArgument(param);
  if (!mlir::isa<cir::RecordType>(arg.getType()))
    return std::nullopt;
  cir::StoreOp initSt;
  for (mlir::Operation *u : cir::nonDebugUsers(arg)) {
    auto st = mlir::dyn_cast<cir::StoreOp>(u);
    if (!st || st.getValue() != arg || st.getIsVolatile() || st.getMemOrder() ||
        initSt)
      return std::nullopt;
    initSt = st;
  }
  if (!initSt || initSt->getBlock() != &entry)
    return std::nullopt;
  auto slot = initSt.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot || slot->getBlock() != &entry)
    return std::nullopt;
  for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (u == initSt.getOperation() || mlir::isa<cir::LifetimeStartOp>(u))
      continue;
    if (u->getBlock() == &entry && u->isBeforeInBlock(initSt))
      return std::nullopt;
  }
  return ByValueSlot{slot, initSt};
}

/// If `tmp` is a single-`cir.copy` local temporary holding a copy of `srcSlot`
/// (with only loads and lifetime markers as other non-debug uses) and `copy`
/// precedes `ld` in the same block with no intervening `cir.lifetime.end`,
/// return `srcSlot`.
static cir::AllocaOp singleCopySourceSlot(cir::AllocaOp tmp, cir::LoadOp ld) {
  cir::CopyOp singleCopy;
  llvm::SmallVector<cir::LifetimeEndOp, 2> ends;
  for (mlir::Operation *u : cir::nonDebugUsers(tmp.getResult())) {
    if (mlir::isa<cir::LifetimeStartOp>(u))
      continue;
    if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
      ends.push_back(le);
      continue;
    }
    if (auto l = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (l.getAddr() != tmp.getResult() || l.getIsVolatile() ||
          l.getMemOrder())
        return {};
      continue;
    }
    if (auto cp = mlir::dyn_cast<cir::CopyOp>(u)) {
      if (cp.getDst() != tmp.getResult() || cp.getSrc() == tmp.getResult() ||
          cp.getIsVolatile() || singleCopy)
        return {};
      singleCopy = cp;
      continue;
    }
    return {};
  }
  if (!singleCopy || singleCopy->getBlock() != ld->getBlock() ||
      !singleCopy->isBeforeInBlock(ld))
    return {};
  for (cir::LifetimeEndOp le : ends)
    if (le->getBlock() == ld->getBlock() && singleCopy->isBeforeInBlock(le) &&
        le->isBeforeInBlock(ld))
      return {};
  return stripPointerCasts(singleCopy.getSrc()).getDefiningOp<cir::AllocaOp>();
}

std::optional<unsigned> SpecializeContext::traceToParam(mlir::Value v) {
  v = stripPointerCasts(v);
  if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(v)) {
    if (arg.getOwner()->isEntryBlock() &&
        arg.getOwner()->getParentOp() == clone.getOperation())
      return arg.getArgNumber();
    return std::nullopt;
  }
  auto matchByValueSlot = [&](cir::AllocaOp slot) -> std::optional<unsigned> {
    if (!slot || slot->getParentOfType<cir::FuncOp>() != clone ||
        !mlir::isa<cir::RecordType>(slot.getAllocaType()))
      return std::nullopt;
    for (unsigned p = 0, e = clone.getNumArguments(); p < e; ++p)
      if (auto bv = byValueParamSlot(clone, p); bv && bv->slot == slot)
        return p;
    return std::nullopt;
  };
  if (auto slot = v.getDefiningOp<cir::AllocaOp>())
    return matchByValueSlot(slot);
  if (auto load = v.getDefiningOp<cir::LoadOp>()) {
    if (auto slot =
            stripPointerCasts(load.getAddr()).getDefiningOp<cir::AllocaOp>()) {
      if (slot->getParentOfType<cir::FuncOp>() == clone) {
        if (auto p = slotParam(slot))
          return p;
        if (auto p = matchByValueSlot(slot))
          return p;
        if (cir::AllocaOp srcSlot = singleCopySourceSlot(slot, load))
          if (auto p = matchByValueSlot(srcSlot))
            return p;
      }
    }
  }
  return std::nullopt;
}

/// The local alloca of `fn` that `addr` points into, through casts, member,
/// element and base-class projections and pointer arithmetic.
static cir::AllocaOp localRoot(mlir::Value addr, cir::FuncOp fn) {
  while (addr) {
    if (auto alloca = addr.getDefiningOp<cir::AllocaOp>())
      return alloca->getParentOfType<cir::FuncOp>() == fn ? alloca
                                                          : cir::AllocaOp();
    mlir::Operation *def = addr.getDefiningOp();
    if (!def)
      return {};
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def))
      addr = cast.getSrc();
    else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def))
      addr = member.getAddr();
    else if (auto element = mlir::dyn_cast<cir::GetElementOp>(def))
      addr = element.getBase();
    else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def))
      addr = stride.getBase();
    else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def))
      addr = base.getDerivedAddr();
    else if (auto derived = mlir::dyn_cast<cir::DerivedClassAddrOp>(def))
      addr = derived.getBaseAddr();
    else
      return {};
  }
  return {};
}

/// Does `op` only compute an address inside the object its address operand
/// points to?
static bool isProjection(mlir::Operation *op) {
  return mlir::isa<cir::CastOp, cir::GetMemberOp, cir::GetElementOp,
                   cir::PtrStrideOp, cir::BaseClassAddrOp,
                   cir::DerivedClassAddrOp>(op);
}

/// Adds to `bits` the size of `t` when `t` is made only of integers and
/// bools: an integer or a bool, or a struct, class or array of them alone.
/// False for anything else, a union or an incomplete record included.
static bool scalarOnlyBits(mlir::Type t, uint64_t &bits, unsigned depth = 0) {
  if (depth > 8)
    return false;
  if (auto i = mlir::dyn_cast<cir::IntType>(t)) {
    bits += i.getWidth();
    return true;
  }
  if (mlir::isa<cir::BoolType>(t)) {
    bits += 8;
    return true;
  }
  if (auto a = mlir::dyn_cast<cir::ArrayType>(t)) {
    uint64_t elem = 0;
    if (!scalarOnlyBits(a.getElementType(), elem, depth + 1))
      return false;
    if (elem != 0 && a.getSize() > (uint64_t(1) << 32) / elem)
      return false;
    bits += elem * a.getSize();
    return true;
  }
  auto rec = mlir::dyn_cast<cir::RecordType>(t);
  if (!rec || rec.isIncomplete() || rec.isUnion())
    return false;
  for (mlir::Type m : rec.getMembers())
    if (!scalarOnlyBits(m, bits, depth + 1))
      return false;
  return true;
}

/// Whether a value of type `t` can hold an address into the object. Ints are
/// tracked on their own (`keepsAddress`); a record or an array can hold one
/// unless it is made only of integers and bools with fewer bits together
/// than a pointer, such as libc++'s empty `std::allocator`. This accepts, as
/// `keepsAddress` does for an integer that a call returns, that no program
/// builds a pointer again from pieces narrower than a pointer, such as two
/// 16-bit halves kept in two small records.
static bool mayCarryPointer(mlir::Type t, unsigned pointerBits) {
  if (mlir::isa<cir::PointerType>(t))
    return true;
  if (!mlir::isa<cir::RecordType, cir::ArrayType>(t))
    return false;
  uint64_t bits = 0;
  return !scalarOnlyBits(t, bits) || bits >= pointerBits;
}

/// The bits of the narrowest pointer of `fn`'s module: the data layout's,
/// and at most 32, so a module without a data layout fails closed.
static unsigned narrowestPointerBits(cir::FuncOp fn) {
  auto module = fn->getParentOfType<mlir::ModuleOp>();
  if (!module)
    return 1;
  cir::CIRDataLayout dl(module);
  auto voidPtr = cir::PointerType::get(cir::VoidType::get(fn.getContext()));
  uint64_t bits = dl.getPointerTypeSizeInBits(voidPtr).getFixedValue();
  return bits == 0 ? 1 : unsigned(std::min<uint64_t>(bits, 32));
}

static bool isCast(mlir::Operation *op, cir::CastKind kind) {
  auto cast = mlir::dyn_cast<cir::CastOp>(op);
  return cast && cast.getKind() == kind;
}

/// The value `v` is computed from by projections alone.
static mlir::Value projectionBase(mlir::Value v) {
  while (mlir::Operation *def = v.getDefiningOp()) {
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def))
      v = cast.getSrc();
    else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def))
      v = member.getAddr();
    else if (auto element = mlir::dyn_cast<cir::GetElementOp>(def))
      v = element.getBase();
    else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def))
      v = stride.getBase();
    else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def))
      v = base.getDerivedAddr();
    else if (auto derived = mlir::dyn_cast<cir::DerivedClassAddrOp>(def))
      v = derived.getBaseAddr();
    else
      break;
  }
  return v;
}

bool SpecializeContext::isHolderAddr(unsigned param, mlir::Value addr) {
  cir::AllocaOp root = localRoot(addr, clone);
  return root && holders[param].count(root);
}

const llvm::DenseSet<mlir::Value> &
SpecializeContext::getDerived(unsigned param) {
  auto it = derived.find(param);
  if (it != derived.end())
    return it->second;
  llvm::DenseSet<mlir::Value> &set = derived[param];
  llvm::DenseSet<mlir::Operation *> &slots = holders[param];
  const unsigned pointerBits = narrowestPointerBits(clone);
  mlir::Block &entry = clone.getFunctionBody().front();
  if (param < entry.getNumArguments())
    set.insert(entry.getArgument(param));
  if (auto bv = byValueParamSlot(clone, param))
    set.insert(bv->slot.getResult());
  // A local slot that receives a derived value, in whole or in a member or
  // element, is a holder: what is loaded from it is derived, and its address
  // handed to a call lets the callee reach the object.
  auto isHolder = [&](mlir::Value addr) {
    cir::AllocaOp root = localRoot(addr, clone);
    return root && slots.count(root);
  };
  auto carries = [&](mlir::Value v) { return set.count(v) || isHolder(v); };
  // An integer keeps the address it was converted from, through integer
  // arithmetic and local slots; an integer a call returns or an operation
  // reads from memory is a value, not such an address.
  auto keepsAddress = [&](mlir::Operation *op) {
    return isCast(op, cir::CastKind::ptr_to_int) ||
           mlir::isa<cir::PtrDiffOp>(op) ||
           (!mlir::isa<cir::CallOp>(op) &&
            llvm::any_of(op->getOperands(), [&](mlir::Value v) {
              return mlir::isa<cir::IntType>(v.getType()) && set.count(v);
            }));
  };
  // Grow both sets until neither changes: a chain can run against the walk
  // order (slots stored later in the text, in loop bodies), so one walk can
  // miss what a later operation adds.
  for (bool changed = true; changed;) {
    size_t before = set.size() + slots.size();
    clone.walk([&](mlir::Operation *op) {
      if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
        auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
        mlir::Type type = load.getResult().getType();
        if ((slot && slotParam(slot) == param) ||
            (isHolder(load.getAddr()) && (mayCarryPointer(type, pointerBits) ||
                                          mlir::isa<cir::IntType>(type))))
          set.insert(load.getResult());
        return;
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (carries(store.getValue()))
          if (cir::AllocaOp root = localRoot(store.getAddr(), clone))
            slots.insert(root);
        return;
      }
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
        if (isHolder(copy.getSrc()))
          if (cir::AllocaOp root = localRoot(copy.getDst(), clone))
            slots.insert(root);
        return;
      }
      if (auto mc = mlir::dyn_cast<cir::MemCpyOp>(op)) {
        if (carries(mc.getSrc()))
          if (cir::AllocaOp root = localRoot(mc.getDst(), clone))
            slots.insert(root);
        return;
      }
      if (auto mci = mlir::dyn_cast<cir::MemCpyInlineOp>(op)) {
        if (carries(mci.getSrc()))
          if (cir::AllocaOp root = localRoot(mci.getDst(), clone))
            slots.insert(root);
        return;
      }
      if (auto mm = mlir::dyn_cast<cir::MemMoveOp>(op)) {
        if (carries(mm.getSrc()))
          if (cir::AllocaOp root = localRoot(mm.getDst(), clone))
            slots.insert(root);
        return;
      }
      if (auto yield = mlir::dyn_cast<cir::YieldOp>(op)) {
        mlir::Operation *parent = op->getParentOp();
        for (auto [i, v] : llvm::enumerate(yield.getOperands()))
          if (carries(v) && i < parent->getNumResults())
            set.insert(parent->getResult(i));
        return;
      }
      if (auto branch = mlir::dyn_cast<mlir::BranchOpInterface>(op)) {
        for (unsigned s = 0, e = op->getNumSuccessors(); s < e; ++s) {
          mlir::Block *succ = op->getSuccessor(s);
          mlir::SuccessorOperands operands = branch.getSuccessorOperands(s);
          for (unsigned i = 0, n = operands.size(); i < n; ++i)
            if (mlir::Value v = operands[i];
                v && i < succ->getNumArguments() && carries(v))
              set.insert(succ->getArgument(i));
        }
        return;
      }
      // An integer cast to a pointer may hold any address, one into the
      // object included.
      if (isCast(op, cir::CastKind::int_to_ptr)) {
        set.insert(op->getResult(0));
        return;
      }
      // An address computed inside a holder points into the holder, not
      // into the object; loads through it are handled above.
      bool takesDerived =
          llvm::any_of(op->getOperands(),
                       [&](mlir::Value v) { return set.count(v); }) ||
          (!isProjection(op) && llvm::any_of(op->getOperands(), isHolder));
      if (!takesDerived)
        return;
      for (mlir::Value r : op->getResults())
        if (mayCarryPointer(r.getType(), pointerBits) ||
            (mlir::isa<cir::IntType>(r.getType()) && keepsAddress(op)))
          set.insert(r);
    });
    changed = set.size() + slots.size() != before;
  }
  return set;
}

/// Does the address lead to a local alloca of `fn` (a temporary the callee
/// owns)?
static bool isLocalAddr(mlir::Value addr, cir::FuncOp fn) {
  while (addr) {
    if (auto alloca = addr.getDefiningOp<cir::AllocaOp>())
      return alloca->getParentOfType<cir::FuncOp>() == fn;
    mlir::Operation *def = addr.getDefiningOp();
    if (!def)
      return false;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() != cir::CastKind::bitcast &&
          cast.getKind() != cir::CastKind::array_to_ptrdecay)
        return false;
      addr = cast.getSrc();
    } else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def))
      addr = member.getAddr();
    else if (auto elem = mlir::dyn_cast<cir::GetElementOp>(def))
      addr = elem.getBase();
    else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def))
      addr = base.getDerivedAddr();
    else
      return false;
  }
  return false;
}

llvm::ArrayRef<mlir::Operation *>
SpecializeContext::getWriters(unsigned param) {
  auto it = writers.find(param);
  if (it != writers.end())
    return it->second;
  llvm::SmallVector<mlir::Operation *> &list = writers[param];
  bool isCtor = clone.isCxxConstructor();
  if (const clang::FunctionDecl *fd = getFunctionDecl(clone))
    isCtor |= llvm::isa<clang::CXXConstructorDecl>(fd);
  const llvm::DenseSet<mlir::Value> &mine = getDerived(param);
  // In a constructor, `this` is a fresh object and cannot alias the object of
  // another parameter: an address computed from `this` by projections alone
  // points into the fresh object. A value that may also come from that
  // parameter (a ternary of both), or that `this` only leads to (a call
  // result, a loaded pointer), may still point into its object.
  auto onlyThis = [&](mlir::Value v) {
    return isCtor && param != 0 && !mine.count(v) &&
           traceToParam(projectionBase(v)) == 0u;
  };
  auto intoMine = [&](mlir::Value addr) { return mine.count(addr) > 0; };
  mlir::Operation *byValInitStore = nullptr;
  if (auto bv = byValueParamSlot(clone, param))
    byValInitStore = bv->initStore.getOperation();
  clone.walk([&](mlir::Operation *op) {
    if (op == clone.getOperation() || op == byValInitStore)
      return;
    // After an operation that orders memory with another thread, that thread
    // may have written any object it can reach.
    if (escaped && synchronizes(op)) {
      list.push_back(op);
      return;
    }
    // A thread_local's initializer, run by its first access in a thread, is
    // unknown code: like a call that receives none of the objects.
    if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op);
        g && escaped && mayRunThreadLocalInit(g)) {
      list.push_back(op);
      return;
    }
    mlir::Value dst, src;
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      dst = store.getAddr();
      src = store.getValue();
    } else if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
      dst = copy.getDst();
      src = copy.getSrc();
    } else if (auto ms = mlir::dyn_cast<cir::MemSetOp>(op)) {
      dst = ms.getDst();
    } else if (auto msi = mlir::dyn_cast<cir::MemSetInlineOp>(op)) {
      if (msi.getIsVolatile()) {
        list.push_back(op);
        return;
      }
      dst = msi.getDst();
    } else if (auto mc = mlir::dyn_cast<cir::MemCpyOp>(op)) {
      dst = mc.getDst();
      src = mc.getSrc();
    } else if (auto mci = mlir::dyn_cast<cir::MemCpyInlineOp>(op)) {
      if (mci.getIsVolatile()) {
        list.push_back(op);
        return;
      }
      dst = mci.getDst();
      src = mci.getSrc();
    } else if (auto mm = mlir::dyn_cast<cir::MemMoveOp>(op)) {
      dst = mm.getDst();
      src = mm.getSrc();
    }
    if (dst) {
      // An address of the object, or a slot holding one, stored or copied
      // to memory outside the clone's locals: code that runs later may
      // write the object through it.
      bool publishes = src && (mine.count(src) || isHolderAddr(param, src)) &&
                       !isLocalAddr(dst, clone);
      if (intoMine(dst) || publishes ||
          (escaped && !isLocalAddr(dst, clone) && !onlyThis(dst)))
        list.push_back(op);
      return;
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      cir::FuncOp callee =
          call.isIndirect() ? cir::FuncOp()
                            : getSymbols().lookupNearestSymbolFrom<cir::FuncOp>(
                                  call, call.getCalleeAttr());
      if (callee && ((!call.getException() && call.getCleanup().empty() &&
                      isKnownReadOnlyLibcDecl(callee, clone)) ||
                     isWriteFreeThroughSyntheticTry(callee, getSymbols(),
                                                    getWriteFreeCache())))
        return;
      bool takesMine = llvm::any_of(call->getOperands(), [&](mlir::Value v) {
        return mine.count(v) || isHolderAddr(param, v);
      });
      if (takesMine || escaped)
        list.push_back(op);
      return;
    }
    if (auto asmOp = mlir::dyn_cast<cir::InlineAsmOp>(op)) {
      auto isPtr = [](mlir::Type t) { return mlir::isa<cir::PointerType>(t); };
      if (!asmOp.getSideEffects() && asmOp->hasAttr("cir.asm_readnone") &&
          llvm::none_of(asmOp->getOperandTypes(), isPtr) &&
          llvm::none_of(asmOp->getResultTypes(), isPtr))
        return;
      list.push_back(op);
      return;
    }
    if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
      auto isPtr = [](mlir::Type t) { return mlir::isa<cir::PointerType>(t); };
      if (llvm::none_of(intr->getOperandTypes(), isPtr)) {
        llvm::Intrinsic::ID id = llvm::Intrinsic::lookupIntrinsicID(
            ("llvm." + intr.getIntrinsicName()).str());
        if (id != llvm::Intrinsic::not_intrinsic) {
          llvm::LLVMContext llvmCtx;
          llvm::AttributeSet fnAttrs =
              llvm::Intrinsic::getFnAttributes(llvmCtx, id);
          if (!fnAttrs.hasAttribute(llvm::Attribute::NoReturn) &&
              fnAttrs.getMemoryEffects() == llvm::MemoryEffects::none() &&
              fnAttrs.hasAttribute(llvm::Attribute::NoUnwind) &&
              fnAttrs.hasAttribute(llvm::Attribute::NoFree) &&
              fnAttrs.hasAttribute(llvm::Attribute::NoSync) &&
              fnAttrs.hasAttribute(llvm::Attribute::NoCallback))
            return;
        }
      }
      list.push_back(op);
      return;
    }
    if (op->getNumRegions() == 0 && !mlir::isMemoryEffectFree(op) &&
        !mlir::isa<cir::LoadOp, cir::AllocaOp, cir::LifetimeStartOp,
                   cir::LifetimeEndOp, cir::GetElementOp, cir::PrefetchOp,
                   cir::AssumeOp, cir::AssumeAlignedOp, cir::AssumeSepStorageOp,
                   cir::AssumeDereferenceableOp, cir::ExpectOp>(op) &&
        !op->hasTrait<mlir::OpTrait::IsTerminator>()) {
      if (auto mem = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
        llvm::SmallVector<mlir::MemoryEffects::EffectInstance> effects;
        mem.getEffects(effects);
        if (llvm::all_of(effects, [](const auto &e) {
              return mlir::isa<mlir::MemoryEffects::Read>(e.getEffect());
            }))
          return;
      }
      list.push_back(op);
    }
  });
  return list;
}

bool SpecializeContext::noWriterBefore(unsigned param, mlir::Operation *op) {
  llvm::ArrayRef<mlir::Operation *> ws = getWriters(param);
  if (ws.empty())
    return true;
  // Program order: a pre-order index of every operation.
  llvm::DenseMap<mlir::Operation *, unsigned> order;
  llvm::StringMap<unsigned> labels;
  llvm::SmallVector<mlir::Operation *> jumps;
  auto hasExtraAttr = [](mlir::Operation *o, llvm::StringRef name) {
    auto extra = o->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
    return extra && extra.getElements().contains(name);
  };
  bool hasReturnsTwice = false;
  unsigned n = 0;
  clone.walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *o) {
    if (mlir::isa<cir::EhSetjmpOp, cir::EhLongjmpOp>(o))
      hasReturnsTwice = true;
    if (auto call = mlir::dyn_cast<cir::CallOp>(o)) {
      if (hasExtraAttr(call, "returns_twice"))
        hasReturnsTwice = true;
      else if (!call.isIndirect())
        if (auto callee = getSymbols().lookupNearestSymbolFrom<cir::FuncOp>(
                call, call.getCalleeAttr()))
          if (hasExtraAttr(callee, "returns_twice"))
            hasReturnsTwice = true;
    }
    if (auto label = mlir::dyn_cast<cir::LabelOp>(o))
      labels[label.getLabel()] = n;
    if (mlir::isa<cir::GotoOp>(o) || o->getNumSuccessors() > 0)
      jumps.push_back(o);
    order[o] = n++;
  });
  if (hasReturnsTwice)
    return false;
  // A jump to a label or block at or before it (a backward goto) runs the
  // operations between its target and itself again, as a loop would: each
  // such span, merged with the spans it overlaps, holds operations that can
  // run in either order.
  llvm::SmallVector<std::pair<unsigned, unsigned>> spans;
  for (mlir::Operation *j : jumps) {
    unsigned from = order.lookup(j);
    llvm::SmallVector<unsigned, 2> targets;
    if (auto go = mlir::dyn_cast<cir::GotoOp>(j)) {
      auto label = labels.find(go.getLabel());
      targets.push_back(label == labels.end() ? 0 : label->second);
    }
    for (mlir::Block *succ : j->getSuccessors())
      targets.push_back(order.lookup(&succ->front()));
    for (unsigned to : targets)
      if (to <= from)
        spans.push_back({to, from});
  }
  llvm::sort(spans);
  llvm::SmallVector<std::pair<unsigned, unsigned>> merged;
  for (auto span : spans) {
    if (!merged.empty() && span.first <= merged.back().second)
      merged.back().second = std::max(merged.back().second, span.second);
    else
      merged.push_back(span);
  }
  auto inOneSpan = [&](unsigned a, unsigned b) {
    return llvm::any_of(merged, [&](auto span) {
      return span.first <= a && a <= span.second && span.first <= b &&
             b <= span.second;
    });
  };
  // A writer inside a single-block branch of an earlier cir.if in the same
  // block that always terminates the function (cir.return / cir.unreachable)
  // without unstructured jumps cannot reach `op` on any normal or exceptional
  // path (provided no loop encloses the cir.if and no goto/branch exists).
  auto regionExitsFunction = [](mlir::Region &r) {
    if (!r.hasOneBlock())
      return false;
    mlir::Block &b = r.front();
    if (!mlir::isa<cir::ReturnOp, cir::UnreachableOp>(b.getTerminator()))
      return false;
    bool ok = true;
    r.walk([&](mlir::Operation *inner) {
      if (mlir::isa<cir::GotoOp, cir::BreakOp, cir::ContinueOp, cir::LabelOp>(
              inner) ||
          inner->getNumSuccessors() > 0)
        ok = false;
    });
    return ok;
  };
  auto isSyntheticTerminateHandler = [&](mlir::Region &r) {
    if (!r.hasOneBlock())
      return false;
    mlir::Block &b = r.front();
    if (!mlir::isa<cir::UnreachableOp>(b.getTerminator()))
      return false;
    for (mlir::Operation &inner : b.without_terminator()) {
      if (mlir::isa<cir::CatchParamOp>(inner))
        continue;
      if (auto c = mlir::dyn_cast<cir::CallOp>(inner);
          c && !c.isIndirect() && !c.getException() && c.getCleanup().empty() &&
          c.getCalleeAttr().getValue() == "_ZSt9terminatev") {
        auto target = getSymbols().lookupNearestSymbolFrom<cir::FuncOp>(
            c, c.getCalleeAttr());
        if (target && target.isDeclaration() && !target.getAliasee())
          continue;
      }
      return false;
    }
    return true;
  };
  auto writerCannotReachOp = [&](mlir::Operation *w) {
    if (!jumps.empty())
      return false;
    for (mlir::Operation *p = w->getParentOp(); p && p != clone.getOperation();
         p = p->getParentOp()) {
      if (auto tryParent = mlir::dyn_cast<cir::TryOp>(p)) {
        if (tryParent.getSynthetic() && !tryParent->isAncestor(op) &&
            !tryParent.getTryRegion().isAncestor(w->getParentRegion())) {
          for (mlir::Region &hr : tryParent.getHandlerRegions())
            if (hr.isAncestor(w->getParentRegion()) &&
                isSyntheticTerminateHandler(hr))
              return true;
        }
        continue;
      }
      auto ifParent = mlir::dyn_cast<cir::IfOp>(p);
      if (!ifParent || ifParent->isAncestor(op))
        continue;
      bool inLoop = false;
      for (mlir::Operation *anc = ifParent->getParentOp();
           anc && anc != clone.getOperation(); anc = anc->getParentOp())
        if (mlir::isa<cir::LoopOpInterface>(anc))
          inLoop = true;
      if (inLoop)
        continue;
      mlir::Operation *anchor = op;
      while (anchor && anchor->getBlock() != ifParent->getBlock())
        anchor = anchor->getParentOp();
      if (!anchor || !ifParent->isBeforeInBlock(anchor))
        continue;
      mlir::Region *wRegion =
          ifParent.getThenRegion().isAncestor(w->getParentRegion())
              ? &ifParent.getThenRegion()
              : &ifParent.getElseRegion();
      if (regionExitsFunction(*wRegion))
        return true;
    }
    return false;
  };

  unsigned at = order.lookup(op);
  for (mlir::Operation *w : ws) {
    if (writerCannotReachOp(w))
      continue;
    // A writer does not run before itself, except when a loop or a backward
    // jump runs it again: then its last run precedes its next one.
    unsigned wAt = order.lookup(w);
    if ((w != op && wAt <= at) || inOneSpan(wAt, at))
      return false;
    for (mlir::Operation *p = w->getParentOp(); p && p != clone.getOperation();
         p = p->getParentOp())
      if (mlir::isa<cir::LoopOpInterface>(p) && p->isProperAncestor(op))
        return false;
  }
  return true;
}

} // namespace cir::stdlib
