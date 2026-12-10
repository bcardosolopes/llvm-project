//===- FunctionAttrs.cpp - Function and argument attributes from bodies ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// cir-function-attrs infers, per unit, what LLVM's pre-link infers with
// inferattrs, function-attrs and GlobalOpt: function memory effects, nofree,
// nosync, norecurse, willreturn, the argument attributes captures(none),
// readonly, writeonly, readnone, returned and initializes, the fast calling
// convention for local functions only called directly, and LLVM's
// library-function attributes on C library declarations.
//
// Exactness follows LLVM (GlobalValue::isDefinitionExact): a fact is derived
// from a body only when that body is the code every call runs, so never from
// a linkonce, weak, linkonce_odr, weak_odr, available_externally or
// preemptible external definition, and a caller uses a callee's body only
// when it is exact; otherwise only the attributes the callee is declared
// with.
//
// Everything is computed as LLVM's function-attrs computes it, bottom-up over
// the components of the call graph: memory effects from each access's
// underlying object and each call's callee; argument facts by following
// every pointer based on the argument; nofree, nosync, norecurse and
// willreturn from what the callees carry. Every operation of a body must be
// one whose lowering calls nothing and, for willreturn, loops not at all.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "StdHelpers.h"
#include "StdQueries.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/BuildLibCalls.h"

#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_FUNCTIONATTRS
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// LLVM's ModRefInfo codes, as the `memory` entry stores them.
enum : int32_t { kNoModRef = 0, kRef = 1, kMod = 2, kModRef = 3 };

/// The `memory` entry of a function's extra attributes: what it may do to
/// other memory, to the objects its pointer arguments point to, to memory
/// the module cannot name (an allocator's state), and to errno.
struct Memory {
  int32_t other = kNoModRef, arg = kNoModRef, inaccessible = kNoModRef,
          errnoMem = kNoModRef;
  bool readOnly() const {
    return !((other | arg | inaccessible | errnoMem) & kMod);
  }
  bool none() const { return !(other | arg | inaccessible | errnoMem); }
};

/// The extra attribute `name` of `fn`, or null.
Attribute getExtra(cir::FuncOp fn, StringRef name) {
  if (auto extra = fn.getExtraAttrs())
    return extra->getElements().get(name);
  return nullptr;
}

void setExtra(cir::FuncOp fn, StringRef name, Attribute value) {
  NamedAttrList list;
  if (auto extra = fn.getExtraAttrs())
    list.append(extra->getElements().getValue());
  list.set(name, value);
  fn.setExtraAttrsAttr(
      cir::ExtraFuncAttributesAttr::get(list.getDictionary(fn.getContext())));
}

void eraseExtra(cir::FuncOp fn, StringRef name) {
  auto extra = fn.getExtraAttrs();
  if (!extra || !extra->getElements().contains(name))
    return;
  NamedAttrList list(extra->getElements().getValue());
  list.erase(name);
  if (list.empty())
    fn.removeExtraAttrsAttr();
  else
    fn.setExtraAttrsAttr(
        cir::ExtraFuncAttributesAttr::get(list.getDictionary(fn.getContext())));
}

bool hasConvergentAttr(mlir::Operation *op) {
  if (op->hasAttr("convergent"))
    return true;
  auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  return extra && extra.getElements().contains("convergent");
}

void stripConvergentAttr(mlir::Operation *op) {
  op->removeAttr("convergent");
  auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  if (!extra || !extra.getElements().contains("convergent"))
    return;
  NamedAttrList list(extra.getElements().getValue());
  list.erase("convergent");
  if (list.empty())
    op->removeAttr("extra_attrs");
  else
    op->setAttr("extra_attrs", cir::ExtraFuncAttributesAttr::get(
                                   list.getDictionary(op->getContext())));
}

Attribute memoryAttr(MLIRContext *ctx, const Memory &m) {
  return DenseI32ArrayAttr::get(ctx,
                                {m.other, m.arg, m.inaccessible, m.errnoMem});
}

/// Writes `m`, narrowed by any `memory` entry `fn` already carries: both
/// bound what the function may do.
void setMemory(cir::FuncOp fn, Memory m) {
  if (auto old = dyn_cast_or_null<DenseI32ArrayAttr>(getExtra(fn, "memory"));
      old && old.size() == 4) {
    m.other &= old[0];
    m.arg &= old[1];
    m.inaccessible &= old[2];
    m.errnoMem &= old[3];
  }
  setExtra(fn, "memory", memoryAttr(fn.getContext(), m));
}

bool isPointer(Type t) { return isa<cir::PointerType>(t); }

/// Whether `fn`'s body is the code every call to it runs, by LLVM's rule
/// (GlobalValue::isDefinitionExact): not replaceable at link or load time by
/// another definition (weak, linkonce, common, or an external definition the
/// dynamic linker may preempt), and not one that may be de-refined (a
/// linkonce_odr or weak_odr copy the link may replace with another unit's,
/// built with other options, or an available_externally body that stands for
/// another definition).
bool isExactDefinition(cir::FuncOp fn) {
  if (fn.isDeclaration() || fn.getAliasee() || fn->hasAttr("cir.ifunc"))
    return false;
  cir::GlobalLinkageKind linkage = fn.getLinkage();
  if (cir::isInterposableLinkage(linkage) ||
      linkage == cir::GlobalLinkageKind::AvailableExternallyLinkage ||
      linkage == cir::GlobalLinkageKind::LinkOnceODRLinkage ||
      linkage == cir::GlobalLinkageKind::WeakODRLinkage)
    return false;
  if (linkage == cir::GlobalLinkageKind::ExternalLinkage &&
      !cir::stdlib::externalBindsLocally(fn.getDsoLocal(),
                                         fn.getGlobalVisibility()))
    return false;
  return true;
}

/// Whether `fn` has a non-interposable, locally-bound definition whose body
/// determines whether it executes any convergent operation: admits `internal`,
/// `private`, and locally-bound (`dso_local`, `hidden`, or `protected`)
/// `external`, `linkonce_odr`, and `weak_odr` definitions, while rejecting
/// interposable linkages, `available_externally`, and preemptible definitions.
bool isNonInterposableDefinition(cir::FuncOp fn) {
  if (fn.isDeclaration() || fn.getAliasee() || fn->hasAttr("cir.ifunc"))
    return false;
  cir::GlobalLinkageKind linkage = fn.getLinkage();
  if (cir::isInterposableLinkage(linkage) ||
      linkage == cir::GlobalLinkageKind::AvailableExternallyLinkage)
    return false;
  if ((linkage == cir::GlobalLinkageKind::ExternalLinkage ||
       linkage == cir::GlobalLinkageKind::WeakODRLinkage ||
       linkage == cir::GlobalLinkageKind::LinkOnceODRLinkage) &&
      !cir::stdlib::externalBindsLocally(fn.getDsoLocal(),
                                         fn.getGlobalVisibility()))
    return false;
  return true;
}

/// Where a pointer may point, as LLVM's function-attrs asks it of the
/// underlying object (addLocAccess): into the function's own stack slots,
/// into the objects its pointer arguments point to (by argument), into a
/// global (an identified object that is neither), or into an object not
/// identified here (loaded, returned by a call, made from an integer),
/// which may be an argument's.
struct Bases {
  bool local = false, global = false, unidentified = false;
  llvm::SmallBitVector args;
  void merge(const Bases &o) {
    local |= o.local;
    global |= o.global;
    unidentified |= o.unidentified;
    if (args.size() < o.args.size())
      args.resize(o.args.size());
    args |= o.args;
  }
  bool operator==(const Bases &o) const {
    return local == o.local && global == o.global &&
           unidentified == o.unidentified && args == o.args;
  }
};

/// Computed once per body, to a fixpoint: a pointer loaded from a private
/// slot (isPrivateSlot) points where the pointers stored in it do, which may
/// in turn come from loads of it.
class BaseFinder {
public:
  explicit BaseFinder(cir::FuncOp fn);
  const Bases &of(Value v) const {
    auto it = bases.find(v);
    return it == bases.end() ? unidentifiedBases : it->second;
  }

private:
  Bases compute(Value v) const;
  llvm::DenseMap<Value, Bases> bases;
  llvm::DenseMap<Value, SmallVector<Value, 2>> slotStores;
  Bases unidentifiedBases;
};

bool isPrivateSlot(Value slot);

BaseFinder::BaseFinder(cir::FuncOp fn) {
  unidentifiedBases.unidentified = true;
  Block &entry = fn.getBody().front();
  for (BlockArgument arg : entry.getArguments()) {
    Bases b;
    if (isa<cir::PointerType>(arg.getType())) {
      b.args.resize(arg.getArgNumber() + 1);
      b.args.set(arg.getArgNumber());
    } else {
      b.unidentified = true;
    }
    bases[arg] = b;
  }
  SmallVector<Value> pointers;
  fn.getBody().walk<WalkOrder::PreOrder>([&](Operation *op) {
    if (auto alloca = dyn_cast<cir::AllocaOp>(op))
      if (isPrivateSlot(alloca.getResult()))
        slotStores[alloca.getResult()];
    for (Value r : op->getResults())
      if (isa<cir::PointerType>(r.getType()))
        pointers.push_back(r);
  });
  for (auto &[slot, stores] : slotStores)
    for (Operation *user : slot.getUsers())
      if (auto store = dyn_cast<cir::StoreOp>(user))
        stores.push_back(store.getValue());
  // Bases only grow, and there are finitely many: iterate in program order
  // until nothing changes.
  bool changed = true;
  while (changed) {
    changed = false;
    for (Value v : pointers) {
      Bases b = compute(v);
      Bases &old = bases[v];
      Bases merged = old;
      merged.merge(b);
      if (!(merged == old)) {
        old = merged;
        changed = true;
      }
    }
  }
}

Bases BaseFinder::compute(Value v) const {
  Bases b;
  Operation *def = v.getDefiningOp();
  auto current = [&](Value w) -> Bases {
    auto it = bases.find(w);
    if (it != bases.end())
      return it->second;
    // Not a pointer computed here (a non-pointer source, a block argument
    // of another block) or not yet reached: an empty set grows on a later
    // round when it is reached.
    if (!isa<cir::PointerType>(w.getType()) || isa<BlockArgument>(w))
      return unidentifiedBases;
    return Bases();
  };
  if (!def) {
    // A block argument of another block than the entry.
    b.unidentified = true;
  } else if (isa<cir::AllocaOp>(def)) {
    b.local = true;
  } else if (isa<cir::GetGlobalOp>(def)) {
    b.global = true;
  } else if (auto castOp = dyn_cast<cir::CastOp>(def)) {
    switch (castOp.getKind()) {
    case cir::CastKind::bitcast:
    case cir::CastKind::address_space:
    case cir::CastKind::array_to_ptrdecay:
      b = current(castOp.getSrc());
      break;
    default:
      // Made from an integer, or anything else not traced.
      b.unidentified = true;
      break;
    }
  } else if (isa<cir::PtrStrideOp, cir::GetMemberOp, cir::GetElementOp,
                 cir::BaseClassAddrOp, cir::DerivedClassAddrOp,
                 cir::VTableGetVPtrOp, cir::ComplexRealPtrOp,
                 cir::ComplexImagPtrOp, cir::AssumeAlignedOp, cir::PtrMaskOp>(
                 def)) {
    b = current(def->getOperand(0));
  } else if (auto select = dyn_cast<cir::SelectOp>(def)) {
    b = current(select.getTrueValue());
    b.merge(current(select.getFalseValue()));
  } else if (isa<cir::IfOp, cir::TernaryOp, cir::ScopeOp>(def)) {
    // What each region yields for this result.
    unsigned k = cast<OpResult>(v).getResultNumber();
    for (Region &region : def->getRegions())
      for (Block &block : region)
        if (auto yield = dyn_cast<cir::YieldOp>(block.getTerminator());
            yield && k < yield.getNumOperands())
          b.merge(current(yield.getOperand(k)));
  } else if (auto load = dyn_cast<cir::LoadOp>(def);
             load && slotStores.count(load.getAddr())) {
    // A private slot gives back what was stored in it (nothing known if
    // nothing was).
    const SmallVector<Value, 2> &stores =
        slotStores.find(load.getAddr())->second;
    if (stores.empty())
      b.unidentified = true;
    for (Value stored : stores)
      b.merge(current(stored));
  } else {
    // Loaded, returned by a call, or anything else not traced.
    b.unidentified = true;
  }
  return b;
}

/// Adds `bits` to the memory `bases` names, as LLVM's addLocAccess does: the
/// function's own stack slots not at all, an argument's object as argument
/// memory, any other object as other and errno memory, and an object not
/// identified as argument memory too.
void addAccess(Memory &m, const Bases &bases, int32_t bits) {
  if (bases.args.any() || bases.unidentified)
    m.arg |= bits;
  if (bases.global || bases.unidentified) {
    m.other |= bits;
    m.errnoMem |= bits;
  }
}

/// Memoized check for pure, non-convergent, scalar/vector LLVM intrinsics
/// (`cir.llvm.intrinsic`, e.g. `nvvm.read.ptx.sreg.tid.x`, `nvvm.fma.rn.f`,
/// `x86.sse2.pmovmskb.128`, `x86.sse42.crc32.*`) whose LLVM TableGen
/// attributes prove zero memory effects, no unwinding, termination, and no
/// synchronization or callbacks.
struct PureIntrinsicCache {
  std::unique_ptr<llvm::LLVMContext> ctx;
  llvm::StringMap<bool> cache;

  static bool isScalarOrVec(Type t) {
    auto isScalar = [](Type s) {
      return isa<cir::IntType, cir::BoolType, cir::SingleType, cir::DoubleType,
                 cir::FP16Type, cir::BF16Type, cir::LongDoubleType>(s);
    };
    if (isScalar(t))
      return true;
    if (auto vec = dyn_cast<cir::VectorType>(t))
      return isScalar(vec.getElementType());
    return false;
  }

  bool isPure(cir::LLVMIntrinsicCallOp intr) {
    if (!intr || intr->getNumResults() == 0)
      return false;
    if (!llvm::all_of(intr->getOperandTypes(), isScalarOrVec) ||
        !llvm::all_of(intr->getResultTypes(), isScalarOrVec))
      return false;
    StringRef name = intr.getIntrinsicName();
    if (auto it = cache.find(name); it != cache.end())
      return it->second;
    bool res = false;
    bool syncName =
        name.starts_with("nvvm.barrier") || name.starts_with("nvvm.bar.") ||
        name.starts_with("nvvm.membar.") || name.starts_with("nvvm.fence.") ||
        name.starts_with("nvvm.mbarrier.") ||
        name.starts_with("nvvm.cp.async.") ||
        name.starts_with("nvvm.atomic.") ||
        name.starts_with("nvvm.shfl.sync.") ||
        name.starts_with("nvvm.vote.sync.") ||
        name.starts_with("nvvm.match.sync.") ||
        name.starts_with("nvvm.redux.sync.") ||
        name.starts_with("nvvm.wgmma.") || name.starts_with("nvvm.tcgen05.") ||
        name.starts_with("nvvm.cluster.") || name == "nvvm.elect.sync" ||
        name.starts_with("amdgcn.s.barrier") ||
        name.starts_with("amdgcn.s.waitcnt") ||
        name.starts_with("amdgcn.s.sendmsg");
    if (!syncName) {
      llvm::Intrinsic::ID id =
          llvm::Intrinsic::lookupIntrinsicID(("llvm." + name).str());
      if (id != llvm::Intrinsic::not_intrinsic) {
        if (!ctx)
          ctx = std::make_unique<llvm::LLVMContext>();
        llvm::AttributeSet fn = llvm::Intrinsic::getFnAttributes(*ctx, id);
        res = !fn.hasAttribute(llvm::Attribute::Convergent) &&
              !fn.hasAttribute(llvm::Attribute::NoReturn) &&
              fn.getMemoryEffects() == llvm::MemoryEffects::none() &&
              fn.hasAttribute(llvm::Attribute::NoUnwind) &&
              fn.hasAttribute(llvm::Attribute::WillReturn) &&
              fn.hasAttribute(llvm::Attribute::NoFree) &&
              fn.hasAttribute(llvm::Attribute::NoSync) &&
              fn.hasAttribute(llvm::Attribute::NoCallback);
      }
    }
    cache.try_emplace(name, res);
    return res;
  }
};

/// Operations whose lowering calls nothing and that order no memory with
/// other threads; every other operation, calls aside, stops nofree, nosync,
/// norecurse and willreturn.
bool callsNothing(Operation *op, PureIntrinsicCache &intrCache) {
  if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op))
    return intrCache.isPure(intr);
  // A `cir.get_global` with memory effects stands for the initializer call
  // that LoweringPrepare puts in front of it.
  if (isa<cir::GetGlobalOp>(op))
    return isMemoryEffectFree(op);
  return isa<
      cir::CastOp, cir::PtrStrideOp, cir::PtrMaskOp, cir::ConstantOp,
      cir::AllocaOp, cir::LoadOp, cir::StoreOp, cir::ReturnOp, cir::IfOp,
      cir::ConditionOp, cir::YieldOp, cir::BreakOp, cir::ContinueOp,
      cir::ResumeOp, cir::ResumeFlatOp, cir::ScopeOp, cir::CaseOp,
      cir::SwitchOp, cir::IsConstantOp, cir::SwitchFlatOp, cir::BrOp,
      cir::UnaryOp, cir::BrCondOp, cir::WhileOp, cir::DoWhileOp, cir::ForOp,
      cir::CmpOp, cir::CmpThreeWayOp, cir::BinOpOverflowOp, cir::BinOp,
      cir::ShiftOp, cir::SelectOp, cir::TernaryOp, cir::VTableAddrPointOp,
      cir::VTableGetVPtrOp, cir::VTableGetVirtualFnAddrOp, cir::VTTAddrPointOp,
      cir::SetBitfieldOp, cir::GetBitfieldOp, cir::GetMemberOp,
      cir::ExtractMemberOp, cir::InsertMemberOp, cir::GetElementOp, cir::CopyOp,
      cir::MemCpyInlineOp, cir::MemSetInlineOp, cir::MemSetOp, cir::MemCpyOp,
      cir::MemMoveOp, cir::ReturnAddrOp, cir::FrameAddrOp,
      cir::AddrOfReturnAddrOp, cir::StackSaveOp, cir::StackRestoreOp,
      cir::LifetimeStartOp, cir::LifetimeEndOp, cir::DebugDeclareOp,
      cir::DebugValueOp, cir::UnreachableOp, cir::GetRuntimeMemberOp,
      cir::GetMethodOp, cir::VecCreateOp, cir::VecInsertOp, cir::VecExtractOp,
      cir::VecCmpOp, cir::VecShuffleOp, cir::VecShuffleDynamicOp,
      cir::VecTernaryOp, cir::VecSplatOp, cir::BaseClassAddrOp,
      cir::DerivedClassAddrOp, cir::BaseDataMemberOp, cir::DerivedDataMemberOp,
      cir::BaseMethodOp, cir::DerivedMethodOp, cir::ComplexCreateOp,
      cir::ComplexRealOp, cir::ComplexImagOp, cir::ComplexRealPtrOp,
      cir::ComplexImagPtrOp, cir::ComplexAddOp, cir::ComplexSubOp,
      cir::BitClrsbOp, cir::BitClzOp, cir::BitCtzOp, cir::BitFfsOp,
      cir::BitParityOp, cir::BitPopcountOp, cir::BitReverseOp, cir::ByteSwapOp,
      cir::RotateOp, cir::IsFPClassOp, cir::SignBitOp, cir::AssumeOp,
      cir::AssumeAlignedOp, cir::AssumeSepStorageOp,
      cir::AssumeDereferenceableOp, cir::ExpectOp, cir::PrefetchOp,
      cir::ObjSizeOp, cir::PtrDiffOp, cir::FreezeOp, cir::FAbsOp, cir::AbsOp,
      cir::SMaxOp, cir::SMinOp, cir::UMaxOp, cir::UMinOp, cir::SAddSatOp,
      cir::UAddSatOp, cir::SSubSatOp, cir::USubSatOp, cir::FshlOp, cir::FshrOp,
      cir::CopysignOp, cir::FMaxNumOp, cir::FMinNumOp, cir::FMaximumOp,
      cir::FMinimumOp, cir::CeilOp, cir::FloorOp, cir::RoundOp,
      cir::RoundEvenOp, cir::TruncOp, cir::NearbyintOp, cir::RintOp,
      cir::SqrtOp, cir::ExpOp, cir::Exp2Op, cir::LogOp, cir::Log2Op,
      cir::Log10Op, cir::SinOp, cir::CosOp, cir::TanOp, cir::ASinOp,
      cir::ACosOp, cir::ATanOp, cir::ATan2Op, cir::SinhOp, cir::CoshOp,
      cir::TanhOp, cir::PowOp, cir::FMAOp, cir::FMulAddOp, cir::CanonicalizeOp,
      cir::MaximumNumOp, cir::MinimumNumOp, cir::VecReduceAddOp,
      cir::VecReduceMulOp, cir::VecReduceAndOp, cir::VecReduceOrOp,
      cir::VecReduceXorOp, cir::VecReduceSMaxOp, cir::VecReduceSMinOp,
      cir::VecReduceUMaxOp, cir::VecReduceUMinOp, cir::VecReduceFMaxOp,
      cir::VecReduceFMinOp, cir::VecReduceFMaximumOp, cir::VecReduceFMinimumOp,
      cir::InvariantGroupOp, cir::StripInvariantGroupOp, cir::CleanupScopeOp,
      cir::TryOp>(op);
}

/// Control flow that may go around: loops, gotos and branches (a flattened
/// body), which willreturn's no-loop rule cannot bound.
bool mayLoop(Operation *op) {
  return isa<cir::WhileOp, cir::DoWhileOp, cir::ForOp, cir::BrOp, cir::BrCondOp,
             cir::SwitchFlatOp, cir::GotoOp, cir::LabelOp, cir::IndirectBrOp,
             cir::IndirectGotoOp>(op);
}

/// Does `op` carry a set volatile flag, or order memory as an atomic access?
bool ordersMemory(Operation *op) {
  if (auto load = dyn_cast<cir::LoadOp>(op))
    return load.getIsVolatile() || load.getMemOrder();
  if (auto store = dyn_cast<cir::StoreOp>(op))
    return store.getIsVolatile() || store.getMemOrder();
  for (StringRef n : {"is_volatile", "isVolatile", "volatile"}) {
    Attribute a = op->getAttr(n);
    if (!a)
      continue;
    auto b = dyn_cast<BoolAttr>(a);
    if (!b || b.getValue())
      return true;
  }
  return false;
}

/// The calling convention of a call op, and whether it must be a tail call.
cir::CallingConv callingConvOf(Operation *call) {
  if (auto c = dyn_cast<cir::CallOp>(call))
    return c.getCallingConv();
  return cast<cir::TryCallOp>(call).getCallingConv();
}
bool isMustTail(Operation *call) {
  if (auto c = dyn_cast<cir::CallOp>(call))
    return bool(c.getMustTailAttr());
  return false;
}
void setCallingConv(Operation *call, cir::CallingConv cc) {
  if (auto c = dyn_cast<cir::CallOp>(call))
    c.setCallingConv(cc);
  else
    cast<cir::TryCallOp>(call).setCallingConv(cc);
}

/// What one body does, as the propagated attributes need it.
struct BodyFacts {
  /// Direct callees, by symbol, in body order (duplicates kept).
  SmallVector<StringAttr> callees;
  /// Direct call sites paired with whether the call op itself carried
  /// `convergent` before interprocedural pruning.
  SmallVector<std::pair<StringAttr, bool>> callSites;
  bool indirectCall = false;
  /// An operation whose lowering may call something or that orders memory.
  bool opaque = false;
  bool orders = false;
  bool loops = false;
};

BodyFacts scanBody(cir::FuncOp fn, PureIntrinsicCache &intrCache) {
  BodyFacts facts;
  fn.getBody().walk([&](Operation *op) {
    if (isa<cir::CallOp, cir::TryCallOp>(op)) {
      if (auto callee = op->getAttrOfType<FlatSymbolRefAttr>("callee")) {
        facts.callees.push_back(callee.getAttr());
        facts.callSites.emplace_back(callee.getAttr(), hasConvergentAttr(op));
      } else {
        facts.indirectCall = true;
      }
      facts.orders |= ordersMemory(op);
      return;
    }
    if (!callsNothing(op, intrCache))
      facts.opaque = true;
    facts.orders |= ordersMemory(op);
    facts.loops |= mayLoop(op);
  });
  return facts;
}

/// The LLVM type of a CIR parameter or result type, for scalars and
/// pointers only.
llvm::Type *toLLVMType(Type t, llvm::LLVMContext &ctx) {
  if (isa<cir::VoidType>(t))
    return llvm::Type::getVoidTy(ctx);
  if (isa<cir::PointerType>(t))
    return llvm::PointerType::get(ctx, 0);
  if (auto i = dyn_cast<cir::IntType>(t))
    return llvm::IntegerType::get(ctx, i.getWidth());
  if (isa<cir::BoolType>(t))
    return llvm::IntegerType::get(ctx, 1);
  if (isa<cir::SingleType>(t))
    return llvm::Type::getFloatTy(ctx);
  if (isa<cir::DoubleType>(t))
    return llvm::Type::getDoubleTy(ctx);
  return nullptr;
}

/// Whether `slot` is a stack slot of the function only loaded from and
/// stored to: what a load of it gives is what was stored in it, and nothing
/// else can see what it holds. Structured mem2reg leaves some such slots
/// (those whose loads feed an address the call convention lowering
/// coerces); LLVM's SROA would promote them.
bool isPrivateSlot(Value slot) {
  if (!slot.getDefiningOp<cir::AllocaOp>())
    return false;
  for (OpOperand &use : slot.getUses()) {
    Operation *user = use.getOwner();
    if (auto load = dyn_cast<cir::LoadOp>(user)) {
      if (load.getIsVolatile() || load.getMemOrder())
        return false;
      continue;
    }
    if (auto store = dyn_cast<cir::StoreOp>(user)) {
      if (use.getOperandNumber() != store.getAddrMutable().getOperandNumber() ||
          store.getIsVolatile() || store.getMemOrder())
        return false;
      continue;
    }
    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::DebugDeclareOp,
            cir::DebugValueOp>(user))
      continue;
    return false;
  }
  return true;
}

/// What a body does with one pointer argument, by LLVM's rules
/// (CaptureTracking, function-attrs' determinePointerAccessAttrs): following
/// every pointer based on it, whether one may be captured (stored, returned,
/// compared, turned into an integer, or given to a call that may keep it),
/// and whether memory may be read or written through one.
struct ArgUse {
  bool captured = false, reads = false, writes = false;
  /// Only whether the address is null escapes (LLVM's
  /// `captures(address_is_null)`): no `captures(none)`, but the accesses
  /// are still all seen.
  bool addressIsNull = false;
};

/// What a callee does with its parameter `i`, as it is declared; none when
/// the call may run another body (the component being inferred).
using ParamFacts =
    llvm::function_ref<std::optional<ArgUse>(cir::CallOp call, unsigned i)>;

ArgUse walkArgument(BlockArgument arg, ParamFacts param) {
  ArgUse use;
  SmallVector<Value> work{arg};
  llvm::SmallPtrSet<void *, 16> seen;
  seen.insert(arg.getAsOpaquePointer());
  auto derive = [&](Value v) {
    if (seen.insert(v.getAsOpaquePointer()).second)
      work.push_back(v);
  };
  auto unknown = [&] { use.captured = use.reads = use.writes = true; };
  while (!work.empty() && !(use.captured && use.reads && use.writes)) {
    Value v = work.pop_back_val();
    for (OpOperand &operand : v.getUses()) {
      Operation *user = operand.getOwner();
      unsigned no = operand.getOperandNumber();
      if (auto cast = dyn_cast<cir::CastOp>(user)) {
        switch (cast.getKind()) {
        case cir::CastKind::bitcast:
        case cir::CastKind::address_space:
        case cir::CastKind::array_to_ptrdecay:
          derive(cast.getResult());
          break;
        default:
          // ptr_to_int, ptr_to_bool and the others reveal the address.
          use.captured = true;
          break;
        }
        continue;
      }
      if (isa<cir::PtrStrideOp, cir::GetMemberOp, cir::GetElementOp,
              cir::BaseClassAddrOp, cir::DerivedClassAddrOp>(user)) {
        if (no == 0)
          derive(user->getResult(0));
        else
          unknown();
        // Without `nonnull` the conversion compares the pointer with null.
        if (auto base = dyn_cast<cir::BaseClassAddrOp>(user);
            base && !base.getAssumeNotNull())
          use.addressIsNull = true;
        if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(user);
            derived && !derived.getAssumeNotNull())
          use.addressIsNull = true;
        continue;
      }
      if (auto select = dyn_cast<cir::SelectOp>(user)) {
        if (no == 0)
          unknown();
        else
          derive(select.getResult());
        continue;
      }
      if (auto load = dyn_cast<cir::LoadOp>(user)) {
        use.reads = true;
        // A volatile or atomic access counts as a write, as LLVM's does; a
        // volatile one makes the address observable, a capture.
        if (load.getIsVolatile() || load.getMemOrder())
          use.writes = true;
        if (load.getIsVolatile())
          use.captured = true;
        continue;
      }
      if (auto store = dyn_cast<cir::StoreOp>(user)) {
        if (no == store.getAddrMutable().getOperandNumber()) {
          use.writes = true;
          if (store.getIsVolatile() || store.getMemOrder())
            use.reads = true;
          if (store.getIsVolatile())
            use.captured = true;
        } else if (isPrivateSlot(store.getAddr())) {
          // Kept in a slot nothing else sees: what its loads give is based
          // on the argument.
          for (Operation *slotUser : store.getAddr().getUsers())
            if (auto load = dyn_cast<cir::LoadOp>(slotUser))
              derive(load.getResult());
        } else {
          use.captured = true;
        }
        continue;
      }
      if (auto copy = dyn_cast<cir::CopyOp>(user)) {
        if (ordersMemory(copy))
          use.captured = use.reads = use.writes = true;
        else if (no == copy.getDstMutable().getOperandNumber())
          use.writes = true;
        else
          use.reads = true;
        continue;
      }
      if (auto yield = dyn_cast<cir::YieldOp>(user)) {
        // A value a region of an if, a ternary or a scope yields becomes
        // the op's result.
        Operation *parent = yield->getParentOp();
        if (isa<cir::IfOp, cir::TernaryOp, cir::ScopeOp>(parent) &&
            no < parent->getNumResults())
          derive(parent->getResult(no));
        else
          unknown();
        continue;
      }
      if (auto call = dyn_cast<cir::CallOp>(user)) {
        // A direct call's operands are its arguments; through a pointer,
        // the first is the callee.
        if (!call.getCalleeAttr()) {
          unknown();
          continue;
        }
        std::optional<ArgUse> p = param(call, no);
        if (!p) {
          unknown();
          continue;
        }
        use.captured |= p->captured;
        use.reads |= p->reads;
        use.writes |= p->writes;
        continue;
      }
      // Memory intrinsics: the destination is written, the source read; a
      // volatile one counts as both.
      auto memOp = [&](Value dst, Value src) {
        if (ordersMemory(user)) {
          use.captured = use.reads = use.writes = true;
          return;
        }
        if (v == dst)
          use.writes = true;
        if (v == src)
          use.reads = true;
        if (v != dst && v != src)
          unknown();
      };
      if (auto op = dyn_cast<cir::MemCpyOp>(user)) {
        memOp(op.getDst(), op.getSrc());
        continue;
      }
      if (auto op = dyn_cast<cir::MemMoveOp>(user)) {
        memOp(op.getDst(), op.getSrc());
        continue;
      }
      if (auto op = dyn_cast<cir::MemCpyInlineOp>(user)) {
        memOp(op.getDst(), op.getSrc());
        continue;
      }
      if (auto op = dyn_cast<cir::MemSetOp>(user)) {
        memOp(op.getDst(), Value());
        continue;
      }
      if (auto op = dyn_cast<cir::MemSetInlineOp>(user)) {
        memOp(op.getDst(), Value());
        continue;
      }
      if (auto op = dyn_cast<cir::GetBitfieldOp>(user)) {
        use.reads = true;
        if (op.getIsVolatile())
          use.captured = use.writes = true;
        continue;
      }
      if (auto op = dyn_cast<cir::SetBitfieldOp>(user)) {
        if (v == op.getAddr()) {
          // A bit-field store reads the bits around the field.
          use.reads = use.writes = true;
          if (op.getIsVolatile())
            use.captured = true;
        } else {
          unknown();
        }
        continue;
      }
      if (isa<cir::VTableGetVPtrOp, cir::ComplexRealPtrOp,
              cir::ComplexImagPtrOp, cir::AssumeAlignedOp, cir::PtrMaskOp>(
              user)) {
        if (no == 0)
          derive(user->getResult(0));
        else
          unknown();
        continue;
      }
      if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::DebugValueOp,
              cir::DebugDeclareOp>(user))
        continue;
      if (isa<cir::PrefetchOp>(user)) {
        use.reads = true;
        continue;
      }
      // Returned, compared, given to an op not modeled here.
      unknown();
    }
  }
  return use;
}

/// The memory effects of one body, as LLVM's function-attrs computes them
/// (checkFunctionMemoryAccess): every access by its underlying object, the
/// function's own stack slots left out, and every call by what its callee is
/// declared (or was found) to do. A call to `member` is one inside the
/// component being inferred: it may read and write what its pointer
/// arguments point to. None when an op may do anything: an indirect call, a
/// callee without known effects, an op not modeled here, or a volatile or
/// atomic access.
std::optional<Memory>
localMemory(cir::FuncOp fn, llvm::function_ref<bool(StringAttr)> member,
            llvm::function_ref<std::optional<Memory>(StringAttr)> calleeMemory,
            llvm::function_ref<cir::FuncOp(StringAttr)> lookup,
            PureIntrinsicCache &intrCache) {
  BaseFinder bases(fn);
  Memory m;
  bool known = true;
  // A strictfp function's floating-point operations are constrained ones.
  if (getExtra(fn, "strictfp"))
    m.inaccessible |= kModRef;
  fn.getBody().walk([&](Operation *op) {
    if (ordersMemory(op)) {
      known = false;
      return WalkResult::interrupt();
    }
    // Under FENV_ACCESS an op lowers to a constrained intrinsic, which reads
    // and writes the floating-point environment: inaccessible memory.
    if (op->hasAttr("fpExceptionBehavior") || op->hasAttr("roundingMode") ||
        op->hasAttr("cir.fp_exception") || op->hasAttr("cir.rounding_mode") ||
        op->hasAttr("cir.call_strictfp"))
      m.inaccessible |= kModRef;
    if (auto load = dyn_cast<cir::LoadOp>(op)) {
      addAccess(m, bases.of(load.getAddr()), kRef);
    } else if (auto store = dyn_cast<cir::StoreOp>(op)) {
      addAccess(m, bases.of(store.getAddr()), kMod);
    } else if (auto copy = dyn_cast<cir::CopyOp>(op)) {
      addAccess(m, bases.of(copy.getDst()), kMod);
      addAccess(m, bases.of(copy.getSrc()), kRef);
    } else if (auto mem = dyn_cast<cir::MemCpyOp>(op)) {
      addAccess(m, bases.of(mem.getDst()), kMod);
      addAccess(m, bases.of(mem.getSrc()), kRef);
    } else if (auto mem = dyn_cast<cir::MemMoveOp>(op)) {
      addAccess(m, bases.of(mem.getDst()), kMod);
      addAccess(m, bases.of(mem.getSrc()), kRef);
    } else if (auto mem = dyn_cast<cir::MemCpyInlineOp>(op)) {
      addAccess(m, bases.of(mem.getDst()), kMod);
      addAccess(m, bases.of(mem.getSrc()), kRef);
    } else if (auto mem = dyn_cast<cir::MemSetOp>(op)) {
      addAccess(m, bases.of(mem.getDst()), kMod);
    } else if (auto mem = dyn_cast<cir::MemSetInlineOp>(op)) {
      addAccess(m, bases.of(mem.getDst()), kMod);
    } else if (auto bf = dyn_cast<cir::GetBitfieldOp>(op)) {
      addAccess(m, bases.of(bf.getAddr()), kRef);
    } else if (auto bf = dyn_cast<cir::SetBitfieldOp>(op)) {
      addAccess(m, bases.of(bf.getAddr()), kModRef);
    } else if (isa<cir::TrapOp, cir::AssumeOp, cir::AssumeAlignedOp,
                   cir::AssumeSepStorageOp, cir::AssumeDereferenceableOp>(op)) {
      // llvm.trap and llvm.assume write inaccessible memory, which keeps
      // them in place.
      m.inaccessible |= kMod;
    } else if (isa<cir::StackSaveOp, cir::StackRestoreOp>(op)) {
      // LLVM declares llvm.stacksave and llvm.stackrestore with no memory
      // effects bound.
      m.other |= kModRef;
      m.arg |= kModRef;
      m.inaccessible |= kModRef;
      m.errnoMem |= kModRef;
    } else if (isa<cir::InvariantGroupOp>(op)) {
      // llvm.launder.invariant.group: inaccessible memory only.
      m.inaccessible |= kModRef;
    } else if (auto method = dyn_cast<cir::GetMethodOp>(op)) {
      // A virtual method is found by loading the object's vtable pointer and
      // then the function from the vtable.
      Bases unidentified;
      unidentified.unidentified = true;
      addAccess(m, bases.of(method.getObject()), kRef);
      addAccess(m, unidentified, kRef);
    } else if (auto prefetch = dyn_cast<cir::PrefetchOp>(op)) {
      m.inaccessible |= kModRef;
      addAccess(m, bases.of(prefetch.getAddr()), kRef);
    } else if (auto call = dyn_cast<cir::CallOp>(op)) {
      FlatSymbolRefAttr name = call.getCalleeAttr();
      if (!name) {
        known = false;
        return WalkResult::interrupt();
      }
      if (member(name.getAttr())) {
        for (Value arg : call.getArgOperands())
          if (isPointer(arg.getType()))
            addAccess(m, bases.of(arg), kModRef);
        return WalkResult::advance();
      }
      std::optional<Memory> ce = calleeMemory(name.getAttr());
      if (!ce) {
        known = false;
        return WalkResult::interrupt();
      }
      m.other |= ce->other;
      m.inaccessible |= ce->inaccessible;
      m.errnoMem |= ce->errnoMem;
      // What the callee does to other memory it may do to memory the
      // caller's arguments point to, captured earlier (LLVM's rule).
      m.arg |= ce->other;
      if (ce->arg) {
        cir::FuncOp callee = lookup(name.getAttr());
        unsigned numParams =
            callee ? callee.getFunctionType().getNumInputs() : 0;
        for (auto [j, arg] : llvm::enumerate(call.getArgOperands())) {
          if (!isPointer(arg.getType()))
            continue;
          int32_t bits = ce->arg;
          if (callee && j < numParams) {
            if (callee.getArgAttr(j, "cir.readnone"))
              bits = kNoModRef;
            else if (callee.getArgAttr(j, "cir.readonly"))
              bits &= kRef;
            else if (callee.getArgAttr(j, "cir.writeonly"))
              bits &= kMod;
          }
          addAccess(m, bases.of(arg), bits);
        }
      }
    } else if (auto asmOp = dyn_cast<cir::InlineAsmOp>(op)) {
      // Non-side-effect inline asm carrying `cir.asm_readnone` or
      // `cir.asm_readonly` (and empty indirect `out` operands) matches LLVM
      // `memory(none)` / `memory(read)` (`CIRGenAsm.cpp:857-863`). It stays
      // excluded from `callsNothing`, so `nofree`, `nosync`, `norecurse`,
      // `nocallback`, pointer `nocapture`/`readonly`, and (without
      // `mustprogress`) `willreturn` remain conservative.
      if (asmOp.getSideEffects() ||
          !(asmOp->hasAttr("cir.asm_readnone") ||
            asmOp->hasAttr("cir.asm_readonly")) ||
          (!asmOp.getAsmOperands().empty() &&
           !asmOp.getAsmOperands()[0].empty())) {
        known = false;
        return WalkResult::interrupt();
      }
      if (asmOp->hasAttr("cir.asm_readonly")) {
        m.other |= kRef;
        m.arg |= kRef;
        m.inaccessible |= kRef;
        m.errnoMem |= kRef;
      }
    } else if (!callsNothing(op, intrCache)) {
      known = false;
      return WalkResult::interrupt();
    }
    return WalkResult::advance();
  });
  if (!known)
    return std::nullopt;
  return m;
}

/// Type sizes and field offsets, remembered: each DataLayout query may check
/// the whole layout again.
struct LayoutCache {
  explicit LayoutCache(const DataLayout &dl) : dl(dl) {}
  const DataLayout &dl;
  llvm::DenseMap<Type, std::optional<int64_t>> sizes;
  llvm::DenseMap<std::pair<Type, unsigned>, int64_t> offsets;
  std::optional<int64_t> sizeOf(Type t) {
    auto [it, inserted] = sizes.try_emplace(t);
    if (!inserted)
      return it->second;
    std::optional<int64_t> size;
    auto rec = dyn_cast<cir::RecordType>(t);
    if (!(rec && rec.isIncomplete()) && !isa<cir::VoidType, cir::FuncType>(t))
      size = int64_t(dl.getTypeSize(t));
    return sizes[t] = size;
  }
  int64_t offsetOf(cir::RecordType rec, unsigned index) {
    auto [it, inserted] = offsets.try_emplace({rec, index});
    if (inserted)
      it->second = rec.isUnion() ? 0 : int64_t(rec.getElementOffset(dl, index));
    return it->second;
  }
};

/// The byte ranges of argument `arg`'s memory that the function writes,
/// through the argument, before anything reads them through it, on the way
/// to every return: LLVM's `initializes`. Only the straight-line start of
/// the body is followed, up to the first op with regions, the first read of
/// bytes not yet written, or the first op that may use a pointer based on
/// the argument otherwise (a call, a volatile access, a store of it outside
/// a private slot).
SmallVector<std::pair<int64_t, int64_t>>
initializedRanges(cir::FuncOp fn, BlockArgument arg, LayoutCache &layout) {
  // Pointers based on the argument, at a known byte offset or not.
  llvm::DenseMap<Value, std::optional<int64_t>> based;
  based[arg] = 0;
  SmallVector<std::pair<int64_t, int64_t>> written;
  auto isWritten = [&](int64_t lo, int64_t hi) {
    // `written` is kept sorted and merged.
    for (auto [a, b] : written)
      if (a <= lo && hi <= b)
        return true;
    return false;
  };
  auto addWritten = [&](int64_t lo, int64_t hi) {
    if (lo >= hi)
      return;
    written.push_back({lo, hi});
    llvm::sort(written);
    SmallVector<std::pair<int64_t, int64_t>> merged;
    for (auto [a, b] : written) {
      if (!merged.empty() && a <= merged.back().second)
        merged.back().second = std::max(merged.back().second, b);
      else
        merged.push_back({a, b});
    }
    written = std::move(merged);
  };
  auto sizeOf = [&](Type t) { return layout.sizeOf(t); };
  auto pointee = [](Value p) -> Type {
    auto ptr = dyn_cast<cir::PointerType>(p.getType());
    return ptr ? ptr.getPointee() : Type();
  };
  auto constantInt = [](Value v) -> std::optional<int64_t> {
    auto c = v.getDefiningOp<cir::ConstantOp>();
    auto i = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
    if (!i)
      return std::nullopt;
    return i.getSInt();
  };
  auto usesBased = [&](Operation *op) {
    return llvm::any_of(op->getOperands(),
                        [&](Value v) { return based.count(v); });
  };
  // Private slots that hold a pointer based on the argument, as the prefix
  // last stored it.
  llvm::DenseMap<Value, std::optional<int64_t>> slots;
  for (Operation &op : fn.getBody().front()) {
    if (op.getNumRegions())
      break;
    if (isa<cir::ReturnOp>(op))
      break;
    // A load of a private slot holding a based pointer gives it back; any
    // other store to the slot makes it hold something else.
    if (auto load = dyn_cast<cir::LoadOp>(op)) {
      auto it = slots.find(load.getAddr());
      if (it != slots.end()) {
        based[load.getResult()] = it->second;
        continue;
      }
    }
    if (auto store = dyn_cast<cir::StoreOp>(op);
        store && !based.count(store.getAddr())) {
      bool isBased = based.count(store.getValue());
      if (isBased && isPrivateSlot(store.getAddr())) {
        slots[store.getAddr()] = based.lookup(store.getValue());
        continue;
      }
      // The pointer kept anywhere else may be read back and used to read
      // the memory: stop, as LLVM does.
      if (isBased)
        break;
      slots.erase(store.getAddr());
      continue;
    }
    if (!usesBased(&op))
      continue;
    // Pointers based on the argument.
    if (auto cast = dyn_cast<cir::CastOp>(op)) {
      if (cast.getKind() == cir::CastKind::bitcast ||
          cast.getKind() == cir::CastKind::address_space) {
        based[cast.getResult()] = based.lookup(cast.getSrc());
        continue;
      }
      break;
    }
    if (auto member = dyn_cast<cir::GetMemberOp>(op)) {
      std::optional<int64_t> base = based.lookup(member.getAddr());
      auto rec = dyn_cast_or_null<cir::RecordType>(pointee(member.getAddr()));
      std::optional<int64_t> off;
      if (base && rec && !rec.isIncomplete())
        off = *base + layout.offsetOf(rec, member.getIndex());
      based[member.getResult()] = off;
      continue;
    }
    if (auto stride = dyn_cast<cir::PtrStrideOp>(op)) {
      if (based.count(stride.getStride()))
        break;
      std::optional<int64_t> base = based.lookup(stride.getBase());
      std::optional<int64_t> n = constantInt(stride.getStride());
      std::optional<int64_t> size;
      if (Type t = pointee(stride.getBase()))
        size = sizeOf(t);
      std::optional<int64_t> off;
      if (base && n && size)
        off = *base + *n * *size;
      based[stride.getResult()] = off;
      continue;
    }
    // Accesses through them.
    if (auto store = dyn_cast<cir::StoreOp>(op)) {
      if (store.getIsVolatile() || store.getMemOrder())
        break;
      if (based.count(store.getValue()))
        break;
      std::optional<int64_t> off = based.lookup(store.getAddr());
      std::optional<int64_t> size = sizeOf(store.getValue().getType());
      if (off && size)
        addWritten(*off, *off + *size);
      continue;
    }
    if (auto load = dyn_cast<cir::LoadOp>(op)) {
      std::optional<int64_t> off = based.lookup(load.getAddr());
      std::optional<int64_t> size = sizeOf(load.getType());
      if (load.getIsVolatile() || load.getMemOrder() || !off || !size ||
          !isWritten(*off, *off + *size))
        break;
      continue;
    }
    if (auto copy = dyn_cast<cir::CopyOp>(op)) {
      if (ordersMemory(copy))
        break;
      std::optional<int64_t> size;
      if (Type t = pointee(copy.getDst()))
        size = sizeOf(t);
      if (based.count(copy.getSrc())) {
        std::optional<int64_t> src = based.lookup(copy.getSrc());
        if (!src || !size || !isWritten(*src, *src + *size))
          break;
      }
      if (based.count(copy.getDst())) {
        std::optional<int64_t> dst = based.lookup(copy.getDst());
        if (dst && size)
          addWritten(*dst, *dst + *size);
      }
      continue;
    }
    if (auto set = dyn_cast<cir::MemSetOp>(op)) {
      if (based.count(set.getLen()) || based.count(set.getVal()))
        break;
      std::optional<int64_t> dst = based.lookup(set.getDst());
      std::optional<int64_t> len = constantInt(set.getLen());
      if (dst && len)
        addWritten(*dst, *dst + *len);
      continue;
    }
    // Anything else that may use one: a call, a comparison.
    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::DebugValueOp,
            cir::DebugDeclareOp>(op))
      continue;
    break;
  }
  return written;
}

int32_t modRefCode(llvm::ModRefInfo mr) {
  return (llvm::isRefSet(mr) ? kRef : 0) | (llvm::isModSet(mr) ? kMod : 0);
}

struct FunctionAttrsPass : public impl::FunctionAttrsBase<FunctionAttrsPass> {
  using FunctionAttrsBase::FunctionAttrsBase;

  void runOnOperation() override;

private:
  /// Gives C library declarations that LLVM knows the attributes LLVM's
  /// inferattrs gives them.
  void inferLibFuncAttrs(ModuleOp module);
  /// Changes local functions that only direct calls reach to the fast
  /// calling convention, with their calls.
  void inferFastCC(ModuleOp module);
};

void FunctionAttrsPass::inferLibFuncAttrs(ModuleOp module) {
  MLIRContext *ctx = module.getContext();
  UnitAttr unit = UnitAttr::get(ctx);
  // -fno-builtin and -fno-builtin-<name> mark every definition of the unit
  // with "no-builtins" or "no-builtin-<name>"; clang then builds the unit's
  // library table without those functions, so LLVM's inferattrs gives them
  // nothing.
  bool noBuiltins = false;
  llvm::StringSet<> noBuiltin;
  bool anyStrictFP = false;
  for (auto fn : module.getOps<cir::FuncOp>()) {
    if (auto extra = fn.getExtraAttrs()) {
      for (NamedAttribute attr : extra->getElements()) {
        StringRef n = attr.getName().getValue();
        if (n == "no-builtins")
          noBuiltins = true;
        else if (n.consume_front("no-builtin-"))
          noBuiltin.insert(n);
        else if (n == "strictfp")
          anyStrictFP = true;
      }
    }
    if (!anyStrictFP && !fn.isDeclaration()) {
      fn.walk([&](cir::CallOp call) {
        if (call->hasAttr("cir.call_strictfp") ||
            (call.getExtraAttrs() &&
             call.getExtraAttrs()->getElements().get("strictfp") != nullptr))
          anyStrictFP = true;
      });
    }
  }
  if (noBuiltins)
    return;
  std::string tripleStr;
  if (auto t = module->getAttrOfType<StringAttr>("cir.triple"))
    tripleStr = t.getValue().str();
  llvm::Triple moduleTriple(llvm::Triple::normalize(tripleStr));
  bool isNVPTX = moduleTriple.isNVPTX();
  bool isGlibc = moduleTriple.isGNUEnvironment();
  auto isScalarMathType = [](Type t) {
    return isa<cir::IntType, cir::BoolType, cir::SingleType, cir::DoubleType,
               cir::FP16Type, cir::BF16Type>(t);
  };
  auto isPureNvLibdeviceScalarMath = [](StringRef name) {
    if (!name.starts_with("__nv_"))
      return false;
    return llvm::StringSwitch<bool>(name)
        .Cases({"__nv_sinf",      "__nv_cosf",         "__nv_tanf",
                "__nv_asinf",     "__nv_acosf",        "__nv_atanf",
                "__nv_atan2f",    "__nv_sinhf",        "__nv_coshf",
                "__nv_tanhf",     "__nv_asinhf",       "__nv_acoshf",
                "__nv_atanhf",    "__nv_expf",         "__nv_exp2f",
                "__nv_exp10f",    "__nv_expm1f",       "__nv_logf",
                "__nv_log2f",     "__nv_log10f",       "__nv_log1pf",
                "__nv_powf",      "__nv_sqrtf",        "__nv_rsqrtf",
                "__nv_cbrtf",     "__nv_rcbrtf",       "__nv_fabsf",
                "__nv_floorf",    "__nv_ceilf",        "__nv_truncf",
                "__nv_roundf",    "__nv_rintf",        "__nv_nearbyintf",
                "__nv_fmodf",     "__nv_remainderf",   "__nv_fminf",
                "__nv_fmaxf",     "__nv_fdimf",        "__nv_fmaf",
                "__nv_fmaf_rn",   "__nv_fmaf_rz",      "__nv_fmaf_rd",
                "__nv_fmaf_ru",   "__nv_erff",         "__nv_erfcf",
                "__nv_erfinvf",   "__nv_erfcinvf",     "__nv_erfcxf",
                "__nv_normcdff",  "__nv_normcdfinvf",  "__nv_hypotf",
                "__nv_rhypotf",   "__nv_copysignf",    "__nv_ldexpf",
                "__nv_scalbnf",   "__nv_ilogbf",       "__nv_logbf",
                "__nv_finitef",   "__nv_isinff",       "__nv_isnanf",
                "__nv_signbitf",  "__nv_fast_sinf",    "__nv_fast_cosf",
                "__nv_fast_tanf", "__nv_fast_expf",    "__nv_fast_exp10f",
                "__nv_fast_logf", "__nv_fast_log2f",   "__nv_fast_log10f",
                "__nv_fast_powf", "__nv_fast_fdividef"},
               true)
        .Cases({"__nv_sin",       "__nv_cos",        "__nv_tan",
                "__nv_asin",      "__nv_acos",       "__nv_atan",
                "__nv_atan2",     "__nv_sinh",       "__nv_cosh",
                "__nv_tanh",      "__nv_asinh",      "__nv_acosh",
                "__nv_atanh",     "__nv_exp",        "__nv_exp2",
                "__nv_exp10",     "__nv_expm1",      "__nv_log",
                "__nv_log2",      "__nv_log10",      "__nv_log1p",
                "__nv_pow",       "__nv_sqrt",       "__nv_rsqrt",
                "__nv_cbrt",      "__nv_rcbrt",      "__nv_fabs",
                "__nv_floor",     "__nv_ceil",       "__nv_trunc",
                "__nv_round",     "__nv_rint",       "__nv_nearbyint",
                "__nv_fmod",      "__nv_remainder",  "__nv_fmin",
                "__nv_fmax",      "__nv_fdim",       "__nv_fma",
                "__nv_fma_rn",    "__nv_fma_rz",     "__nv_fma_rd",
                "__nv_fma_ru",    "__nv_erf",        "__nv_erfc",
                "__nv_erfinv",    "__nv_erfcinv",    "__nv_erfcx",
                "__nv_normcdf",   "__nv_normcdfinv", "__nv_hypot",
                "__nv_rhypot",    "__nv_copysign",   "__nv_ldexp",
                "__nv_scalbn",    "__nv_ilogb",      "__nv_logb",
                "__nv_isfinited", "__nv_isinfd",     "__nv_isnand",
                "__nv_signbitd"},
               true)
        // Mechanically verified pure (0 ptr args, 0 loads, 0 stores across
        // transitive call graph in CUDA 12.8 libdevice.10.bc): bit/integer
        // ops, IEEE-rounded float/double ops, bit-casts, scalar conversions,
        // and remaining pure GPU scalar math (`__nv_nanf`/`__nv_normf`/
        // `__nv_rnormf`/`__nv_sincos*`/`__nv_frexp*`/`__nv_modf*`/
        // `__nv_remquo*` excluded).
        .Cases({"__nv_abs",
                "__nv_llabs",
                "__nv_brev",
                "__nv_brevll",
                "__nv_byte_perm",
                "__nv_clz",
                "__nv_clzll",
                "__nv_ffs",
                "__nv_ffsll",
                "__nv_popc",
                "__nv_popcll",
                "__nv_mul24",
                "__nv_umul24",
                "__nv_mulhi",
                "__nv_umulhi",
                "__nv_mul64hi",
                "__nv_umul64hi",
                "__nv_sad",
                "__nv_usad",
                "__nv_min",
                "__nv_umin",
                "__nv_llmin",
                "__nv_ullmin",
                "__nv_max",
                "__nv_umax",
                "__nv_llmax",
                "__nv_ullmax",
                "__nv_hadd",
                "__nv_rhadd",
                "__nv_uhadd",
                "__nv_urhadd",
                "__nv_saturatef",
                "__nv_fast_tanhf",
                "__nv_frsqrt_rn",
                "__nv_rcp64h",
                "__nv_half2float",
                "__nv_float2half_rn",
                "__nv_float_as_int",
                "__nv_float_as_uint",
                "__nv_int_as_float",
                "__nv_uint_as_float",
                "__nv_double_as_longlong",
                "__nv_longlong_as_double",
                "__nv_hiloint2double",
                "__nv_double2hiint",
                "__nv_double2loint",
                "__nv_cospif",
                "__nv_sinpif",
                "__nv_cospi",
                "__nv_sinpi",
                "__nv_cyl_bessel_i0",
                "__nv_cyl_bessel_i0f",
                "__nv_cyl_bessel_i1",
                "__nv_cyl_bessel_i1f",
                "__nv_lgamma",
                "__nv_lgammaf",
                "__nv_tgamma",
                "__nv_tgammaf",
                "__nv_j0",
                "__nv_j0f",
                "__nv_j1",
                "__nv_j1f",
                "__nv_jn",
                "__nv_jnf",
                "__nv_y0",
                "__nv_y0f",
                "__nv_y1",
                "__nv_y1f",
                "__nv_yn",
                "__nv_ynf",
                "__nv_llrint",
                "__nv_llrintf",
                "__nv_llround",
                "__nv_llroundf",
                "__nv_nextafter",
                "__nv_nextafterf",
                "__nv_norm3d",
                "__nv_norm3df",
                "__nv_norm4d",
                "__nv_norm4df",
                "__nv_rnorm3d",
                "__nv_rnorm3df",
                "__nv_rnorm4d",
                "__nv_rnorm4df",
                "__nv_powi",
                "__nv_powif"},
               true)
        .Cases({"__nv_fadd_rd",      "__nv_fadd_rn",      "__nv_fadd_ru",
                "__nv_fadd_rz",      "__nv_fsub_rd",      "__nv_fsub_rn",
                "__nv_fsub_ru",      "__nv_fsub_rz",      "__nv_fmul_rd",
                "__nv_fmul_rn",      "__nv_fmul_ru",      "__nv_fmul_rz",
                "__nv_fdiv_rd",      "__nv_fdiv_rn",      "__nv_fdiv_ru",
                "__nv_fdiv_rz",      "__nv_frcp_rd",      "__nv_frcp_rn",
                "__nv_frcp_ru",      "__nv_frcp_rz",      "__nv_fsqrt_rd",
                "__nv_fsqrt_rn",     "__nv_fsqrt_ru",     "__nv_fsqrt_rz",
                "__nv_fmaf_ieee_rd", "__nv_fmaf_ieee_rn", "__nv_fmaf_ieee_ru",
                "__nv_fmaf_ieee_rz", "__nv_dadd_rd",      "__nv_dadd_rn",
                "__nv_dadd_ru",      "__nv_dadd_rz",      "__nv_dsub_rd",
                "__nv_dsub_rn",      "__nv_dsub_ru",      "__nv_dsub_rz",
                "__nv_dmul_rd",      "__nv_dmul_rn",      "__nv_dmul_ru",
                "__nv_dmul_rz",      "__nv_ddiv_rd",      "__nv_ddiv_rn",
                "__nv_ddiv_ru",      "__nv_ddiv_rz",      "__nv_drcp_rd",
                "__nv_drcp_rn",      "__nv_drcp_ru",      "__nv_drcp_rz",
                "__nv_dsqrt_rd",     "__nv_dsqrt_rn",     "__nv_dsqrt_ru",
                "__nv_dsqrt_rz"},
               true)
        .Cases({"__nv_double2float_rd", "__nv_double2float_rn",
                "__nv_double2float_ru", "__nv_double2float_rz",
                "__nv_double2int_rd",   "__nv_double2int_rn",
                "__nv_double2int_ru",   "__nv_double2int_rz",
                "__nv_double2ll_rd",    "__nv_double2ll_rn",
                "__nv_double2ll_ru",    "__nv_double2ll_rz",
                "__nv_double2uint_rd",  "__nv_double2uint_rn",
                "__nv_double2uint_ru",  "__nv_double2uint_rz",
                "__nv_double2ull_rd",   "__nv_double2ull_rn",
                "__nv_double2ull_ru",   "__nv_double2ull_rz",
                "__nv_float2int_rd",    "__nv_float2int_rn",
                "__nv_float2int_ru",    "__nv_float2int_rz",
                "__nv_float2ll_rd",     "__nv_float2ll_rn",
                "__nv_float2ll_ru",     "__nv_float2ll_rz",
                "__nv_float2uint_rd",   "__nv_float2uint_rn",
                "__nv_float2uint_ru",   "__nv_float2uint_rz",
                "__nv_float2ull_rd",    "__nv_float2ull_rn",
                "__nv_float2ull_ru",    "__nv_float2ull_rz",
                "__nv_int2double_rn",   "__nv_uint2double_rn",
                "__nv_int2float_rd",    "__nv_int2float_rn",
                "__nv_int2float_ru",    "__nv_int2float_rz",
                "__nv_uint2float_rd",   "__nv_uint2float_rn",
                "__nv_uint2float_ru",   "__nv_uint2float_rz",
                "__nv_ll2double_rd",    "__nv_ll2double_rn",
                "__nv_ll2double_ru",    "__nv_ll2double_rz",
                "__nv_ull2double_rd",   "__nv_ull2double_rn",
                "__nv_ull2double_ru",   "__nv_ull2double_rz",
                "__nv_ll2float_rd",     "__nv_ll2float_rn",
                "__nv_ll2float_ru",     "__nv_ll2float_rz",
                "__nv_ull2float_rd",    "__nv_ull2float_rn",
                "__nv_ull2float_ru",    "__nv_ull2float_rz"},
               true)
        .Default(false);
  };
  std::unique_ptr<llvm::LLVMContext> llvmContext;
  std::unique_ptr<llvm::Module> llvmModule;
  std::unique_ptr<llvm::TargetLibraryInfoImpl> tlii;
  llvm::SmallPtrSet<mlir::StringAttr, 32> nvNonConvergentDecls;
  auto markNvNonConvergent = [&](cir::FuncOp decl) {
    decl->removeAttr("convergent");
    eraseExtra(decl, "convergent");
    nvNonConvergentDecls.insert(decl.getSymNameAttr());
  };
  for (auto decl : module.getOps<cir::FuncOp>()) {
    if (!decl.isDeclaration() || decl.getAliasee())
      continue;
    cir::FuncType type = decl.getFunctionType();
    StringRef symName = decl.getSymName();
    if (symName.starts_with("_Z")) {
      // Mechanically verified leaf read-only C++ stdlib runtime helpers
      // (disassembly-verified in libstdc++.so.6 and NDK r27b libc++_shared.so;
      // never pass _Z* symbols to LLVM's C TargetLibraryInfo).
      if (type.isVarArg() || noBuiltin.contains(symName))
        continue;
      auto isPtr = [&](unsigned i) {
        return i < type.getNumInputs() &&
               isa<cir::PointerType>(type.getInput(i));
      };
      auto isInt = [&](unsigned i) {
        return i < type.getNumInputs() && isa<cir::IntType>(type.getInput(i));
      };
      bool isIntRet = isa<cir::IntType>(type.getReturnType());
      bool isPtrRet = isa<cir::PointerType>(type.getReturnType());
      unsigned n = type.getNumInputs();

      StringRef libcxxHashSuffix = symName;
      bool isArgMemHash =
          isIntRet &&
          ((n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
            (symName == "_ZSt11_Hash_bytesPKvmm" ||
             symName == "_ZSt15_Fnv_hash_bytesPKvmm" ||
             symName == "_ZSt11_Hash_bytesPKvjj" ||
             symName == "_ZSt15_Fnv_hash_bytesPKvjj")) ||
           (n == 2 && isPtr(0) && isInt(1) &&
            libcxxHashSuffix.consume_front("_ZN") &&
            cir::consumeMangledStdLibcxxNamespace(libcxxHashSuffix) &&
            (libcxxHashSuffix == "13__hash_memoryEPKvm" ||
             libcxxHashSuffix == "13__hash_memoryEPKvj")));

      bool isRbTreeStep =
          isPtrRet && n == 1 && isPtr(0) &&
          (symName == "_ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base" ||
           symName == "_ZSt18_Rb_tree_incrementPKSt18_Rb_tree_node_base" ||
           symName == "_ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base" ||
           symName == "_ZSt18_Rb_tree_decrementPKSt18_Rb_tree_node_base");

      bool isRbTreeBlackCount =
          isIntRet && n == 2 && isPtr(0) && isPtr(1) &&
          symName == "_ZSt20_Rb_tree_black_countPKSt18_Rb_tree_node_baseS1_";

      // Disassembly-verified zero-call GNU libstdc++ RB-tree and list
      // node-wiring helpers in `libstdc++.so.6`. Only the four straight-line
      // loop-free list helpers get `willreturn`; all seven omit pointer
      // `readonly`/`readnone`/`nocapture` because they link pointers into
      // reachable node fields.
      bool isListNodeStraightLineMutator =
          isa<cir::VoidType>(type.getReturnType()) &&
          ((n == 2 && isPtr(0) && isPtr(1) &&
            (symName == "_ZNSt8__detail15_List_node_base7_M_hookEPS0_" ||
             symName == "_ZNSt8__detail15_List_node_base4swapERS0_S1_")) ||
           (n == 1 && isPtr(0) &&
            symName == "_ZNSt8__detail15_List_node_base9_M_unhookEv") ||
           (n == 3 && isPtr(0) && isPtr(1) && isPtr(2) &&
            symName == "_ZNSt8__detail15_List_node_base11_M_transferEPS0_S1_"));
      bool isNodeLoopMutator =
          (isPtrRet && n == 2 && isPtr(0) && isPtr(1) &&
           symName == "_ZSt28_Rb_tree_rebalance_for_erasePSt18_Rb_tree_node_"
                      "baseRS_") ||
          (isa<cir::VoidType>(type.getReturnType()) &&
           ((n == 4 && isa<cir::BoolType, cir::IntType>(type.getInput(0)) &&
             isPtr(1) && isPtr(2) && isPtr(3) &&
             symName == "_ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_"
                        "node_baseS0_RS_") ||
            (n == 1 && isPtr(0) &&
             symName == "_ZNSt8__detail15_List_node_base10_M_reverseEv")));
      if (isListNodeStraightLineMutator || isNodeLoopMutator) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        if (isListNodeStraightLineMutator)
          setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kModRef, kModRef, kNoModRef, kNoModRef});
        continue;
      }

      // Disassembly-verified GNU libstdc++
      // `std::__detail::_Prime_rehash_policy` helpers in `libstdc++.so.6`:
      // binary-search static `__prime_list` and update `this->_M_next_resize`
      // only (zero throws, zero heap allocation, zero pointer captures, bounded
      // <= 9-step search).
      auto isUIntWidth = [&](unsigned i, unsigned bits) {
        if (i >= n)
          return false;
        auto it = dyn_cast<cir::IntType>(type.getInput(i));
        return it && it.isUnsigned() && it.getWidth() == bits;
      };
      auto isRetUIntWidth = [&](unsigned bits) {
        auto it = dyn_cast<cir::IntType>(type.getReturnType());
        return it && it.isUnsigned() && it.getWidth() == bits;
      };
      bool isRehashDirect =
          isPtr(0) &&
          ((n == 2 &&
            ((symName ==
                  "_ZNKSt8__detail20_Prime_rehash_policy11_M_next_bktEm" &&
              isUIntWidth(1, 64) && isRetUIntWidth(64)) ||
             (symName ==
                  "_ZNKSt8__detail20_Prime_rehash_policy11_M_next_bktEj" &&
              isUIntWidth(1, 32) && isRetUIntWidth(32)))) ||
           (n == 4 &&
            !isa<cir::VoidType, cir::PointerType>(type.getReturnType()) &&
            ((symName ==
                  "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEmmm" &&
              isUIntWidth(1, 64) && isUIntWidth(2, 64) && isUIntWidth(3, 64)) ||
             (symName ==
                  "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEjjj" &&
              isUIntWidth(1, 32) && isUIntWidth(2, 32) &&
              isUIntWidth(3, 32)))));
      bool isRehashSret =
          n == 5 && isa<cir::VoidType>(type.getReturnType()) && isPtr(0) &&
          isPtr(1) &&
          ((symName ==
                "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEmmm" &&
            isUIntWidth(2, 64) && isUIntWidth(3, 64) && isUIntWidth(4, 64)) ||
           (symName ==
                "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEjjj" &&
            isUIntWidth(2, 32) && isUIntWidth(3, 32) && isUIntWidth(4, 32)));
      if (isRehashDirect || isRehashSret) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        bool strictFp = anyStrictFP || getExtra(decl, "strictfp") != nullptr;
        setMemory(decl, Memory{kNoModRef, kModRef,
                               strictFp ? kModRef : kNoModRef, kNoModRef});
        if (isRehashSret) {
          unsigned sretIdx = decl.getArgAttr(1, "cir.sret") ? 1 : 0;
          decl.setArgAttr(sretIdx, "cir.writeonly", unit);
          decl.setArgAttr(sretIdx, "cir.noescape", unit);
          decl.setArgAttr(1 - sretIdx, "cir.noescape", unit);
        } else {
          decl.setArgAttr(0, "cir.noescape", unit);
        }
        continue;
      }

      unsigned stdStrPtrArgs = 0;
      if (isIntRet) {
        StringRef rest = symName;
        bool isWide = false;
        bool isLibcxx = false;
        bool matchedPrefix = false;
        if (rest.consume_front(
                "_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE")) {
          matchedPrefix = true;
          isWide = false;
        } else if (rest.consume_front("_ZNKSt7__cxx1112basic_stringIwSt11char_"
                                      "traitsIwESaIwEE")) {
          matchedPrefix = true;
          isWide = true;
        } else if (StringRef libcxxRest = rest;
                   libcxxRest.consume_front("_ZNK") &&
                   cir::consumeMangledStdLibcxxNamespace(libcxxRest)) {
          if (libcxxRest.consume_front(
                  "12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE")) {
            rest = libcxxRest;
            matchedPrefix = true;
            isLibcxx = true;
            isWide = false;
          } else if (libcxxRest.consume_front("12basic_stringIwNS_11char_"
                                              "traitsIwEENS_9allocatorIwEEE")) {
            rest = libcxxRest;
            matchedPrefix = true;
            isLibcxx = true;
            isWide = true;
          }
        }
        if (matchedPrefix && isLibcxx && !isWide) {
          if (n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
              (rest == "4findEcm" || rest == "4findEcj" ||
               rest == "5rfindEcm" || rest == "5rfindEcj"))
            stdStrPtrArgs = 1;
          else if (n == 4 && isPtr(0) && isPtr(1) && isInt(2) && isInt(3) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases({"4findEPKcmm", "4findEPKcjj", "5rfindEPKcmm",
                               "5rfindEPKcjj", "13find_first_ofEPKcmm",
                               "13find_first_ofEPKcjj", "12find_last_ofEPKcmm",
                               "12find_last_ofEPKcjj",
                               "17find_first_not_ofEPKcmm",
                               "17find_first_not_ofEPKcjj",
                               "16find_last_not_ofEPKcmm",
                               "16find_last_not_ofEPKcjj"},
                              true)
                       .Default(false))
            stdStrPtrArgs = 2;
        } else if (matchedPrefix && isLibcxx && isWide) {
          if (n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
              (rest == "4findEwm" || rest == "4findEwj" ||
               rest == "5rfindEwm" || rest == "5rfindEwj"))
            stdStrPtrArgs = 1;
          else if (n == 4 && isPtr(0) && isPtr(1) && isInt(2) && isInt(3) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases({"4findEPKwmm", "4findEPKwjj", "5rfindEPKwmm",
                               "5rfindEPKwjj", "13find_first_ofEPKwmm",
                               "13find_first_ofEPKwjj", "12find_last_ofEPKwmm",
                               "12find_last_ofEPKwjj",
                               "17find_first_not_ofEPKwmm",
                               "17find_first_not_ofEPKwjj",
                               "16find_last_not_ofEPKwmm",
                               "16find_last_not_ofEPKwjj"},
                              true)
                       .Default(false))
            stdStrPtrArgs = 2;
        } else if (matchedPrefix && !isLibcxx && !isWide) {
          // Disassembly-verified read-only `extern template` GNU libstdc++
          // `basic_string<char>` search and non-throwing `compare` helpers
          // (throwing position-checked `compare(pos, count, ...)` excluded).
          if (n == 2 && isPtr(0) && isPtr(1) &&
              (rest == "7compareEPKc" || rest == "7compareERKS4_"))
            stdStrPtrArgs = 2;
          else if (n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases(
                           {"4findEcm", "4findEcj", "5rfindEcm", "5rfindEcj",
                            "13find_first_ofEcm", "13find_first_ofEcj",
                            "12find_last_ofEcm", "12find_last_ofEcj",
                            "17find_first_not_ofEcm", "17find_first_not_ofEcj",
                            "16find_last_not_ofEcm", "16find_last_not_ofEcj"},
                           true)
                       .Default(false))
            stdStrPtrArgs = 1;
          else if (n == 3 && isPtr(0) && isPtr(1) && isInt(2) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases({"4findEPKcm",
                               "4findEPKcj",
                               "4findERKS4_m",
                               "4findERKS4_j",
                               "5rfindEPKcm",
                               "5rfindEPKcj",
                               "5rfindERKS4_m",
                               "5rfindERKS4_j",
                               "13find_first_ofEPKcm",
                               "13find_first_ofEPKcj",
                               "13find_first_ofERKS4_m",
                               "13find_first_ofERKS4_j",
                               "12find_last_ofEPKcm",
                               "12find_last_ofEPKcj",
                               "12find_last_ofERKS4_m",
                               "12find_last_ofERKS4_j",
                               "17find_first_not_ofEPKcm",
                               "17find_first_not_ofEPKcj",
                               "17find_first_not_ofERKS4_m",
                               "17find_first_not_ofERKS4_j",
                               "16find_last_not_ofEPKcm",
                               "16find_last_not_ofEPKcj",
                               "16find_last_not_ofERKS4_m",
                               "16find_last_not_ofERKS4_j"},
                              true)
                       .Default(false))
            stdStrPtrArgs = 2;
          else if (n == 4 && isPtr(0) && isPtr(1) && isInt(2) && isInt(3) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases({"4findEPKcmm", "4findEPKcjj", "5rfindEPKcmm",
                               "5rfindEPKcjj", "13find_first_ofEPKcmm",
                               "13find_first_ofEPKcjj", "12find_last_ofEPKcmm",
                               "12find_last_ofEPKcjj",
                               "17find_first_not_ofEPKcmm",
                               "17find_first_not_ofEPKcjj",
                               "16find_last_not_ofEPKcmm",
                               "16find_last_not_ofEPKcjj"},
                              true)
                       .Default(false))
            stdStrPtrArgs = 2;
        } else if (matchedPrefix && !isLibcxx && isWide) {
          if (n == 2 && isPtr(0) && isPtr(1) &&
              (rest == "7compareEPKw" || rest == "7compareERKS4_"))
            stdStrPtrArgs = 2;
          else if (n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases(
                           {"4findEwm", "4findEwj", "5rfindEwm", "5rfindEwj",
                            "13find_first_ofEwm", "13find_first_ofEwj",
                            "12find_last_ofEwm", "12find_last_ofEwj",
                            "17find_first_not_ofEwm", "17find_first_not_ofEwj",
                            "16find_last_not_ofEwm", "16find_last_not_ofEwj"},
                           true)
                       .Default(false))
            stdStrPtrArgs = 1;
          else if (n == 3 && isPtr(0) && isPtr(1) && isInt(2) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases({"4findEPKwm",
                               "4findEPKwj",
                               "4findERKS4_m",
                               "4findERKS4_j",
                               "5rfindEPKwm",
                               "5rfindEPKwj",
                               "5rfindERKS4_m",
                               "5rfindERKS4_j",
                               "13find_first_ofEPKwm",
                               "13find_first_ofEPKwj",
                               "13find_first_ofERKS4_m",
                               "13find_first_ofERKS4_j",
                               "12find_last_ofEPKwm",
                               "12find_last_ofEPKwj",
                               "12find_last_ofERKS4_m",
                               "12find_last_ofERKS4_j",
                               "17find_first_not_ofEPKwm",
                               "17find_first_not_ofEPKwj",
                               "17find_first_not_ofERKS4_m",
                               "17find_first_not_ofERKS4_j",
                               "16find_last_not_ofEPKwm",
                               "16find_last_not_ofEPKwj",
                               "16find_last_not_ofERKS4_m",
                               "16find_last_not_ofERKS4_j"},
                              true)
                       .Default(false))
            stdStrPtrArgs = 2;
          else if (n == 4 && isPtr(0) && isPtr(1) && isInt(2) && isInt(3) &&
                   llvm::StringSwitch<bool>(rest)
                       .Cases({"4findEPKwmm", "4findEPKwjj", "5rfindEPKwmm",
                               "5rfindEPKwjj", "13find_first_ofEPKwmm",
                               "13find_first_ofEPKwjj", "12find_last_ofEPKwmm",
                               "12find_last_ofEPKwjj",
                               "17find_first_not_ofEPKwmm",
                               "17find_first_not_ofEPKwjj",
                               "16find_last_not_ofEPKwmm",
                               "16find_last_not_ofEPKwjj"},
                              true)
                       .Default(false))
            stdStrPtrArgs = 2;
        }
      }

      bool hasNonPtrRet =
          !isa<cir::VoidType, cir::PointerType>(type.getReturnType());
      bool isLibstdcxxClockNow =
          hasNonPtrRet && n == 0 &&
          (symName == "_ZNSt6chrono3_V212steady_clock3nowEv" ||
           symName == "_ZNSt6chrono3_V212system_clock3nowEv" ||
           symName == "_ZNSt6chrono12system_clock3nowEv");
      StringRef libcxxClockSuffix = symName;
      bool isLibcxxClockNow =
          hasNonPtrRet && n == 0 && libcxxClockSuffix.consume_front("_ZN") &&
          cir::consumeMangledStdLibcxxNamespace(libcxxClockSuffix) &&
          (libcxxClockSuffix == "6chrono12steady_clock3nowEv" ||
           libcxxClockSuffix == "6chrono12system_clock3nowEv");
      if (isLibstdcxxClockNow) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kNoModRef, kModRef, kModRef});
        continue;
      }
      if (isLibcxxClockNow) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        // Omit `willreturn`/`norecurse`/`nocallback`: `libcxx/src/chrono.cpp`
        // calls `__throw_system_error` inside `noexcept` (`std::terminate`),
        // whose handler may read escaped memory.
        setMemory(decl, Memory{kRef, kNoModRef, kModRef, kModRef});
        continue;
      }

      if (!isArgMemHash && !isRbTreeStep && !isRbTreeBlackCount &&
          stdStrPtrArgs == 0)
        continue;
      ++numLibFuncs;
      if (!getExtra(decl, "nothrow"))
        setExtra(decl, "nothrow", unit);
      setExtra(decl, "willreturn", unit);
      setExtra(decl, "nofree", unit);
      setExtra(decl, "nosync", unit);
      setExtra(decl, "norecurse", unit);
      setExtra(decl, "nocallback", unit);
      Memory m;
      m.arg = kRef;
      if (!isArgMemHash)
        m.other = kRef;
      setMemory(decl, m);
      unsigned ptrCount = isArgMemHash         ? 1
                          : isRbTreeStep       ? 1
                          : isRbTreeBlackCount ? 2
                                               : stdStrPtrArgs;
      bool canNoEscape = !isRbTreeStep;
      for (unsigned i = 0; i < ptrCount; ++i) {
        if (!decl.getArgAttr(i, "cir.readonly"))
          decl.setArgAttr(i, "cir.readonly", unit);
        if (canNoEscape && !decl.getArgAttr(i, "cir.noescape"))
          decl.setArgAttr(i, "cir.noescape", unit);
      }
      continue;
    }
    if (isNVPTX && !type.isVarArg() && !getExtra(decl, "strictfp") &&
        !noBuiltin.contains(decl.getSymName()) && type.getNumInputs() >= 1 &&
        type.getNumInputs() <= 4 &&
        isPureNvLibdeviceScalarMath(decl.getSymName()) &&
        isScalarMathType(type.getReturnType()) &&
        llvm::all_of(type.getInputs(), isScalarMathType)) {
      ++numLibFuncs;
      if (!getExtra(decl, "nothrow"))
        setExtra(decl, "nothrow", unit);
      setExtra(decl, "willreturn", unit);
      setExtra(decl, "nofree", unit);
      setExtra(decl, "nosync", unit);
      setExtra(decl, "norecurse", unit);
      setExtra(decl, "nocallback", unit);
      setMemory(decl, Memory{});
      markNvNonConvergent(decl);
      continue;
    }
    if (isNVPTX && !type.isVarArg() && !getExtra(decl, "strictfp") &&
        !noBuiltin.contains(symName)) {
      // Disassembly-verified (`libdevice.10.bc`) CUDA libdevice math helpers
      // that write only to their non-escaping out-pointer parameter(s) and
      // never read mutable memory, free, sync, recurse, throw, or loop.
      unsigned n = type.getNumInputs();
      auto isF32 = [&](mlir::Type t) { return isa<cir::SingleType>(t); };
      auto isF64 = [&](mlir::Type t) { return isa<cir::DoubleType>(t); };
      auto isPtr = [&](unsigned i) {
        return i < n && isa<cir::PointerType>(type.getInput(i));
      };
      mlir::Type ret = type.getReturnType();
      unsigned outPtrMask = 0;
      if (n == 3 && isa<cir::VoidType>(ret) && isPtr(1) && isPtr(2)) {
        if ((isF32(type.getInput(0)) &&
             (symName == "__nv_sincosf" || symName == "__nv_fast_sincosf" ||
              symName == "__nv_sincospif")) ||
            (isF64(type.getInput(0)) &&
             (symName == "__nv_sincos" || symName == "__nv_sincospi")))
          outPtrMask = (1u << 1) | (1u << 2);
      } else if (n == 2 && isPtr(1)) {
        if ((isF32(ret) && isF32(type.getInput(0)) &&
             (symName == "__nv_frexpf" || symName == "__nv_modff")) ||
            (isF64(ret) && isF64(type.getInput(0)) &&
             (symName == "__nv_frexp" || symName == "__nv_modf")))
          outPtrMask = (1u << 1);
      } else if (n == 3 && isPtr(2)) {
        if ((isF32(ret) && isF32(type.getInput(0)) && isF32(type.getInput(1)) &&
             symName == "__nv_remquof") ||
            (isF64(ret) && isF64(type.getInput(0)) && isF64(type.getInput(1)) &&
             symName == "__nv_remquo"))
          outPtrMask = (1u << 2);
      }
      if (outPtrMask != 0) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kMod, kNoModRef, kNoModRef});
        markNvNonConvergent(decl);
        for (unsigned i = 0; i < n; ++i) {
          if (!(outPtrMask & (1u << i)))
            continue;
          if (!decl.getArgAttr(i, "cir.writeonly"))
            decl.setArgAttr(i, "cir.writeonly", unit);
          if (!decl.getArgAttr(i, "cir.noescape"))
            decl.setArgAttr(i, "cir.noescape", unit);
        }
        continue;
      }
      // Disassembly-verified (`libdevice.10.bc`, CUDA 12.4–13.5) read-only
      // L2-norm helpers `__nv_{r,}norm{,f}(int dim, const T *a)`: read only
      // `*a` (`argmem: read`, arg 1 `readonly noescape`), never write memory.
      if (n == 2 && isa<cir::IntType>(type.getInput(0)) &&
          cast<cir::IntType>(type.getInput(0)).getWidth() == 32 && isPtr(1) &&
          ((isF32(ret) &&
            (symName == "__nv_normf" || symName == "__nv_rnormf")) ||
           (isF64(ret) &&
            (symName == "__nv_norm" || symName == "__nv_rnorm")))) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kRef, kNoModRef, kNoModRef});
        markNvNonConvergent(decl);
        if (!decl.getArgAttr(1, "cir.readonly"))
          decl.setArgAttr(1, "cir.readonly", unit);
        if (!decl.getArgAttr(1, "cir.noescape"))
          decl.setArgAttr(1, "cir.noescape", unit);
        continue;
      }
    }
    if (!isNVPTX && !type.isVarArg() && !noBuiltin.contains(symName)) {
      unsigned n = type.getNumInputs();
      auto isPtr = [&](unsigned i) {
        return i < n && isa<cir::PointerType>(type.getInput(i));
      };
      mlir::Type retTy = type.getReturnType();
      // POSIX zero-arg process/thread identity and page-size queries missing
      // from LLVM's `TargetLibraryInfo`. Annotated `memory(inaccessiblemem:
      // read)` so they never alias user memory yet are never hoisted across
      // `fork`, `setuid`/`setgid`, or coroutine thread switches.
      bool isPOSIX = moduleTriple.isOSLinux() || moduleTriple.isOSDarwin() ||
                     moduleTriple.isOSFreeBSD() || moduleTriple.isOSNetBSD() ||
                     moduleTriple.isOSOpenBSD();
      if (isPOSIX && n == 0) {
        bool isPthreadSelf =
            symName == "pthread_self" &&
            (isa<cir::IntType>(retTy) || isa<cir::PointerType>(retTy));
        bool isPidOrPage = isa<cir::IntType>(retTy) &&
                           cast<cir::IntType>(retTy).getWidth() == 32 &&
                           ((symName == "gettid" && moduleTriple.isOSLinux()) ||
                            symName == "getpid" || symName == "getppid" ||
                            symName == "getpgrp" || symName == "getuid" ||
                            symName == "geteuid" || symName == "getgid" ||
                            symName == "getegid" || symName == "getpagesize");
        if (isPthreadSelf || isPidOrPage) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kNoModRef, kRef, kNoModRef});
          continue;
        }
        if (symName == "sched_getcpu" && moduleTriple.isOSLinux() &&
            isa<cir::IntType>(retTy) &&
            cast<cir::IntType>(retTy).getWidth() == 32) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kNoModRef, kModRef, kMod});
          continue;
        }
      }
      // Disassembly-verified non-blocking kernel-memory-only POSIX/Linux
      // syscalls: `getpgid`, `getsid`, `uname`, `sysinfo`, `pipe`, `pipe2`,
      // `socketpair`, `getrusage`, `getrlimit{,64}`, `getpeername`, and
      // `getsockname` touch only their scalar pointer args, kernel state, and
      // `errno`, never touching user heap/globals or filesystems.
      if (isPOSIX && isa<cir::IntType>(retTy) &&
          cast<cir::IntType>(retTy).getWidth() == 32) {
        auto isI32Arg = [&](unsigned i) {
          return i < n && isa<cir::IntType>(type.getInput(i)) &&
                 cast<cir::IntType>(type.getInput(i)).getWidth() == 32;
        };
        auto isSizeIntArg = [&](unsigned i) {
          if (i >= n || !isa<cir::IntType>(type.getInput(i)))
            return false;
          unsigned w = cast<cir::IntType>(type.getInput(i)).getWidth();
          return w == 32 || w == 64;
        };
        bool isReadKernelErrno =
            (n == 0 && symName == "getdtablesize") ||
            (n == 1 && isI32Arg(0) &&
             (symName == "getpgid" || symName == "getsid" ||
              symName == "sched_get_priority_max" ||
              symName == "sched_get_priority_min" ||
              symName == "sched_getscheduler")) ||
            (n == 2 && isI32Arg(0) && isI32Arg(1) && symName == "getpriority");
        if (isReadKernelErrno) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kNoModRef, kRef, kMod});
          continue;
        }
        bool isNoErrNoPtrKernel = n == 1 && isI32Arg(0) && symName == "umask";
        bool isFdSyscall =
            (n == 0 && symName == "setsid") ||
            (n == 1 && isI32Arg(0) &&
             (symName == "dup" ||
              (moduleTriple.isOSLinux() &&
               (symName == "epoll_create" || symName == "epoll_create1" ||
                symName == "inotify_init1")))) ||
            (n == 2 && isI32Arg(0) && isI32Arg(1) &&
             (symName == "dup2" || symName == "listen" ||
              symName == "shutdown" || symName == "fchmod" ||
              (moduleTriple.isOSLinux() &&
               (symName == "eventfd" || symName == "timerfd_create")))) ||
            (n == 3 && isI32Arg(0) && isI32Arg(1) && isI32Arg(2) &&
             (symName == "socket" || symName == "setpriority" ||
              symName == "fchown" ||
              (moduleTriple.isOSLinux() && symName == "dup3")));
        if (isNoErrNoPtrKernel || isFdSyscall) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kNoModRef, kModRef,
                                 isNoErrNoPtrKernel ? kNoModRef : kMod});
          continue;
        }
        bool isOut0 = (n == 1 && isPtr(0) &&
                       (symName == "uname" || symName == "pipe" ||
                        (symName == "sysinfo" && moduleTriple.isOSLinux()))) ||
                      (n == 2 && isPtr(0) && isSizeIntArg(1) &&
                       symName == "gethostname") ||
                      (n == 2 && isPtr(0) && isI32Arg(1) &&
                       symName == "pipe2" && moduleTriple.isOSLinux());
        bool isOut1 = n == 2 && isI32Arg(0) && isPtr(1) &&
                      (symName == "getrusage" || symName == "getrlimit" ||
                       symName == "getgroups" || symName == "getitimer" ||
                       (symName == "getrlimit64" && moduleTriple.isOSLinux()));
        bool isOut3 = n == 4 && isI32Arg(0) && isI32Arg(1) && isI32Arg(2) &&
                      isPtr(3) && symName == "socketpair";
        if (isOut0 || isOut1 || isOut3) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kMod, kModRef, kModRef});
          unsigned outIdx = isOut0 ? 0u : (isOut1 ? 1u : 3u);
          if (!decl.getArgAttr(outIdx, "cir.writeonly"))
            decl.setArgAttr(outIdx, "cir.writeonly", unit);
          if (!decl.getArgAttr(outIdx, "cir.noescape"))
            decl.setArgAttr(outIdx, "cir.noescape", unit);
          continue;
        }
        bool isSockName =
            n == 3 && isI32Arg(0) && isPtr(1) && isPtr(2) &&
            (symName == "getpeername" || symName == "getsockname");
        if (isSockName) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kModRef, kModRef, kModRef});
          if (!decl.getArgAttr(1, "cir.writeonly"))
            decl.setArgAttr(1, "cir.writeonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
          if (!decl.getArgAttr(2, "cir.noescape"))
            decl.setArgAttr(2, "cir.noescape", unit);
          continue;
        }
        bool isBindOrMemfd =
            (n == 3 && isI32Arg(0) && isPtr(1) && isI32Arg(2) &&
             symName == "bind") ||
            (n == 2 && isI32Arg(0) && isPtr(1) && symName == "setrlimit") ||
            (n == 2 && isPtr(0) && isI32Arg(1) && symName == "memfd_create" &&
             moduleTriple.isOSLinux());
        if (isBindOrMemfd) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kRef, kModRef, kMod});
          unsigned inIdx = symName == "memfd_create" ? 0u : 1u;
          if (!decl.getArgAttr(inIdx, "cir.readonly"))
            decl.setArgAttr(inIdx, "cir.readonly", unit);
          if (!decl.getArgAttr(inIdx, "cir.noescape"))
            decl.setArgAttr(inIdx, "cir.noescape", unit);
          continue;
        }
        if ((n == 4 && isI32Arg(0) && isPtr(1) && isPtr(2) && isI32Arg(3) &&
             symName == "fstatat") ||
            (n == 3 && isI32Arg(0) && isPtr(1) && isPtr(2) &&
             symName == "setitimer")) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kModRef, kModRef, kMod});
          if (!decl.getArgAttr(1, "cir.readonly"))
            decl.setArgAttr(1, "cir.readonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
          if (!decl.getArgAttr(2, "cir.writeonly"))
            decl.setArgAttr(2, "cir.writeonly", unit);
          if (!decl.getArgAttr(2, "cir.noescape"))
            decl.setArgAttr(2, "cir.noescape", unit);
          continue;
        }
        if (n == 4 && isI32Arg(0) && isPtr(1) && isPtr(2) && isI32Arg(3) &&
            symName == "utimensat") {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kRef, kModRef, kMod});
          if (!decl.getArgAttr(1, "cir.readonly"))
            decl.setArgAttr(1, "cir.readonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
          if (!decl.getArgAttr(2, "cir.readonly"))
            decl.setArgAttr(2, "cir.readonly", unit);
          if (!decl.getArgAttr(2, "cir.noescape"))
            decl.setArgAttr(2, "cir.noescape", unit);
          continue;
        }
        bool isEpollOrSetSockOpt =
            (n == 4 && isI32Arg(0) && isI32Arg(1) && isI32Arg(2) && isPtr(3) &&
             symName == "epoll_ctl" && moduleTriple.isOSLinux()) ||
            (n == 5 && isI32Arg(0) && isI32Arg(1) && isI32Arg(2) && isPtr(3) &&
             isI32Arg(4) && symName == "setsockopt");
        if (isEpollOrSetSockOpt) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kRef, kModRef, kMod});
          if (!decl.getArgAttr(3, "cir.readonly"))
            decl.setArgAttr(3, "cir.readonly", unit);
          if (!decl.getArgAttr(3, "cir.noescape"))
            decl.setArgAttr(3, "cir.noescape", unit);
          continue;
        }
        if (n == 5 && isI32Arg(0) && isI32Arg(1) && isI32Arg(2) && isPtr(3) &&
            isPtr(4) && symName == "getsockopt") {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kModRef, kModRef, kMod});
          if (!decl.getArgAttr(3, "cir.writeonly"))
            decl.setArgAttr(3, "cir.writeonly", unit);
          if (!decl.getArgAttr(3, "cir.noescape"))
            decl.setArgAttr(3, "cir.noescape", unit);
          if (!decl.getArgAttr(4, "cir.noescape"))
            decl.setArgAttr(4, "cir.noescape", unit);
          continue;
        }
        bool isSigSetWrite =
            n == 1 && isPtr(0) &&
            (symName == "sigemptyset" || symName == "sigfillset");
        bool isSigSetMod = n == 2 && isPtr(0) && isI32Arg(1) &&
                           (symName == "sigaddset" || symName == "sigdelset");
        bool isSigSetRead =
            n == 2 && isPtr(0) && isI32Arg(1) && symName == "sigismember";
        if (isSigSetWrite || isSigSetMod || isSigSetRead) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          int32_t argMR =
              isSigSetRead ? kRef : (isSigSetWrite ? kMod : kModRef);
          setMemory(decl, Memory{kNoModRef, argMR, kNoModRef, kMod});
          if (isSigSetRead && !decl.getArgAttr(0, "cir.readonly"))
            decl.setArgAttr(0, "cir.readonly", unit);
          if (isSigSetWrite && !decl.getArgAttr(0, "cir.writeonly"))
            decl.setArgAttr(0, "cir.writeonly", unit);
          if (!decl.getArgAttr(0, "cir.noescape"))
            decl.setArgAttr(0, "cir.noescape", unit);
          continue;
        }
      }
      if (isPOSIX && symName == "readlinkat" && n == 4 &&
          isa<cir::IntType>(retTy) && isa<cir::IntType>(type.getInput(0)) &&
          cast<cir::IntType>(type.getInput(0)).getWidth() == 32 && isPtr(1) &&
          isPtr(2) && isa<cir::IntType>(type.getInput(3))) {
        unsigned rw = cast<cir::IntType>(retTy).getWidth();
        unsigned sw = cast<cir::IntType>(type.getInput(3)).getWidth();
        if ((rw == 32 || rw == 64) && rw == sw) {
          ++numLibFuncs;
          if (!getExtra(decl, "nothrow"))
            setExtra(decl, "nothrow", unit);
          setExtra(decl, "willreturn", unit);
          setExtra(decl, "nofree", unit);
          setExtra(decl, "nosync", unit);
          setExtra(decl, "norecurse", unit);
          setExtra(decl, "nocallback", unit);
          setMemory(decl, Memory{kNoModRef, kModRef, kModRef, kMod});
          if (!decl.getArgAttr(1, "cir.readonly"))
            decl.setArgAttr(1, "cir.readonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
          if (!decl.getArgAttr(2, "cir.writeonly"))
            decl.setArgAttr(2, "cir.writeonly", unit);
          if (!decl.getArgAttr(2, "cir.noescape"))
            decl.setArgAttr(2, "cir.noescape", unit);
          continue;
        }
      }
      // Reentrant POSIX/GNU `libm` log-gamma (`lgamma{,f,l}_r`): writes only
      // `*signgamp` (`argmem: write`, arg 1 `writeonly noescape`) and `errno`
      // on pole/overflow (`errnomem: write`), never reading global `signgam`.
      if (isPOSIX && n == 2 && isPtr(1) && !anyStrictFP &&
          !getExtra(decl, "strictfp") &&
          ((symName == "lgamma_r" && isa<cir::DoubleType>(retTy) &&
            isa<cir::DoubleType>(type.getInput(0))) ||
           (symName == "lgammaf_r" && isa<cir::SingleType>(retTy) &&
            isa<cir::SingleType>(type.getInput(0))) ||
           (symName == "lgammal_r" && isa<cir::LongDoubleType>(retTy) &&
            isa<cir::LongDoubleType>(type.getInput(0))))) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kMod, kNoModRef, kMod});
        if (!decl.getArgAttr(1, "cir.writeonly"))
          decl.setArgAttr(1, "cir.writeonly", unit);
        if (!decl.getArgAttr(1, "cir.noescape"))
          decl.setArgAttr(1, "cir.noescape", unit);
        continue;
      }
    }
    if (!isNVPTX && !type.isVarArg() && !noBuiltin.contains(symName) &&
        isa<cir::IntType>(type.getReturnType())) {
      unsigned n = type.getNumInputs();
      auto isPtr = [&](unsigned i) {
        return i < n && isa<cir::PointerType>(type.getInput(i));
      };
      auto isInt = [&](unsigned i) {
        return i < n && isa<cir::IntType>(type.getInput(i));
      };
      bool isClockNoArg = n == 0 && symName == "clock";
      bool isClockOut0 =
          ((symName == "time" || symName == "times") && n == 1 && isPtr(0)) ||
          (symName == "timespec_get" && n == 2 && isPtr(0) && isInt(1));
      bool isClockOut1 =
          (symName == "clock_gettime" || symName == "clock_getres") && n == 2 &&
          isInt(0) && isPtr(1);
      bool isGettimeofday =
          symName == "gettimeofday" && n == 2 && isPtr(0) && isPtr(1);
      if (isClockNoArg || isClockOut0 || isClockOut1 || isGettimeofday) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        Memory m{kNoModRef, isClockNoArg ? kNoModRef : kMod, kModRef, kModRef};
        setMemory(decl, m);
        auto markWriteOut = [&](unsigned idx) {
          if (!decl.getArgAttr(idx, "cir.writeonly"))
            decl.setArgAttr(idx, "cir.writeonly", unit);
          if (!decl.getArgAttr(idx, "cir.noescape"))
            decl.setArgAttr(idx, "cir.noescape", unit);
        };
        if (isClockOut0 || isGettimeofday)
          markWriteOut(0);
        if (isClockOut1 || isGettimeofday)
          markWriteOut(1);
        continue;
      }
      auto isSizeUInt = [&](Type t) {
        auto it = dyn_cast<cir::IntType>(t);
        return it && it.isUnsigned() &&
               (it.getWidth() == 32 || it.getWidth() == 64);
      };
      auto isInt32 = [&](unsigned i) {
        if (i >= n)
          return false;
        auto it = dyn_cast<cir::IntType>(type.getInput(i));
        return it && it.getWidth() == 32;
      };
      Type retTy = type.getReturnType();
      bool isNallocx = (symName == "nallocx" || symName == "je_nallocx") &&
                       n == 2 && isSizeUInt(retTy) &&
                       type.getInput(0) == retTy && isInt32(1);
      bool isSallocx = (symName == "sallocx" || symName == "je_sallocx") &&
                       n == 2 && isSizeUInt(retTy) && isPtr(0) && isInt32(1);
      bool isMallocUsableSize = (symName == "malloc_usable_size" ||
                                 symName == "je_malloc_usable_size") &&
                                n == 1 && isSizeUInt(retTy) && isPtr(0);
      if (isNallocx || isSallocx || isMallocUsableSize) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kNoModRef, kModRef, kNoModRef});
        if ((isSallocx || isMallocUsableSize) &&
            !decl.getArgAttr(0, "cir.noescape"))
          decl.setArgAttr(0, "cir.noescape", unit);
        continue;
      }
      // Pure integer C99 `imaxabs` (`<inttypes.h>`, `intmax_t` = `s64` on both
      // LP64 and ILP32) and POSIX `pthread_equal(pthread_t, pthread_t)`
      // missing from LLVM's `TargetLibraryInfo`.
      bool isPOSIX = moduleTriple.isOSLinux() || moduleTriple.isOSDarwin() ||
                     moduleTriple.isOSFreeBSD() || moduleTriple.isOSNetBSD() ||
                     moduleTriple.isOSOpenBSD();
      bool isImaxabs = symName == "imaxabs" && n == 1 &&
                       isa<cir::IntType>(retTy) &&
                       cast<cir::IntType>(retTy).isSigned() &&
                       cast<cir::IntType>(retTy).getWidth() == 64 &&
                       type.getInput(0) == retTy;
      bool isPthreadEqual = isPOSIX && symName == "pthread_equal" && n == 2 &&
                            isa<cir::IntType>(retTy) &&
                            cast<cir::IntType>(retTy).getWidth() == 32 &&
                            type.getInput(0) == type.getInput(1) &&
                            (isa<cir::IntType>(type.getInput(0)) ||
                             isa<cir::PointerType>(type.getInput(0)));
      if (isImaxabs || isPthreadEqual) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kNoModRef, kNoModRef, kNoModRef});
        continue;
      }
      // Locale-independent read-only C/POSIX/GNU wide-string and byte search
      // helpers missing from LLVM's `TargetLibraryInfo` (exact arity, arg
      // types, and non-returned `cir.noescape` positions).
      unsigned readPtrMask = 0;
      unsigned noEscMask = 0;
      if (symName == "wcsnlen" && n == 2 && isSizeUInt(retTy) && isPtr(0) &&
          type.getInput(1) == retTy) {
        readPtrMask = 1u << 0;
        noEscMask = 1u << 0;
      } else if ((symName == "wcscmp" || symName == "strverscmp") && n == 2 &&
                 isa<cir::IntType>(retTy) &&
                 cast<cir::IntType>(retTy).getWidth() == 32 && isPtr(0) &&
                 isPtr(1)) {
        readPtrMask = (1u << 0) | (1u << 1);
        noEscMask = (1u << 0) | (1u << 1);
      } else if ((symName == "wcsspn" || symName == "wcscspn") && n == 2 &&
                 isSizeUInt(retTy) && isPtr(0) && isPtr(1)) {
        readPtrMask = (1u << 0) | (1u << 1);
        noEscMask = (1u << 0) | (1u << 1);
      } else if ((symName == "wmemcmp" || symName == "wcsncmp" ||
                  symName == "timingsafe_bcmp" ||
                  symName == "timingsafe_memcmp") &&
                 n == 3 && isa<cir::IntType>(retTy) &&
                 cast<cir::IntType>(retTy).getWidth() == 32 && isPtr(0) &&
                 isPtr(1) && isSizeUInt(type.getInput(2))) {
        readPtrMask = (1u << 0) | (1u << 1);
        noEscMask = (1u << 0) | (1u << 1);
      }
      if (readPtrMask != 0) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kRef, kNoModRef, kNoModRef});
        for (unsigned i = 0; i < n; ++i) {
          if ((readPtrMask & (1u << i)) && !decl.getArgAttr(i, "cir.readonly"))
            decl.setArgAttr(i, "cir.readonly", unit);
          if ((noEscMask & (1u << i)) && !decl.getArgAttr(i, "cir.noescape"))
            decl.setArgAttr(i, "cir.noescape", unit);
        }
        continue;
      }
      // Locale-reading C/POSIX case-insensitive string compare and `<ctype.h>`/
      // `<wctype.h>` classification helpers missing from LLVM's
      // `TargetLibraryInfo` (`memory(read)` across all 4 regions, matching
      // `strcasecmp` / `strncasecmp`). Wide-char `wcscasecmp*`, `isw*`, and
      // `tow*` are restricted to GNU/glibc triples because Android Bionic
      // lazily initializes ICU via `__cxa_guard_acquire` + `__find_icu_symbol`.
      bool isWcslcpy = (symName == "wcslcpy" || symName == "strlcpy") &&
                       n == 3 && isPtr(0) && isPtr(1) &&
                       isSizeUInt(type.getInput(2)) && isSizeUInt(retTy);
      bool isWcslcat = (symName == "wcslcat" || symName == "strlcat") &&
                       n == 3 && isPtr(0) && isPtr(1) &&
                       isSizeUInt(type.getInput(2)) && isSizeUInt(retTy);
      if (isWcslcpy || isWcslcat) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kModRef, kNoModRef, kNoModRef});
        if (isWcslcpy && !decl.getArgAttr(0, "cir.writeonly"))
          decl.setArgAttr(0, "cir.writeonly", unit);
        if (!decl.getArgAttr(0, "cir.noescape"))
          decl.setArgAttr(0, "cir.noescape", unit);
        if (!decl.getArgAttr(1, "cir.readonly"))
          decl.setArgAttr(1, "cir.readonly", unit);
        if (!decl.getArgAttr(1, "cir.noescape"))
          decl.setArgAttr(1, "cir.noescape", unit);
        continue;
      }
      auto isI32 = [&](mlir::Type t) {
        auto it = dyn_cast<cir::IntType>(t);
        return it && it.getWidth() == 32;
      };
      bool isLocaleRead = false;
      unsigned locPtrMask = 0;
      if (isI32(retTy)) {
        if (isGlibc && n == 2 && isPtr(0) && isPtr(1) &&
            symName == "wcscasecmp") {
          isLocaleRead = true;
          locPtrMask = (1u << 0) | (1u << 1);
        } else if (n == 3 && isPtr(0) && isPtr(1) &&
                   ((isPtr(2) && (symName == "strcasecmp_l" ||
                                  (isGlibc && symName == "wcscasecmp_l"))) ||
                    (isGlibc && isSizeUInt(type.getInput(2)) &&
                     symName == "wcsncasecmp"))) {
          isLocaleRead = true;
          locPtrMask = isPtr(2) ? ((1u << 0) | (1u << 1) | (1u << 2))
                                : ((1u << 0) | (1u << 1));
        } else if (n == 4 && isPtr(0) && isPtr(1) &&
                   isSizeUInt(type.getInput(2)) && isPtr(3) &&
                   (symName == "strncasecmp_l" ||
                    (isGlibc && symName == "wcsncasecmp_l"))) {
          isLocaleRead = true;
          locPtrMask = (1u << 0) | (1u << 1) | (1u << 3);
        } else if (n == 1 && isI32(type.getInput(0)) &&
                   (llvm::StringSwitch<bool>(symName)
                        .Cases({"isalnum", "isalpha", "isblank", "iscntrl",
                                "isdigit", "isgraph", "islower", "isprint",
                                "ispunct", "isspace", "isupper", "isxdigit",
                                "tolower", "toupper"},
                               true)
                        .Default(false) ||
                    (isGlibc &&
                     llvm::StringSwitch<bool>(symName)
                         .Cases({"iswalnum", "iswalpha", "iswblank", "iswcntrl",
                                 "iswdigit", "iswgraph", "iswlower", "iswprint",
                                 "iswpunct", "iswspace", "iswupper",
                                 "iswxdigit", "towlower", "towupper"},
                                true)
                         .Default(false)))) {
          isLocaleRead = true;
        } else if (n == 2 && isI32(type.getInput(0)) && isPtr(1) &&
                   (llvm::StringSwitch<bool>(symName)
                        .Cases({"isalnum_l", "isalpha_l", "isblank_l",
                                "iscntrl_l", "isdigit_l", "isgraph_l",
                                "islower_l", "isprint_l", "ispunct_l",
                                "isspace_l", "isupper_l", "isxdigit_l",
                                "tolower_l", "toupper_l"},
                               true)
                        .Default(false) ||
                    (isGlibc &&
                     llvm::StringSwitch<bool>(symName)
                         .Cases({"iswalnum_l", "iswalpha_l", "iswblank_l",
                                 "iswcntrl_l", "iswdigit_l", "iswgraph_l",
                                 "iswlower_l", "iswprint_l", "iswpunct_l",
                                 "iswspace_l", "iswupper_l", "iswxdigit_l",
                                 "towlower_l", "towupper_l"},
                                true)
                         .Default(false)))) {
          isLocaleRead = true;
          locPtrMask = 1u << 1;
        }
      }
      if (isLocaleRead) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kRef, kRef, kRef, kRef});
        for (unsigned i = 0; i < n; ++i) {
          if (locPtrMask & (1u << i)) {
            if (!decl.getArgAttr(i, "cir.readonly"))
              decl.setArgAttr(i, "cir.readonly", unit);
            if (!decl.getArgAttr(i, "cir.noescape"))
              decl.setArgAttr(i, "cir.noescape", unit);
          }
        }
        continue;
      }
      // C99 `<inttypes.h>`/`<wchar.h>` integer parsers
      // (`strtoimax`/`strtoumax`, `wcsto{l,ll,ul,ull,imax,umax}`, `*_l`),
      // glibc 2.38+ C23
      // `__isoc23_strto*`/`__isoc23_wcsto*` redirects, and POSIX
      // `inet_{addr,aton,pton}` (missing from LLVM's `TargetLibraryInfo`):
      // read input/locale, write only `*endptr`/`dst` and `errno`, never throw
      // or invoke callbacks.
      auto isIntArg = [&](unsigned i) {
        return i < n && isa<cir::IntType>(type.getInput(i));
      };
      llvm::StringRef strToName = symName;
      bool hasIsoC23Prefix = strToName.consume_front("__isoc23_");
      bool isStrTo3 =
          n == 3 && isPtr(0) && isPtr(1) && isIntArg(2) &&
          ((hasIsoC23Prefix &&
            llvm::StringSwitch<bool>(strToName)
                .Cases({"strtol", "strtoll", "strtoul", "strtoull"}, true)
                .Default(false)) ||
           llvm::StringSwitch<bool>(strToName)
               .Cases({"strtoimax", "strtoumax", "wcstol", "wcstoll", "wcstoul",
                       "wcstoull", "wcstoimax", "wcstoumax"},
                      true)
               .Default(false));
      bool isStrTo4 =
          n == 4 && isPtr(0) && isPtr(1) && isIntArg(2) && isPtr(3) &&
          llvm::StringSwitch<bool>(strToName)
              .Cases({"strtol_l", "strtoll_l", "strtoul_l", "strtoull_l",
                      "strtoimax_l", "strtoumax_l", "wcstol_l", "wcstoll_l",
                      "wcstoul_l", "wcstoull_l", "wcstoimax_l", "wcstoumax_l"},
                     true)
              .Default(false);
      bool isInetAddr = symName == "inet_addr" && n == 1 && isPtr(0);
      bool isInetAton =
          symName == "inet_aton" && n == 2 && isPtr(0) && isPtr(1);
      bool isInetPton = symName == "inet_pton" && n == 3 && isIntArg(0) &&
                        isPtr(1) && isPtr(2);
      if (isStrTo3 || isStrTo4 || isInetAddr || isInetAton || isInetPton) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, isInetAddr ? Memory{kRef, kRef, kModRef, kModRef}
                                   : Memory{kRef, kModRef, kModRef, kModRef});
        if (isStrTo3 || isStrTo4) {
          // Arg 0 (`nptr`) is stored into `*endptr` (no `cir.noescape`).
          if (!decl.getArgAttr(0, "cir.readonly"))
            decl.setArgAttr(0, "cir.readonly", unit);
          if (!decl.getArgAttr(1, "cir.writeonly"))
            decl.setArgAttr(1, "cir.writeonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
          if (isStrTo4) {
            if (!decl.getArgAttr(3, "cir.readonly"))
              decl.setArgAttr(3, "cir.readonly", unit);
            if (!decl.getArgAttr(3, "cir.noescape"))
              decl.setArgAttr(3, "cir.noescape", unit);
          }
        } else if (isInetAddr) {
          if (!decl.getArgAttr(0, "cir.readonly"))
            decl.setArgAttr(0, "cir.readonly", unit);
          if (!decl.getArgAttr(0, "cir.noescape"))
            decl.setArgAttr(0, "cir.noescape", unit);
        } else if (isInetAton) {
          if (!decl.getArgAttr(0, "cir.readonly"))
            decl.setArgAttr(0, "cir.readonly", unit);
          if (!decl.getArgAttr(0, "cir.noescape"))
            decl.setArgAttr(0, "cir.noescape", unit);
          if (!decl.getArgAttr(1, "cir.writeonly"))
            decl.setArgAttr(1, "cir.writeonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
        } else {
          // `inet_pton`: reads `src` (arg 1), writes `dst` (arg 2).
          if (!decl.getArgAttr(1, "cir.readonly"))
            decl.setArgAttr(1, "cir.readonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
          if (!decl.getArgAttr(2, "cir.noescape"))
            decl.setArgAttr(2, "cir.noescape", unit);
        }
        continue;
      }
    }
    if (!isNVPTX && !type.isVarArg() && !noBuiltin.contains(symName) &&
        isa<cir::PointerType>(type.getReturnType())) {
      unsigned n = type.getNumInputs();
      auto isPtr = [&](unsigned i) {
        return i < n && isa<cir::PointerType>(type.getInput(i));
      };
      auto isInt = [&](unsigned i) {
        return i < n && isa<cir::IntType>(type.getInput(i));
      };
      auto isSizeUInt = [&](unsigned i) {
        if (i >= n)
          return false;
        auto it = dyn_cast<cir::IntType>(type.getInput(i));
        return it && it.isUnsigned() &&
               (it.getWidth() == 32 || it.getWidth() == 64);
      };
      if (symName == "inet_ntop" && n == 4 && isInt(0) && isPtr(1) &&
          isPtr(2) && isInt(3)) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kRef, kModRef, kModRef, kModRef});
        if (!decl.getArgAttr(1, "cir.readonly"))
          decl.setArgAttr(1, "cir.readonly", unit);
        if (!decl.getArgAttr(1, "cir.noescape"))
          decl.setArgAttr(1, "cir.noescape", unit);
        // Arg 2 (`dst`) is returned on success, so omit `cir.noescape`.
        continue;
      }
      if (symName == "strcasestr" && n == 2 && isPtr(0) && isPtr(1)) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kRef, kRef, kRef, kRef});
        if (!decl.getArgAttr(0, "cir.readonly"))
          decl.setArgAttr(0, "cir.readonly", unit);
        if (!decl.getArgAttr(1, "cir.readonly"))
          decl.setArgAttr(1, "cir.readonly", unit);
        if (!decl.getArgAttr(1, "cir.noescape"))
          decl.setArgAttr(1, "cir.noescape", unit);
        continue;
      }
      unsigned readPtrMask = 0;
      unsigned noEscMask = 0;
      if ((symName == "rawmemchr" || symName == "strchrnul" ||
           symName == "index" || symName == "rindex" || symName == "wcschr" ||
           symName == "wcsrchr" || symName == "wcschrnul") &&
          n == 2 && isPtr(0) && isInt(1)) {
        readPtrMask = 1u << 0;
      } else if (symName == "wmemchr" && n == 3 && isPtr(0) && isInt(1) &&
                 isSizeUInt(2)) {
        readPtrMask = 1u << 0;
      } else if ((symName == "wcsstr" || symName == "wcspbrk") && n == 2 &&
                 isPtr(0) && isPtr(1)) {
        readPtrMask = (1u << 0) | (1u << 1);
        noEscMask = 1u << 1;
      } else if (symName == "memmem" && n == 4 && isPtr(0) && isSizeUInt(1) &&
                 isPtr(2) && isSizeUInt(3) &&
                 type.getInput(1) == type.getInput(3)) {
        readPtrMask = (1u << 0) | (1u << 2);
        noEscMask = 1u << 2;
      }
      if (readPtrMask != 0) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, kRef, kNoModRef, kNoModRef});
        for (unsigned i = 0; i < n; ++i) {
          if ((readPtrMask & (1u << i)) && !decl.getArgAttr(i, "cir.readonly"))
            decl.setArgAttr(i, "cir.readonly", unit);
          if ((noEscMask & (1u << i)) && !decl.getArgAttr(i, "cir.noescape"))
            decl.setArgAttr(i, "cir.noescape", unit);
        }
        continue;
      }
      // C99/POSIX wide-char memory and string copy/move/set/concat helpers
      // returning a pointer (missing from LLVM's `TargetLibraryInfo`): never
      // `cir.noalias` on overlapping-safe calls, never `cir.noescape` on
      // returned arg 0, never `cir.writeonly` on read-modify-write
      // `wcscat`/`wcsncat` dst.
      auto isWcharArg = [&](unsigned i) {
        if (i >= n)
          return false;
        auto it = dyn_cast<cir::IntType>(type.getInput(i));
        return it && (it.getWidth() == 16 || it.getWidth() == 32);
      };
      bool isWmemset = symName == "wmemset" && n == 3 && isPtr(0) &&
                       isWcharArg(1) && isSizeUInt(2);
      bool isWideCopy =
          isPtr(0) && isPtr(1) &&
          ((n == 2 && (symName == "wcscpy" || symName == "wcpcpy")) ||
           (n == 3 && isSizeUInt(2) &&
            (symName == "wmemcpy" || symName == "wmemmove" ||
             symName == "wmempcpy" || symName == "wcsncpy" ||
             symName == "wcpncpy")));
      bool isWideCat = isPtr(0) && isPtr(1) &&
                       ((n == 2 && symName == "wcscat") ||
                        (n == 3 && isSizeUInt(2) && symName == "wcsncat"));
      if (isWmemset || isWideCopy || isWideCat) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kNoModRef, isWmemset ? kMod : kModRef, kNoModRef,
                               kNoModRef});
        if ((isWmemset || isWideCopy) && !decl.getArgAttr(0, "cir.writeonly"))
          decl.setArgAttr(0, "cir.writeonly", unit);
        if (!isWmemset) {
          if (!decl.getArgAttr(1, "cir.readonly"))
            decl.setArgAttr(1, "cir.readonly", unit);
          if (!decl.getArgAttr(1, "cir.noescape"))
            decl.setArgAttr(1, "cir.noescape", unit);
        }
        continue;
      }
    } else if (!isNVPTX && !noBuiltin.contains(symName) && !type.isVarArg() &&
               isa<cir::FPTypeInterface>(type.getReturnType())) {
      unsigned n = type.getNumInputs();
      auto isPtr = [&](unsigned i) {
        return i < n && isa<cir::PointerType>(type.getInput(i));
      };
      if (((symName == "strtold" || symName == "wcstod" ||
            symName == "wcstof" || symName == "wcstold") &&
           n == 2 && isPtr(0) && isPtr(1)) ||
          ((symName == "strtod_l" || symName == "strtof_l" ||
            symName == "strtold_l" || symName == "wcstod_l" ||
            symName == "wcstof_l" || symName == "wcstold_l") &&
           n == 3 && isPtr(0) && isPtr(1) && isPtr(2))) {
        ++numLibFuncs;
        if (!getExtra(decl, "nothrow"))
          setExtra(decl, "nothrow", unit);
        setExtra(decl, "willreturn", unit);
        setExtra(decl, "nofree", unit);
        setExtra(decl, "nosync", unit);
        setExtra(decl, "norecurse", unit);
        setExtra(decl, "nocallback", unit);
        setMemory(decl, Memory{kRef, kModRef, kModRef, kModRef});
        // Arg 0 (`nptr`) is stored into `*endptr`, so omit `cir.noescape`.
        if (!decl.getArgAttr(0, "cir.readonly"))
          decl.setArgAttr(0, "cir.readonly", unit);
        if (!decl.getArgAttr(1, "cir.writeonly"))
          decl.setArgAttr(1, "cir.writeonly", unit);
        if (!decl.getArgAttr(1, "cir.noescape"))
          decl.setArgAttr(1, "cir.noescape", unit);
        if (n == 3) {
          if (!decl.getArgAttr(2, "cir.readonly"))
            decl.setArgAttr(2, "cir.readonly", unit);
          if (!decl.getArgAttr(2, "cir.noescape"))
            decl.setArgAttr(2, "cir.noescape", unit);
        }
        continue;
      }
    }
    if (!llvmContext) {
      llvmContext = std::make_unique<llvm::LLVMContext>();
      llvmModule =
          std::make_unique<llvm::Module>("cir-function-attrs", *llvmContext);
      tlii = std::make_unique<llvm::TargetLibraryInfoImpl>(moduleTriple);
    }
    SmallVector<llvm::Type *> params;
    bool ok = true;
    for (Type t : type.getInputs()) {
      llvm::Type *lt = toLLVMType(t, *llvmContext);
      ok &= lt != nullptr;
      params.push_back(lt);
    }
    llvm::Type *ret = toLLVMType(type.getReturnType(), *llvmContext);
    if (!ok || !ret)
      continue;
    auto *ft = llvm::FunctionType::get(ret, params, type.isVarArg());
    llvm::Function *f =
        llvm::Function::Create(ft, llvm::GlobalValue::ExternalLinkage,
                               decl.getSymName(), llvmModule.get());
    auto erase = llvm::make_scope_exit([&] { f->eraseFromParent(); });
    llvm::TargetLibraryInfo tli(*tlii);
    llvm::LibFunc lf;
    if (f->getName() != decl.getSymName() ||
        noBuiltin.contains(decl.getSymName()) || !tli.getLibFunc(*f, lf) ||
        !tli.has(lf))
      continue;
    if (!llvm::inferNonMandatoryLibFuncAttrs(*f, tli))
      continue;
    ++numLibFuncs;
    if (f->doesNotThrow() && !getExtra(decl, "nothrow"))
      setExtra(decl, "nothrow", unit);
    if (f->willReturn())
      setExtra(decl, "willreturn", unit);
    if (f->doesNotFreeMemory())
      setExtra(decl, "nofree", unit);
    if (f->hasNoSync())
      setExtra(decl, "nosync", unit);
    if (f->doesNotRecurse())
      setExtra(decl, "norecurse", unit);
    if (f->hasFnAttribute(llvm::Attribute::NoCallback))
      setExtra(decl, "nocallback", unit);
    if (f->doesNotReturn())
      setExtra(decl, "noreturn", unit);
    llvm::MemoryEffects me = f->getMemoryEffects();
    if (me != llvm::MemoryEffects::unknown()) {
      Memory m;
      m.other = modRefCode(me.getModRef(llvm::IRMemLocation::Other));
      m.arg = modRefCode(me.getModRef(llvm::IRMemLocation::ArgMem));
      m.inaccessible =
          modRefCode(me.getModRef(llvm::IRMemLocation::InaccessibleMem));
      m.errnoMem = modRefCode(me.getModRef(llvm::IRMemLocation::ErrnoMem));
      // LLVM's target memories are not modeled here: keep them as other
      // memory.
      m.other |= modRefCode(me.getModRef(llvm::IRMemLocation::TargetMem0)) |
                 modRefCode(me.getModRef(llvm::IRMemLocation::TargetMem1));
      setMemory(decl, m);
    }
    for (unsigned i = 0; i < params.size(); ++i) {
      llvm::AttributeSet pa = f->getAttributes().getParamAttrs(i);
      auto set = [&](llvm::Attribute::AttrKind kind, StringRef name) {
        if (pa.hasAttribute(kind) && !decl.getArgAttr(i, name))
          decl.setArgAttr(i, name, unit);
      };
      if (params[i]->isPointerTy()) {
        if (llvm::capturesNothing(pa.getCaptureInfo()) &&
            !decl.getArgAttr(i, "cir.noescape"))
          decl.setArgAttr(i, "cir.noescape", unit);
        set(llvm::Attribute::ReadOnly, "cir.readonly");
        set(llvm::Attribute::WriteOnly, "cir.writeonly");
        set(llvm::Attribute::ReadNone, "cir.readnone");
        set(llvm::Attribute::NoAlias, "cir.noalias");
        set(llvm::Attribute::NonNull, "cir.nonnull");
      }
      set(llvm::Attribute::Returned, "cir.returned");
      set(llvm::Attribute::NoUndef, "cir.noundef");
    }
    if (decl.getNumResults() == 1) {
      llvm::AttributeSet ra = f->getAttributes().getRetAttrs();
      auto setRes = [&](llvm::Attribute::AttrKind kind, StringRef name) {
        if (ra.hasAttribute(kind) && !decl.getResultAttr(0, name))
          decl.setResultAttr(0, name, unit);
      };
      setRes(llvm::Attribute::NoAlias, "cir.noalias");
      setRes(llvm::Attribute::NoUndef, "cir.noundef");
      setRes(llvm::Attribute::NonNull, "cir.nonnull");
    }
  }
  // Strip default `-fconvergent-functions` `convergent` attributes from direct
  // call sites of verified non-convergent NVPTX `libdevice.10.bc` declarations
  // (matching the stripped declarations above), while honoring per-call
  // `nobuiltin`/`no-builtins`/`strictfp`.
  if (!nvNonConvergentDecls.empty()) {
    module.walk([&](cir::CallOp call) {
      if (call.isIndirect() || call->hasAttr("nobuiltin"))
        return;
      auto sym = call.getCalleeAttr();
      if (!sym || !nvNonConvergentDecls.contains(sym.getAttr()))
        return;
      if (auto extra = call.getExtraAttrs()) {
        auto d = extra->getElements();
        if (d.get("nobuiltin") || d.get("no-builtins") || d.get("strictfp"))
          return;
      }
      if (auto parent = call->getParentOfType<cir::FuncOp>()) {
        if (getExtra(parent, "strictfp") || getExtra(parent, "no-builtins"))
          return;
      }
      stripConvergentAttr(call);
    });
  }
}

void FunctionAttrsPass::inferFastCC(ModuleOp module) {
  // Names used other than as the callee of a direct call: any string in any
  // attribute (an address taken, an alias, a vtable entry, `used`, the
  // constructors' list), and any name an inline asm string mentions.
  llvm::DenseSet<StringAttr> otherUses;
  SmallVector<StringRef> asmStrings;
  llvm::DenseMap<StringAttr, SmallVector<Operation *>> calls;
  AttrTypeWalker walker;
  // Debug information names functions too: a subprogram's linkage name is its
  // function's own name, and -g must not keep a function from fastcc. The
  // walks are pre-order, so the skip comes before the strings inside.
  walker.addWalk([](LLVM::DINodeAttr) { return WalkResult::skip(); });
  walker.addWalk([&](StringAttr s) { otherUses.insert(s); });
  walker.walk<WalkOrder::PreOrder>(module->getAttrDictionary());
  NamedAttrList attrs;
  module.walk([&](Operation *op) {
    attrs.assign(op->getRawDictionaryAttrs().getValue());
    op->getName().populateInherentAttrs(op, attrs);
    bool isFunc = isa<cir::FuncOp>(op);
    bool isCall = isa<cir::CallOp, cir::TryCallOp>(op);
    if (isCall)
      if (auto callee = op->getAttrOfType<FlatSymbolRefAttr>("callee"))
        calls[callee.getAttr()].push_back(op);
    if (auto asmOp = dyn_cast<cir::InlineAsmOp>(op))
      asmStrings.push_back(asmOp.getAsmString());
    for (NamedAttribute attr : attrs) {
      StringRef n = attr.getName().getValue();
      if (isFunc &&
          (n == SymbolTable::getSymbolAttrName() || n == "function_type"))
        continue;
      if (isCall && n == "callee")
        continue;
      walker.walk<WalkOrder::PreOrder>(attr.getValue());
    }
  });
  for (auto fn : module.getOps<cir::FuncOp>()) {
    if (fn.isDeclaration() || fn.getAliasee() ||
        !cir::isLocalLinkage(fn.getLinkage()) ||
        fn.getCallingConv() != cir::CallingConv::C ||
        fn.getFunctionType().isVarArg() || fn.getCoroutine() ||
        fn.getOptNone() || fn.getNoProto() ||
        otherUses.contains(fn.getSymNameAttr()))
      continue;
    StringRef name = fn.getSymName();
    if (llvm::any_of(asmStrings, [&](StringRef s) { return s.contains(name); }))
      continue;
    auto it = calls.find(fn.getSymNameAttr());
    if (it == calls.end())
      continue;
    // A musttail call needs its caller's calling convention to match its
    // callee's (LLVM's GlobalOpt also leaves such a function alone).
    if (fn.getBody()
            .walk([&](Operation *op) {
              return isa<cir::CallOp, cir::TryCallOp>(op) && isMustTail(op)
                         ? WalkResult::interrupt()
                         : WalkResult::advance();
            })
            .wasInterrupted())
      continue;
    // Every call must pass what the definition takes (LLVM's GlobalOpt asks
    // the same of a call through a mismatched prototype).
    cir::FuncType type = fn.getFunctionType();
    bool ok = true;
    for (Operation *call : it->second) {
      if (callingConvOf(call) != cir::CallingConv::C || isMustTail(call))
        ok = false;
      auto direct = dyn_cast<cir::CallOp>(call);
      if (!direct ||
          !llvm::equal(direct.getArgOperands().getTypes(), type.getInputs()) ||
          (direct->getNumResults() ? direct->getResult(0).getType() : Type()) !=
              (isa<cir::VoidType>(type.getReturnType()) ? Type()
                                                        : type.getReturnType()))
        ok = false;
    }
    if (!ok)
      continue;
    fn.setCallingConv(cir::CallingConv::Fast);
    for (Operation *call : it->second)
      setCallingConv(call, cir::CallingConv::Fast);
    ++numFastCC;
  }
}

void FunctionAttrsPass::runOnOperation() {
  ModuleOp module = getOperation();
  MLIRContext *ctx = module.getContext();
  UnitAttr unit = UnitAttr::get(ctx);
  SymbolTable symbols(module);
  DataLayout dl(module);
  LayoutCache layout{dl};

  if (libFuncs)
    inferLibFuncAttrs(module);

  // The functions whose bodies this unit's calls run.
  SmallVector<cir::FuncOp> defs;
  llvm::DenseMap<Operation *, unsigned> index;
  for (auto fn : module.getOps<cir::FuncOp>()) {
    if (fn.isDeclaration() || fn.getAliasee())
      continue;
    index[fn] = defs.size();
    defs.push_back(fn);
  }
  // A sanitizer instruments the body after the conversion, with shadow
  // accesses and runtime calls the facts would not cover: no facts for it,
  // as if the pass had not run.
  auto sanitized = [&](cir::FuncOp fn) {
    return llvm::any_of(
        ArrayRef<StringRef>{"sanitize_address", "sanitize_hwaddress",
                            "sanitize_memory", "sanitize_thread",
                            "sanitize_memtag", "sanitize_type",
                            "sanitize_numerical_stability", "sanitize_realtime",
                            "sanitize_alloc_token"},
        [&](StringRef name) { return bool(getExtra(fn, name)); });
  };
  auto isCandidate = [&](cir::FuncOp fn) {
    return isExactDefinition(fn) && !fn.getOptNone() && !fn.getCoroutine() &&
           !getExtra(fn, "naked") && !sanitized(fn);
  };
  auto isConvergentCandidate = [&](cir::FuncOp fn) {
    return isNonInterposableDefinition(fn) && !fn.getOptNone() &&
           !fn.getCoroutine() && !getExtra(fn, "naked") && !sanitized(fn);
  };

  // `returned`: every return returns the same argument.
  for (cir::FuncOp fn : defs) {
    if (!isCandidate(fn) || fn.getNumResults() != 1)
      continue;
    std::optional<unsigned> arg;
    bool same = true;
    fn.getBody().walk([&](cir::ReturnOp ret) {
      auto blockArg = ret.getNumOperands() == 1
                          ? dyn_cast<BlockArgument>(ret.getOperand(0))
                          : BlockArgument();
      if (!blockArg || blockArg.getOwner() != &fn.getBody().front() ||
          (arg && *arg != blockArg.getArgNumber())) {
        same = false;
        return WalkResult::interrupt();
      }
      arg = blockArg.getArgNumber();
      return WalkResult::advance();
    });
    if (same && arg &&
        fn.getFunctionType().getInput(*arg) ==
            fn.getFunctionType().getReturnType() &&
        !fn.getArgAttr(*arg, "cir.returned")) {
      fn.setArgAttr(*arg, "cir.returned", unit);
      ++numReturned;
    }
  }

  // nofree, nosync, norecurse, willreturn: bottom-up over the components of
  // the call graph of the definitions.
  PureIntrinsicCache intrCache;
  SmallVector<BodyFacts> facts;
  facts.reserve(defs.size());
  for (cir::FuncOp fn : defs)
    facts.push_back(scanBody(fn, intrCache));
  auto calleeDef = [&](StringAttr name) -> std::optional<unsigned> {
    Operation *op = symbols.lookup(name);
    auto it = op ? index.find(op) : index.end();
    if (it == index.end())
      return std::nullopt;
    return it->second;
  };
  // Tarjan's components, callees first.
  SmallVector<unsigned> order, ends;
  {
    SmallVector<int> num(defs.size(), -1), low(defs.size(), 0);
    SmallVector<bool> onStack(defs.size(), false);
    SmallVector<unsigned> stack;
    int counter = 0;
    struct Frame {
      unsigned v;
      unsigned next;
    };
    for (unsigned root = 0; root < defs.size(); ++root) {
      if (num[root] >= 0)
        continue;
      SmallVector<Frame> work;
      work.push_back({root, 0});
      num[root] = low[root] = counter++;
      stack.push_back(root);
      onStack[root] = true;
      while (!work.empty()) {
        Frame &f = work.back();
        unsigned v = f.v;
        if (f.next < facts[v].callees.size()) {
          std::optional<unsigned> w = calleeDef(facts[v].callees[f.next++]);
          if (!w)
            continue;
          if (num[*w] < 0) {
            num[*w] = low[*w] = counter++;
            stack.push_back(*w);
            onStack[*w] = true;
            work.push_back({*w, 0});
          } else if (onStack[*w]) {
            low[v] = std::min(low[v], num[*w]);
          }
          continue;
        }
        if (low[v] == num[v]) {
          unsigned w;
          do {
            w = stack.pop_back_val();
            onStack[w] = false;
            order.push_back(w);
          } while (w != v);
          ends.push_back(order.size());
        }
        work.pop_back();
        if (!work.empty())
          low[work.back().v] = std::min(low[work.back().v], low[v]);
      }
    }
  }

  enum Kind : unsigned { NoFree, NoSync, NoRecurse, WillReturn, NumKinds };
  static constexpr StringLiteral kNames[NumKinds] = {"nofree", "nosync",
                                                     "norecurse", "willreturn"};
  SmallVector<std::array<bool, NumKinds>> has(defs.size());
  // What a callee outside the definitions inferred here carries: an
  // attribute it was declared with (a non-exact body's own attributes come
  // from its declaration in the source, never from this pass).
  auto calleeHas = [&](StringAttr name, Kind k) {
    if (std::optional<unsigned> d = calleeDef(name); d && isCandidate(defs[*d]))
      return has[*d][k];
    auto fn = dyn_cast_or_null<cir::FuncOp>(symbols.lookup(name));
    if (!fn)
      return false;
    if (getExtra(fn, kNames[k]))
      return true;
    // A function the frontend calls const or pure returns, as LLVM's
    // lowering of it says.
    if (k == WillReturn)
      if (auto se = dyn_cast_or_null<cir::SideEffectAttr>(
              getExtra(fn, "side_effect")))
        return se.getValue() != cir::SideEffect::All;
    return false;
  };
  SmallVector<std::optional<Memory>> memories(defs.size());
  // What a callee outside the component may do to memory: what this pass
  // found for an exact definition, else what it is declared to do (its
  // `memory` entry, or const or pure).
  auto calleeMemory = [&](StringAttr name) -> std::optional<Memory> {
    if (std::optional<unsigned> d = calleeDef(name); d && isCandidate(defs[*d]))
      return memories[*d];
    auto fn = dyn_cast_or_null<cir::FuncOp>(symbols.lookup(name));
    if (!fn || fn.getAliasee())
      return std::nullopt;
    if (auto mem = dyn_cast_or_null<DenseI32ArrayAttr>(getExtra(fn, "memory"));
        mem && mem.size() == 4) {
      Memory m;
      m.other = mem[0];
      m.arg = mem[1];
      m.inaccessible = mem[2];
      m.errnoMem = mem[3];
      return m;
    }
    if (auto se = dyn_cast_or_null<cir::SideEffectAttr>(
            getExtra(fn, "side_effect"))) {
      if (se.getValue() == cir::SideEffect::Const)
        return Memory();
      if (se.getValue() == cir::SideEffect::Pure) {
        Memory m;
        m.other = m.arg = m.inaccessible = m.errnoMem = kRef;
        return m;
      }
    }
    return std::nullopt;
  };
  auto calleeNoCallback = [&](StringAttr name) {
    auto fn = dyn_cast_or_null<cir::FuncOp>(symbols.lookup(name));
    return fn && fn.isDeclaration() && getExtra(fn, "nocallback");
  };
  SmallVector<bool> nonConvergent(defs.size(), false);
  for (unsigned v = 0; v < defs.size(); ++v)
    nonConvergent[v] = !hasConvergentAttr(defs[v]);
  llvm::DenseSet<StringAttr> strippedConvergentDefs;
  unsigned begin = 0;
  for (unsigned end : ends) {
    ArrayRef<unsigned> scc(order.data() + begin, end - begin);
    begin = end;
    llvm::SmallDenseSet<unsigned, 4> members(scc.begin(), scc.end());
    bool allCandidates =
        llvm::all_of(scc, [&](unsigned v) { return isCandidate(defs[v]); });
    // Argument facts, from what the callees declare (or were given in an
    // earlier component).
    auto param = [&](cir::CallOp call, unsigned i) -> std::optional<ArgUse> {
      StringAttr name = call.getCalleeAttr().getAttr();
      if (std::optional<unsigned> d = calleeDef(name);
          d && members.contains(*d))
        return std::nullopt;
      auto callee = dyn_cast_or_null<cir::FuncOp>(symbols.lookup(name));
      // A call through a prototype that does not match (a K&R call) passes
      // what the definition may read as something else.
      if (!callee || callee.getAliasee() ||
          !llvm::equal(call.getArgOperands().getTypes(),
                       callee.getFunctionType().getInputs()))
        return std::nullopt;
      ArgUse p;
      p.captured = !callee.getArgAttr(i, "cir.noescape");
      if (callee.getArgAttr(i, "cir.readnone"))
        return p;
      p.reads = !callee.getArgAttr(i, "cir.writeonly");
      p.writes = !callee.getArgAttr(i, "cir.readonly");
      // What the callee may do to the memory of its pointer arguments, as
      // its memory effects (found here or declared) say.
      if (std::optional<Memory> m = calleeMemory(name)) {
        p.reads &= bool(m->arg & kRef);
        p.writes &= bool(m->arg & kMod);
      }
      return p;
    };
    for (unsigned v : scc) {
      cir::FuncOp fn = defs[v];
      if (!isCandidate(fn))
        continue;
      cir::FuncType type = fn.getFunctionType();
      Block &entry = fn.getBody().front();
      for (unsigned i = 0, e = type.getNumInputs(); i < e; ++i) {
        if (!isPointer(type.getInput(i)) || i >= entry.getNumArguments())
          continue;
        ArgUse u = walkArgument(entry.getArgument(i), param);
        // Only an argument written through may initialize memory.
        if (u.writes && !fn.getArgAttr(i, "cir.initializes")) {
          SmallVector<std::pair<int64_t, int64_t>> ranges =
              initializedRanges(fn, entry.getArgument(i), layout);
          if (!ranges.empty()) {
            SmallVector<int64_t> flat;
            for (auto [lo, hi] : ranges) {
              flat.push_back(lo);
              flat.push_back(hi);
            }
            fn.setArgAttr(i, "cir.initializes",
                          DenseI64ArrayAttr::get(ctx, flat));
            ++numInitializes;
          }
        }
        if (u.captured)
          continue;
        if (!u.addressIsNull && !fn.getArgAttr(i, "cir.noescape")) {
          fn.setArgAttr(i, "cir.noescape", unit);
          ++numNoCapture;
        }
        if (!u.reads && !u.writes) {
          fn.setArgAttr(i, "cir.readnone", unit);
          ++numReadNone;
        } else if (!u.writes) {
          fn.setArgAttr(i, "cir.readonly", unit);
          ++numReadOnly;
        } else if (!u.reads) {
          fn.setArgAttr(i, "cir.writeonly", unit);
          ++numWriteOnly;
        }
      }
    }
    // Interprocedural convergent pruning (matches LLVM `inferConvergent`):
    // if every member of an SCC has a non-interposable definition and executes
    // no convergent, opaque, volatile/atomic, inline-asm, or indirect-call
    // operations, and calls no convergent callee outside the SCC, strip
    // `convergent` from every member in the SCC.
    bool anyConvergentInScc = llvm::any_of(
        scc, [&](unsigned v) { return hasConvergentAttr(defs[v]); });
    if (anyConvergentInScc && llvm::all_of(scc, [&](unsigned v) {
          return isConvergentCandidate(defs[v]);
        })) {
      bool sccNonConvergent = true;
      for (unsigned v : scc) {
        const BodyFacts &b = facts[v];
        if (b.indirectCall || b.opaque || b.orders) {
          sccNonConvergent = false;
          break;
        }
        for (auto [calleeName, siteConvergent] : b.callSites) {
          if (std::optional<unsigned> d = calleeDef(calleeName)) {
            if (members.contains(*d))
              continue;
            if (!nonConvergent[*d]) {
              sccNonConvergent = false;
              break;
            }
            // If the callee was already non-convergent before this pass yet the
            // call site explicitly carries `convergent`, preserve it.
            if (siteConvergent &&
                !strippedConvergentDefs.contains(calleeName)) {
              sccNonConvergent = false;
              break;
            }
          } else {
            auto callee =
                dyn_cast_or_null<cir::FuncOp>(symbols.lookup(calleeName));
            if (!callee || callee.getAliasee() || hasConvergentAttr(callee) ||
                siteConvergent) {
              sccNonConvergent = false;
              break;
            }
          }
        }
        if (!sccNonConvergent)
          break;
      }
      if (sccNonConvergent) {
        for (unsigned v : scc) {
          nonConvergent[v] = true;
          if (hasConvergentAttr(defs[v])) {
            stripConvergentAttr(defs[v]);
            strippedConvergentDefs.insert(defs[v].getSymNameAttr());
          }
        }
      }
    }
    if (!allCandidates)
      continue;
    // Memory effects: the union of the members' bodies.
    {
      std::optional<Memory> sccMemory = Memory();
      for (unsigned v : scc) {
        std::optional<Memory> m = localMemory(
            defs[v],
            [&](StringAttr name) {
              std::optional<unsigned> d = calleeDef(name);
              return d && members.contains(*d);
            },
            calleeMemory,
            [&](StringAttr name) {
              return dyn_cast_or_null<cir::FuncOp>(symbols.lookup(name));
            },
            intrCache);
        if (!m) {
          sccMemory = std::nullopt;
          break;
        }
        sccMemory->other |= m->other;
        sccMemory->arg |= m->arg;
        sccMemory->inaccessible |= m->inaccessible;
        sccMemory->errnoMem |= m->errnoMem;
      }
      for (unsigned v : scc)
        memories[v] = sccMemory;
    }
    bool recursive = scc.size() > 1;
    for (unsigned v : scc)
      for (StringAttr c : facts[v].callees)
        if (std::optional<unsigned> d = calleeDef(c); d && *d == v)
          recursive = true;
    // nofree and nosync hold for the whole component when no member does
    // anything else and every call leaves the component only to callees
    // that have them.
    for (Kind k : {NoFree, NoSync}) {
      bool all = true;
      for (unsigned v : scc) {
        const BodyFacts &b = facts[v];
        if (b.indirectCall || b.opaque || (k == NoSync && b.orders)) {
          all = false;
          break;
        }
        for (StringAttr c : b.callees) {
          std::optional<unsigned> d = calleeDef(c);
          if (d && members.contains(*d))
            continue;
          if (!calleeHas(c, k)) {
            all = false;
            break;
          }
        }
        if (!all)
          break;
      }
      for (unsigned v : scc)
        has[v][k] = all;
    }
    // willreturn for a mustprogress function that only reads memory: it
    // cannot loop or recurse forever without an effect, and it does not
    // trap.
    for (unsigned v : scc)
      if (getExtra(defs[v], "mustprogress") && memories[v] &&
          memories[v]->readOnly())
        has[v][WillReturn] = true;
    // norecurse, and willreturn by the absence of loops, only for a
    // component of one function that does not call itself.
    if (recursive)
      continue;
    unsigned v = scc.front();
    const BodyFacts &b = facts[v];
    bool norecurse = !b.indirectCall && !b.opaque;
    for (StringAttr c : b.callees)
      norecurse &= calleeHas(c, NoRecurse) || calleeNoCallback(c);
    has[v][NoRecurse] = norecurse;
    // willreturn for a function without loops, volatile or atomic accesses,
    // and with every call to a function that returns.
    if (!has[v][WillReturn] && !b.indirectCall && !b.opaque && !b.orders &&
        !b.loops) {
      bool willReturn = true;
      for (StringAttr c : b.callees)
        willReturn &= calleeHas(c, WillReturn);
      has[v][WillReturn] = willReturn;
    }
  }
  for (unsigned v = 0; v < defs.size(); ++v) {
    cir::FuncOp fn = defs[v];
    if (!isCandidate(fn))
      continue;
    if (memories[v]) {
      setMemory(fn, *memories[v]);
      ++numMemory;
    }
    for (unsigned k = 0; k < NumKinds; ++k) {
      if (!has[v][k] || getExtra(fn, kNames[k]))
        continue;
      setExtra(fn, kNames[k], unit);
      switch (k) {
      case NoFree:
        ++numNoFree;
        break;
      case NoSync:
        ++numNoSync;
        break;
      case NoRecurse:
        ++numNoRecurse;
        break;
      case WillReturn:
        ++numWillReturn;
        break;
      }
    }
  }

  // Strip default `convergent` from direct call sites targeting definitions
  // proven non-convergent in the SCC pass above (leaving `optnone` callers
  // untouched).
  if (!strippedConvergentDefs.empty()) {
    module.walk([&](Operation *op) {
      if (!isa<cir::CallOp, cir::TryCallOp>(op))
        return;
      auto sym = op->getAttrOfType<FlatSymbolRefAttr>("callee");
      if (!sym || !strippedConvergentDefs.contains(sym.getAttr()))
        return;
      if (auto parent = op->getParentOfType<cir::FuncOp>();
          parent && parent.getOptNone())
        return;
      stripConvergentAttr(op);
    });
  }

  if (fastCC)
    inferFastCC(module);
}

} // namespace

std::unique_ptr<Pass> mlir::createFunctionAttrsPass() {
  return std::make_unique<FunctionAttrsPass>();
}
