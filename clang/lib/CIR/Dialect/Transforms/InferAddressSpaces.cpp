//===- InferAddressSpaces.cpp - Propagate specific pointer address spaces
//--===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Propagates known specific pointer address spaces (e.g. CUDA/GPU
// `offload_local` shared, `offload_global` global, `offload_constant` constant,
// `offload_private` local, or non-zero `target_address_space`) through
// structured ClangIR pointer operations, private non-escaping pointer stack
// slots, and direct calls to locally-bound device helpers.
//
// Eliminates generic-pointer `cir.cast address_space` (`addrspacecast` / CVTA)
// round-trips, upgrades `cir.load`, `cir.store`, `cir.copy`, `cir.atomic.*`,
// and same-AS `cir.cmp` operations to specific-AS pointers, constant-folds
// NVPTX `nvvm.isspacep.*` predicates when sound, and clones/specializes local
// device helpers when call sites supply known specific-AS pointers.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "StdHelpers.h"
#include "StdQueries.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/TargetParser/Triple.h"

#include <optional>
#include <string>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_INFERADDRESSSPACES
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

enum class ASState : uint8_t { Bottom, Specific, Generic };

struct ASFact {
  ASState state = ASState::Bottom;
  mlir::ptr::MemorySpaceAttrInterface as = nullptr;

  bool operator==(const ASFact &o) const {
    return state == o.state && as == o.as;
  }
  bool operator!=(const ASFact &o) const { return !(*this == o); }

  static ASFact bottom() { return {}; }
  static ASFact specific(mlir::ptr::MemorySpaceAttrInterface attr) {
    return {ASState::Specific, attr};
  }
  static ASFact generic() { return {ASState::Generic, nullptr}; }

  bool isSpecific() const {
    return state == ASState::Specific && as != nullptr;
  }
};

ASFact joinFacts(ASFact a, ASFact b) {
  if (a.state == ASState::Bottom)
    return b;
  if (b.state == ASState::Bottom)
    return a;
  if (a.state == ASState::Generic || b.state == ASState::Generic)
    return ASFact::generic();
  if (a.as == b.as)
    return a;
  return ASFact::generic();
}

bool isGenericAddrSpace(mlir::ptr::MemorySpaceAttrInterface attr) {
  if (!attr)
    return true;
  if (auto lang = dyn_cast<cir::LangAddressSpaceAttr>(attr)) {
    auto k = lang.getValue();
    return k == cir::LangAddressSpace::Default ||
           k == cir::LangAddressSpace::OffloadGeneric;
  }
  if (auto tgt = dyn_cast<cir::TargetAddressSpaceAttr>(attr))
    return tgt.getValue() == 0;
  return false;
}

bool isGenericPtrType(Type t) {
  auto pt = dyn_cast<cir::PointerType>(t);
  return pt && isGenericAddrSpace(pt.getAddrSpace());
}

mlir::ptr::MemorySpaceAttrInterface specificAddrSpaceOf(Type t, bool isNVPTX) {
  auto pt = dyn_cast<cir::PointerType>(t);
  if (!pt)
    return nullptr;
  mlir::ptr::MemorySpaceAttrInterface as = pt.getAddrSpace();
  if (isGenericAddrSpace(as))
    return nullptr;
  // On NVPTX, address space 6 is 32-bit read-only kernel param space (`p6`),
  // not generic-castable via CVTA.
  if (isNVPTX)
    if (auto tgt = dyn_cast<cir::TargetAddressSpaceAttr>(as))
      if (tgt.getValue() == 6)
        return nullptr;
  return as;
}

bool isReadOnlyAddrSpace(mlir::ptr::MemorySpaceAttrInterface attr,
                         bool isNVPTX) {
  if (auto lang = dyn_cast_or_null<cir::LangAddressSpaceAttr>(attr))
    return lang.getValue() == cir::LangAddressSpace::OffloadConstant;
  if (isNVPTX)
    if (auto tgt = dyn_cast_or_null<cir::TargetAddressSpaceAttr>(attr))
      return tgt.getValue() == 4;
  return false;
}

bool isAtomicEligibleAddrSpace(mlir::ptr::MemorySpaceAttrInterface attr,
                               bool isNVPTX) {
  if (auto lang = dyn_cast_or_null<cir::LangAddressSpaceAttr>(attr)) {
    auto k = lang.getValue();
    return k == cir::LangAddressSpace::OffloadGlobal ||
           k == cir::LangAddressSpace::OffloadLocal;
  }
  if (isNVPTX)
    if (auto tgt = dyn_cast_or_null<cir::TargetAddressSpaceAttr>(attr))
      return tgt.getValue() == 1 || tgt.getValue() == 3;
  return false;
}

/// Maps NVPTX `nvvm.isspacep.*` intrinsic names to their canonical NVPTX
/// address-space bucket: 1=global, 3=shared/local, 4=constant, 5=private.
std::optional<unsigned> nvvmIsSpacePBucket(StringRef intrName) {
  if (intrName == "nvvm.isspacep.global")
    return 1;
  if (intrName == "nvvm.isspacep.shared")
    return 3;
  if (intrName == "nvvm.isspacep.const")
    return 4;
  if (intrName == "nvvm.isspacep.local")
    return 5;
  return std::nullopt;
}

std::optional<unsigned>
nvptxBucketOf(mlir::ptr::MemorySpaceAttrInterface attr) {
  if (auto lang = dyn_cast_or_null<cir::LangAddressSpaceAttr>(attr)) {
    switch (lang.getValue()) {
    case cir::LangAddressSpace::OffloadGlobal:
      return 1;
    case cir::LangAddressSpace::OffloadLocal:
      return 3;
    case cir::LangAddressSpace::OffloadConstant:
      return 4;
    case cir::LangAddressSpace::OffloadPrivate:
      return 5;
    default:
      return std::nullopt;
    }
  }
  if (auto tgt = dyn_cast_or_null<cir::TargetAddressSpaceAttr>(attr)) {
    unsigned v = tgt.getValue();
    if (v == 1 || v == 3 || v == 4 || v == 5)
      return v;
  }
  return std::nullopt;
}

std::string addrSpaceTag(mlir::ptr::MemorySpaceAttrInterface attr) {
  if (auto lang = dyn_cast<cir::LangAddressSpaceAttr>(attr)) {
    switch (lang.getValue()) {
    case cir::LangAddressSpace::OffloadGlobal:
      return "g";
    case cir::LangAddressSpace::OffloadLocal:
      return "s";
    case cir::LangAddressSpace::OffloadConstant:
      return "c";
    case cir::LangAddressSpace::OffloadPrivate:
      return "p";
    default:
      return "l";
    }
  }
  if (auto tgt = dyn_cast<cir::TargetAddressSpaceAttr>(attr))
    return "t" + std::to_string(tgt.getValue());
  return "as";
}

bool isGuaranteedNonNull(Value v, cir::FuncOp fn, SymbolTable &symbols,
                         unsigned depth = 0) {
  if (depth > 16 || !v)
    return false;
  if (depth == 0) {
    if (fn->hasAttr("null_pointer_is_valid") ||
        (fn.getExtraAttrs() &&
         fn.getExtraAttrs()->getElements().get("null-pointer-is-valid")))
      return false;
  }
  if (isa_and_nonnull<cir::AllocaOp>(v.getDefiningOp()))
    return true;
  if (auto gg = v.getDefiningOp<cir::GetGlobalOp>()) {
    auto g = symbols.lookup<cir::GlobalOp>(gg.getName());
    return g && g.getLinkage() != cir::GlobalLinkageKind::ExternalWeakLinkage;
  }
  if (auto castOp = v.getDefiningOp<cir::CastOp>()) {
    auto k = castOp.getKind();
    if (k == cir::CastKind::address_space || k == cir::CastKind::bitcast ||
        k == cir::CastKind::array_to_ptrdecay)
      return isGuaranteedNonNull(castOp.getSrc(), fn, symbols, depth + 1);
    return false;
  }
  if (auto stride = v.getDefiningOp<cir::PtrStrideOp>()) {
    if (!cir::bitEnumContainsAll(stride.getNoWrapFlags(),
                                 cir::GEPNoWrapFlags::inbounds))
      return false;
    return isGuaranteedNonNull(stride.getBase(), fn, symbols, depth + 1);
  }
  if (auto elem = v.getDefiningOp<cir::GetElementOp>()) {
    auto arrPt = dyn_cast<cir::PointerType>(elem.getBase().getType());
    auto arrTy = arrPt ? dyn_cast<cir::ArrayType>(arrPt.getPointee()) : nullptr;
    auto idxC = elem.getIndex().getDefiningOp<cir::ConstantOp>();
    auto idxAttr = idxC ? dyn_cast<cir::IntAttr>(idxC.getValue()) : nullptr;
    if (!arrTy || !idxAttr)
      return false;
    llvm::APSInt idxVal(idxAttr.getValue(), idxAttr.getType().isUnsigned());
    if (idxVal.isNegative() || idxVal.getZExtValue() >= arrTy.getSize())
      return false;
    return isGuaranteedNonNull(elem.getBase(), fn, symbols, depth + 1);
  }
  if (auto mem = v.getDefiningOp<cir::GetMemberOp>())
    return isGuaranteedNonNull(mem.getAddr(), fn, symbols, depth + 1);
  if (auto base = v.getDefiningOp<cir::BaseClassAddrOp>())
    return base.getAssumeNotNull() ||
           isGuaranteedNonNull(base.getDerivedAddr(), fn, symbols, depth + 1);
  if (auto derived = v.getDefiningOp<cir::DerivedClassAddrOp>())
    return derived.getAssumeNotNull() ||
           isGuaranteedNonNull(derived.getBaseAddr(), fn, symbols, depth + 1);
  if (auto sel = v.getDefiningOp<cir::SelectOp>())
    return isGuaranteedNonNull(sel.getTrueValue(), fn, symbols, depth + 1) &&
           isGuaranteedNonNull(sel.getFalseValue(), fn, symbols, depth + 1);
  if (auto tern = v.getDefiningOp<cir::TernaryOp>();
      tern && tern.getNumResults() == 1 && tern.getTrueRegion().hasOneBlock() &&
      tern.getFalseRegion().hasOneBlock()) {
    auto ty = dyn_cast<cir::YieldOp>(
        tern.getTrueRegion().front().getTerminator()); // debug-ops: terminator
    auto fy = dyn_cast<cir::YieldOp>(
        tern.getFalseRegion().front().getTerminator()); // debug-ops: terminator
    if (ty && fy && ty.getNumOperands() == 1 && fy.getNumOperands() == 1)
      return isGuaranteedNonNull(ty.getOperand(0), fn, symbols, depth + 1) &&
             isGuaranteedNonNull(fy.getOperand(0), fn, symbols, depth + 1);
  }
  return false;
}

/// True when `ty` is complete (for records) and has a fixed positive
/// `DataLayout` byte size (> 0), refusing incomplete records, void,
/// zero-length/flexible arrays, and empty size-0 structs.
bool hasPositiveStaticSize(Type ty, const DataLayout &dl) {
  if (!ty || isa<cir::VoidType>(ty))
    return false;
  if (auto arrTy = dyn_cast<cir::ArrayType>(ty))
    return arrTy.getSize() > 0 &&
           hasPositiveStaticSize(arrTy.getElementType(), dl);
  if (auto recTy = dyn_cast<cir::RecordType>(ty)) {
    if (!recTy.isComplete())
      return false;
    return dl.getTypeSize(recTy).getFixedValue() > 0;
  }
  return dl.getTypeSize(ty).getFixedValue() > 0;
}

/// True when `v` provably points STRICTLY INSIDE an allocated object (never
/// one-past-the-end), so its `cvta` lies strictly within its PTX state-space
/// window `[window_base, window_base + window_size)`. Refuses non-zero
/// `cir.ptr_stride`, dynamic-size `cir.alloca` (VLAs), incomplete/size-0
/// allocas or globals, and size-0 / flexible-array `get_member` results.
bool isStrictlyInBoundsObject(Value v, cir::FuncOp fn, SymbolTable &symbols,
                              const DataLayout &dl, unsigned depth = 0) {
  if (depth > 16 || !v)
    return false;
  if (depth == 0) {
    if (fn->hasAttr("null_pointer_is_valid") ||
        (fn.getExtraAttrs() &&
         fn.getExtraAttrs()->getElements().get("null-pointer-is-valid")))
      return false;
  }
  if (auto alloca = v.getDefiningOp<cir::AllocaOp>()) {
    if (alloca.getDynAllocSize())
      return false;
    return hasPositiveStaticSize(alloca.getAllocaType(), dl);
  }
  if (auto gg = v.getDefiningOp<cir::GetGlobalOp>()) {
    auto g = symbols.lookup<cir::GlobalOp>(gg.getName());
    if (!g || g.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage)
      return false;
    return hasPositiveStaticSize(g.getSymType(), dl);
  }
  if (auto castOp = v.getDefiningOp<cir::CastOp>()) {
    auto k = castOp.getKind();
    if (k == cir::CastKind::address_space || k == cir::CastKind::bitcast)
      return isStrictlyInBoundsObject(castOp.getSrc(), fn, symbols, dl,
                                      depth + 1);
    if (k == cir::CastKind::array_to_ptrdecay) {
      auto arrPt = dyn_cast<cir::PointerType>(castOp.getSrc().getType());
      auto arrTy =
          arrPt ? dyn_cast<cir::ArrayType>(arrPt.getPointee()) : nullptr;
      if (!arrTy || !hasPositiveStaticSize(arrTy, dl))
        return false;
      return isStrictlyInBoundsObject(castOp.getSrc(), fn, symbols, dl,
                                      depth + 1);
    }
    return false;
  }
  if (auto stride = v.getDefiningOp<cir::PtrStrideOp>()) {
    auto idxC = stride.getStride().getDefiningOp<cir::ConstantOp>();
    auto idxAttr = idxC ? dyn_cast<cir::IntAttr>(idxC.getValue()) : nullptr;
    if (!idxAttr || !idxAttr.getValue().isZero())
      return false;
    return isStrictlyInBoundsObject(stride.getBase(), fn, symbols, dl,
                                    depth + 1);
  }
  if (auto elem = v.getDefiningOp<cir::GetElementOp>()) {
    auto arrPt = dyn_cast<cir::PointerType>(elem.getBase().getType());
    auto arrTy = arrPt ? dyn_cast<cir::ArrayType>(arrPt.getPointee()) : nullptr;
    auto idxC = elem.getIndex().getDefiningOp<cir::ConstantOp>();
    auto idxAttr = idxC ? dyn_cast<cir::IntAttr>(idxC.getValue()) : nullptr;
    if (!arrTy || !idxAttr || !hasPositiveStaticSize(arrTy, dl))
      return false;
    llvm::APSInt idxVal(idxAttr.getValue(), idxAttr.getType().isUnsigned());
    if (idxVal.isNegative() || idxVal.getZExtValue() >= arrTy.getSize())
      return false;
    return isStrictlyInBoundsObject(elem.getBase(), fn, symbols, dl, depth + 1);
  }
  if (auto mem = v.getDefiningOp<cir::GetMemberOp>()) {
    auto resPt = dyn_cast<cir::PointerType>(mem.getType());
    if (!resPt || !hasPositiveStaticSize(resPt.getPointee(), dl))
      return false;
    return isStrictlyInBoundsObject(mem.getAddr(), fn, symbols, dl, depth + 1);
  }
  if (auto base = v.getDefiningOp<cir::BaseClassAddrOp>()) {
    auto resPt = dyn_cast<cir::PointerType>(base.getType());
    if (!resPt || !hasPositiveStaticSize(resPt.getPointee(), dl))
      return false;
    return isStrictlyInBoundsObject(base.getDerivedAddr(), fn, symbols, dl,
                                    depth + 1);
  }
  if (auto derived = v.getDefiningOp<cir::DerivedClassAddrOp>()) {
    auto resPt = dyn_cast<cir::PointerType>(derived.getType());
    if (!resPt || !hasPositiveStaticSize(resPt.getPointee(), dl))
      return false;
    return isStrictlyInBoundsObject(derived.getBaseAddr(), fn, symbols, dl,
                                    depth + 1);
  }
  if (auto sel = v.getDefiningOp<cir::SelectOp>())
    return isStrictlyInBoundsObject(sel.getTrueValue(), fn, symbols, dl,
                                    depth + 1) &&
           isStrictlyInBoundsObject(sel.getFalseValue(), fn, symbols, dl,
                                    depth + 1);
  if (auto tern = v.getDefiningOp<cir::TernaryOp>();
      tern && tern.getNumResults() == 1 && tern.getTrueRegion().hasOneBlock() &&
      tern.getFalseRegion().hasOneBlock()) {
    auto ty = dyn_cast<cir::YieldOp>(
        tern.getTrueRegion().front().getTerminator()); // debug-ops: terminator
    auto fy = dyn_cast<cir::YieldOp>(
        tern.getFalseRegion().front().getTerminator()); // debug-ops: terminator
    if (ty && fy && ty.getNumOperands() == 1 && fy.getNumOperands() == 1)
      return isStrictlyInBoundsObject(ty.getOperand(0), fn, symbols, dl,
                                      depth + 1) &&
             isStrictlyInBoundsObject(fy.getOperand(0), fn, symbols, dl,
                                      depth + 1);
  }
  return false;
}

/// True when `slot` is a local generic-pointer alloca whose only uses are
/// non-volatile, non-atomic loads/stores and lifetime/debug annotations.
bool isPrivateGenericPtrSlot(cir::AllocaOp slot) {
  if (!isGenericPtrType(slot.getAllocaType()))
    return false;
  bool hasStore = false;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto load = dyn_cast<cir::LoadOp>(u)) {
      if (load.getIsVolatile() || load.getMemOrder())
        return false;
      continue;
    }
    if (auto store = dyn_cast<cir::StoreOp>(u)) {
      if (store.getAddr() != slot.getResult() ||
          store.getValue() == slot.getResult() || store.getIsVolatile() ||
          store.getMemOrder())
        return false;
      hasStore = true;
      continue;
    }
    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    return false;
  }
  return hasStore;
}

Attribute getExtra(cir::FuncOp fn, StringRef name) {
  if (auto extra = fn.getExtraAttrs())
    return extra->getElements().get(name);
  return nullptr;
}

bool isSpecializableCallee(cir::FuncOp fn) {
  if (fn.isDeclaration() || fn.getAliasee() || fn->hasAttr("cir.ifunc"))
    return false;
  if (fn.getOptNone() || fn.getCoroutine() || getExtra(fn, "naked"))
    return false;
  if (fn.getFunctionType().isVarArg())
    return false;
  if (fn.getCallingConv() == cir::CallingConv::SpirKernel ||
      fn.getCallingConv() == cir::CallingConv::PTXKernel)
    return false;
  for (StringRef s : {"sanitize_address", "sanitize_hwaddress",
                      "sanitize_memory", "sanitize_thread", "sanitize_memtag",
                      "sanitize_type", "sanitize_numerical_stability",
                      "sanitize_realtime", "sanitize_alloc_token"})
    if (getExtra(fn, s))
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

struct MatchMemoEntry {
  bool definite = false;
  bool result = false;
  // Valid when `!definite`: smallest depth at which this `(Value, targetAS)`
  // hit `kMaxDepth` without hitting an active `visiting` cycle. A later query
  // at `depth >= minCutDepth` can reuse `false` in O(1), while a shallower
  // query (`depth < minCutDepth`) re-explores with more budget and can upgrade
  // the entry to `definite = true`.
  unsigned minCutDepth = 0;
};

/// True when `v` is already in `targetAS` or can resolve to `targetAS` given
/// the call site's candidate parameter address-space map `candParamAS`.
/// Memoized per `(Value, targetAS)` across the call site with a depth cap of
/// 16 so deep diamond `select`/`ternary` DAGs stay O(N) while depth-cap or
/// cycle cutoffs never poison shallower queries.
bool valueCanMatchAS(
    Value v, mlir::ptr::MemorySpaceAttrInterface targetAS, Block &entry,
    const DenseMap<unsigned, mlir::ptr::MemorySpaceAttrInterface> &candParamAS,
    bool isNVPTX, DenseSet<Value> &visiting,
    DenseMap<std::pair<Value, Attribute>, MatchMemoEntry> &memo,
    bool &hitDepthCap, bool &hitCycle, unsigned depth = 0) {
  constexpr unsigned kMaxDepth = 16;
  if (!v)
    return false;
  if (mlir::ptr::MemorySpaceAttrInterface curAS =
          specificAddrSpaceOf(v.getType(), isNVPTX))
    return curAS == targetAS;
  if (auto ba = dyn_cast<BlockArgument>(v)) {
    if (ba.getOwner() == &entry) {
      auto it = candParamAS.find(ba.getArgNumber());
      return it != candParamAS.end() && it->second == targetAS;
    }
    return false;
  }
  auto memoKey = std::make_pair(v, Attribute(targetAS));
  if (auto it = memo.find(memoKey); it != memo.end()) {
    MatchMemoEntry cached = it->second;
    if (cached.definite)
      return cached.result;
    if (depth >= cached.minCutDepth) {
      hitDepthCap = true;
      return false;
    }
  }
  if (depth >= kMaxDepth) {
    hitDepthCap = true;
    return false;
  }
  if (!visiting.insert(v).second) {
    hitCycle = true;
    return false;
  }
  auto guard = llvm::make_scope_exit([&] { visiting.erase(v); });
  bool subDepthCap = false;
  bool subCycle = false;
  auto record = [&](bool res) {
    if (res) {
      MatchMemoEntry e{/*definite=*/true, /*result=*/true, 0};
      memo.erase(memoKey);
      memo.try_emplace(memoKey, e);
      return true;
    }
    if (subCycle) {
      hitCycle = true;
      if (subDepthCap)
        hitDepthCap = true;
      // Never record a cycle-dependent `false`, since a different call stack
      // without the active cycle ancestor may succeed.
      return false;
    }
    if (subDepthCap) {
      hitDepthCap = true;
      unsigned bestCut = depth;
      if (auto it = memo.find(memoKey);
          it != memo.end() && !it->second.definite)
        bestCut = std::min(bestCut, it->second.minCutDepth);
      MatchMemoEntry e{/*definite=*/false, /*result=*/false, bestCut};
      memo.erase(memoKey);
      memo.try_emplace(memoKey, e);
      return false;
    }
    MatchMemoEntry e{/*definite=*/true, /*result=*/false, 0};
    memo.erase(memoKey);
    memo.try_emplace(memoKey, e);
    return false;
  };
  auto recurse = [&](Value next) {
    return valueCanMatchAS(next, targetAS, entry, candParamAS, isNVPTX,
                           visiting, memo, subDepthCap, subCycle, depth + 1);
  };
  Operation *def = v.getDefiningOp();
  if (!def)
    return record(false);
  if (auto castOp = dyn_cast<cir::CastOp>(def)) {
    auto k = castOp.getKind();
    if (k == cir::CastKind::address_space || k == cir::CastKind::bitcast ||
        k == cir::CastKind::array_to_ptrdecay)
      return record(recurse(castOp.getSrc()));
    return record(false);
  }
  if (auto stride = dyn_cast<cir::PtrStrideOp>(def))
    return record(recurse(stride.getBase()));
  if (auto elem = dyn_cast<cir::GetElementOp>(def))
    return record(recurse(elem.getBase()));
  if (auto mem = dyn_cast<cir::GetMemberOp>(def))
    return record(recurse(mem.getAddr()));
  if (auto base = dyn_cast<cir::BaseClassAddrOp>(def))
    return record(recurse(base.getDerivedAddr()));
  if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(def))
    return record(recurse(derived.getBaseAddr()));
  if (auto ld = dyn_cast<cir::LoadOp>(def)) {
    auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot || !isPrivateGenericPtrSlot(slot))
      return record(false);
    bool hasStore = false;
    for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
      if (auto st = dyn_cast<cir::StoreOp>(u)) {
        hasStore = true;
        if (!recurse(st.getValue()))
          return record(false);
      }
    }
    return record(hasStore);
  }
  if (auto sel = dyn_cast<cir::SelectOp>(def))
    return record(recurse(sel.getTrueValue()) && recurse(sel.getFalseValue()));
  if (auto tern = dyn_cast<cir::TernaryOp>(def)) {
    if (tern.getNumResults() != 1 || !tern.getTrueRegion().hasOneBlock() ||
        !tern.getFalseRegion().hasOneBlock())
      return record(false);
    auto ty = dyn_cast<cir::YieldOp>(
        tern.getTrueRegion().front().getTerminator()); // debug-ops: terminator
    auto fy = dyn_cast<cir::YieldOp>(
        tern.getFalseRegion().front().getTerminator()); // debug-ops: terminator
    if (!ty || !fy || ty.getNumOperands() != 1 || fy.getNumOperands() != 1)
      return record(false);
    return record(recurse(ty.getOperand(0)) && recurse(fy.getOperand(0)));
  }
  return record(false);
}

/// True when `arg` reaches at least one memory op, `ptr_diff`, or
/// `nvvm.isspacep.*` that can genuinely benefit from specializing `arg` to
/// `targetAS` (direct-call-only forwarding or joins with a generic-only sibling
/// arm never benefit from cloning on their own).
bool paramHasAddressSpaceUse(
    BlockArgument arg, mlir::ptr::MemorySpaceAttrInterface targetAS,
    Block &entry,
    const DenseMap<unsigned, mlir::ptr::MemorySpaceAttrInterface> &candParamAS,
    bool isNVPTX,
    DenseMap<std::pair<Value, Attribute>, MatchMemoEntry> &matchMemo) {
  auto bothMatch = [&](Value a, Value b) -> bool {
    DenseSet<Value> visA, visB;
    bool cutA = false, cycA = false, cutB = false, cycB = false;
    return valueCanMatchAS(a, targetAS, entry, candParamAS, isNVPTX, visA,
                           matchMemo, cutA, cycA) &&
           valueCanMatchAS(b, targetAS, entry, candParamAS, isNVPTX, visB,
                           matchMemo, cutB, cycB);
  };
  SmallVector<Value, 16> worklist{arg};
  DenseSet<Value> visited;
  while (!worklist.empty()) {
    Value cur = worklist.pop_back_val();
    if (!visited.insert(cur).second)
      continue;
    for (Operation *u : cir::nonDebugUsers(cur)) {
      if (isa<cir::LoadOp, cir::AtomicFetchOp, cir::AtomicXchgOp,
              cir::AtomicCmpXchgOp>(u))
        return true;
      if (auto cp = dyn_cast<cir::CopyOp>(u)) {
        if (bothMatch(cp.getSrc(), cp.getDst()))
          return true;
        continue;
      }
      if (auto pd = dyn_cast<cir::PtrDiffOp>(u)) {
        if (bothMatch(pd.getLhs(), pd.getRhs()))
          return true;
        continue;
      }
      if (auto y = dyn_cast<cir::YieldOp>(u); y && y.getNumOperands() == 1) {
        if (auto tern = dyn_cast_or_null<cir::TernaryOp>(y->getParentOp());
            tern && tern.getNumResults() == 1 &&
            isa<cir::PointerType>(tern.getType(0)) &&
            tern.getTrueRegion().hasOneBlock() &&
            tern.getFalseRegion().hasOneBlock()) {
          auto ty = dyn_cast<cir::YieldOp>(
              tern.getTrueRegion()
                  .front()
                  .getTerminator()); // debug-ops: terminator
          auto fy = dyn_cast<cir::YieldOp>(
              tern.getFalseRegion()
                  .front()
                  .getTerminator()); // debug-ops: terminator
          if (ty && fy && ty.getNumOperands() == 1 &&
              fy.getNumOperands() == 1 &&
              bothMatch(ty.getOperand(0), fy.getOperand(0)))
            worklist.push_back(tern.getResult());
        }
        continue;
      }
      if (auto sel = dyn_cast<cir::SelectOp>(u)) {
        if (isa<cir::PointerType>(sel.getType()) &&
            bothMatch(sel.getTrueValue(), sel.getFalseValue()))
          worklist.push_back(sel.getResult());
        continue;
      }
      if (auto st = dyn_cast<cir::StoreOp>(u)) {
        if (st.getAddr() == cur)
          return true;
        // Storing into a private local pointer slot flows into loads of that
        // slot.
        if (auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && isPrivateGenericPtrSlot(slot)) {
          for (Operation *su : cir::nonDebugUsers(slot.getResult()))
            if (auto ld = dyn_cast<cir::LoadOp>(su))
              worklist.push_back(ld.getResult());
        }
        continue;
      }
      if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(u)) {
        if (nvvmIsSpacePBucket(intr.getIntrinsicName()))
          return true;
      }
      if (isa<cir::PtrStrideOp, cir::GetElementOp, cir::GetMemberOp,
              cir::BaseClassAddrOp, cir::DerivedClassAddrOp>(u)) {
        for (Value res : u->getResults())
          if (isa<cir::PointerType>(res.getType()))
            worklist.push_back(res);
      } else if (auto cast = dyn_cast<cir::CastOp>(u)) {
        auto k = cast.getKind();
        if (k == cir::CastKind::bitcast || k == cir::CastKind::address_space ||
            k == cir::CastKind::array_to_ptrdecay)
          worklist.push_back(cast.getResult());
      }
    }
  }
  return false;
}

class InferAddressSpacesPass
    : public impl::InferAddressSpacesBase<InferAddressSpacesPass> {
public:
  using impl::InferAddressSpacesBase<
      InferAddressSpacesPass>::InferAddressSpacesBase;

  void runOnOperation() override {
    ModuleOp module = getOperation();
    bool isNVPTX = false;
    if (auto tripleAttr = module->getAttrOfType<StringAttr>(
            cir::CIRDialect::getTripleAttrName()))
      isNVPTX = llvm::Triple(tripleAttr.getValue()).isNVPTX();

    // Phase 1: intra-procedural address-space inference on every definition.
    SymbolTable symbols(module);
    SmallVector<cir::FuncOp> funcs;
    for (cir::FuncOp fn : module.getOps<cir::FuncOp>())
      if (!fn.isDeclaration() && !fn.getOptNone())
        funcs.push_back(fn);
    for (cir::FuncOp fn : funcs)
      inferInFunction(fn, isNVPTX, symbols);

    // Phase 2: interprocedural specialization of locally-bound helpers whose
    // direct call sites pass specific-AS pointers.
    if (specializeCalls)
      specializeCallSites(module, isNVPTX, symbols);
  }

private:
  void inferInFunction(cir::FuncOp fn, bool isNVPTX, SymbolTable &symbols);
  void specializeCallSites(ModuleOp module, bool isNVPTX, SymbolTable &symbols);
};

void InferAddressSpacesPass::inferInFunction(cir::FuncOp fn, bool isNVPTX,
                                             SymbolTable &symbols) {
  SmallVector<cir::AllocaOp> privateSlotOrder;
  DenseSet<Operation *> privateSlots;
  fn.getBody().walk([&](cir::AllocaOp alloca) {
    if (isPrivateGenericPtrSlot(alloca)) {
      privateSlotOrder.push_back(alloca);
      privateSlots.insert(alloca);
    }
  });

  // Fixed-point forward dataflow over generic pointer SSA values and tracked
  // private pointer slots.
  DenseMap<Value, ASFact> valFacts;
  DenseMap<Operation *, ASFact> slotFacts;

  auto factOf = [&](Value v) -> ASFact {
    if (!v || !isa<cir::PointerType>(v.getType()))
      return ASFact::generic();
    if (!isGenericPtrType(v.getType())) {
      if (mlir::ptr::MemorySpaceAttrInterface spec =
              specificAddrSpaceOf(v.getType(), isNVPTX))
        return ASFact::specific(spec);
      // Any non-generic, non-rewritable pointer AS (e.g. NVPTX p6) is Top
      // (Generic), never Bottom.
      return ASFact::generic();
    }
    auto it = valFacts.find(v);
    return it == valFacts.end() ? ASFact::bottom() : it->second;
  };

  auto updateVal = [&](Value v, ASFact f) -> bool {
    if (!isGenericPtrType(v.getType()))
      return false;
    auto it = valFacts.find(v);
    if (it != valFacts.end() && it->second == f)
      return false;
    valFacts[v] = f;
    return true;
  };

  // Seed generic pointer block arguments as Generic whenever the block is a
  // region entry, has no predecessors, or has any predecessor terminator other
  // than `cir.br` / `cir.brcond` / `cir.switch_flat` (so unknown incoming
  // edges can never stay Bottom and join optimistically to Specific).
  fn.getBody().walk([&](Block *b) {
    bool allStandardPreds = !b->hasNoPredecessors();
    if (allStandardPreds) {
      for (Block *pred : b->getPredecessors()) {
        Operation *term = pred->getTerminator(); // debug-ops: terminator
        if (!isa_and_nonnull<cir::BrOp, cir::BrCondOp, cir::SwitchFlatOp>(
                term)) {
          allStandardPreds = false;
          break;
        }
      }
    }
    if (!allStandardPreds) {
      for (BlockArgument arg : b->getArguments())
        if (isGenericPtrType(arg.getType()))
          valFacts[arg] = ASFact::generic();
    }
  });

  // Compute incoming block-argument facts for flat-CFG branches (cir.br /
  // cir.brcond / cir.switch_flat).
  auto updateBlockArgs = [&]() -> bool {
    bool changed = false;
    fn.getBody().walk([&](Operation *op) {
      auto feedSucc = [&](Block *succ, ValueRange operands) {
        if (!succ || succ->getNumArguments() != operands.size())
          return;
        for (auto [arg, opr] : llvm::zip(succ->getArguments(), operands)) {
          if (!isGenericPtrType(arg.getType()))
            continue;
          ASFact cur = factOf(arg);
          ASFact next = joinFacts(cur, factOf(opr));
          if (next != cur) {
            valFacts[arg] = next;
            changed = true;
          }
        }
      };
      if (auto br = dyn_cast<cir::BrOp>(op)) {
        feedSucc(br.getDest(), br.getDestOperands());
      } else if (auto br = dyn_cast<cir::BrCondOp>(op)) {
        feedSucc(br.getDestTrue(), br.getDestOperandsTrue());
        feedSucc(br.getDestFalse(), br.getDestOperandsFalse());
      } else if (auto sw = dyn_cast<cir::SwitchFlatOp>(op)) {
        feedSucc(sw.getDefaultDestination(), sw.getDefaultOperands());
        for (unsigned i = 0, e = sw.getCaseDestinations().size(); i < e; ++i)
          feedSucc(sw.getCaseDestinations()[i], sw.getCaseOperands()[i]);
      }
    });
    return changed;
  };

  bool changed = true;
  unsigned iter = 0;
  while (changed && iter++ < maxIterations) {
    changed = false;
    changed |= updateBlockArgs();
    fn.getBody().walk([&](Operation *op) {
      if (auto store = dyn_cast<cir::StoreOp>(op)) {
        Operation *slot = store.getAddr().getDefiningOp();
        if (slot && privateSlots.contains(slot)) {
          ASFact cur = slotFacts.lookup(slot);
          ASFact next = joinFacts(cur, factOf(store.getValue()));
          if (next != cur) {
            slotFacts[slot] = next;
            changed = true;
          }
        }
        return;
      }
      if (auto load = dyn_cast<cir::LoadOp>(op)) {
        if (!isGenericPtrType(load.getType()))
          return;
        Operation *slot = load.getAddr().getDefiningOp();
        if (slot && privateSlots.contains(slot))
          changed |= updateVal(load.getResult(), slotFacts.lookup(slot));
        else
          changed |= updateVal(load.getResult(), ASFact::generic());
        return;
      }
      if (auto cast = dyn_cast<cir::CastOp>(op)) {
        if (!isGenericPtrType(cast.getType()))
          return;
        auto k = cast.getKind();
        if (k == cir::CastKind::address_space || k == cir::CastKind::bitcast ||
            k == cir::CastKind::array_to_ptrdecay) {
          changed |= updateVal(cast.getResult(), factOf(cast.getSrc()));
        } else {
          changed |= updateVal(cast.getResult(), ASFact::generic());
        }
        return;
      }
      if (auto stride = dyn_cast<cir::PtrStrideOp>(op)) {
        changed |= updateVal(stride.getResult(), factOf(stride.getBase()));
        return;
      }
      if (auto elem = dyn_cast<cir::GetElementOp>(op)) {
        changed |= updateVal(elem.getResult(), factOf(elem.getBase()));
        return;
      }
      if (auto mem = dyn_cast<cir::GetMemberOp>(op)) {
        changed |= updateVal(mem.getResult(), factOf(mem.getAddr()));
        return;
      }
      if (auto base = dyn_cast<cir::BaseClassAddrOp>(op)) {
        changed |= updateVal(base.getResult(), factOf(base.getDerivedAddr()));
        return;
      }
      if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(op)) {
        changed |=
            updateVal(derived.getResult(), factOf(derived.getBaseAddr()));
        return;
      }
      if (auto sel = dyn_cast<cir::SelectOp>(op)) {
        if (isGenericPtrType(sel.getType()))
          changed |= updateVal(sel.getResult(),
                               joinFacts(factOf(sel.getTrueValue()),
                                         factOf(sel.getFalseValue())));
        return;
      }
      if (auto tern = dyn_cast<cir::TernaryOp>(op)) {
        if (tern.getNumResults() == 1 && isGenericPtrType(tern.getType(0))) {
          ASFact f = ASFact::bottom();
          for (Region *r : {&tern.getTrueRegion(), &tern.getFalseRegion()}) {
            if (!r->empty()) {
              if (auto y = dyn_cast<cir::YieldOp>(r->back().getTerminator());
                  y && y.getNumOperands() == 1)
                f = joinFacts(f, factOf(y.getOperand(0)));
              else
                f = ASFact::generic();
            }
          }
          changed |= updateVal(tern.getResult(), f);
        }
        return;
      }
      // Any other op producing a generic pointer (calls, unknown ops, etc.):
      for (Value res : op->getResults())
        if (isGenericPtrType(res.getType()))
          changed |= updateVal(res, ASFact::generic());
    });
  }

  // If the dataflow failed to converge within `maxIterations`, bail out
  // conservatively so optimistic non-converged Specific facts are never
  // rewritten.
  if (changed)
    return;

  // Only proceed with rewrites if at least one generic value or slot resolved
  // to a specific address space.
  bool anySpecific = llvm::any_of(
      valFacts, [](const auto &kv) { return kv.second.isSpecific(); });
  if (!anySpecific)
    return;

  // Step 1a: Compute the maximal deterministic set of private pointer slots
  // whose every stored value can be materialized cleanly (side-effect-free
  // fixpoint). Because rejected slots are pruned BEFORE any `newSlot` or
  // `newLd` is created, no rollback or erase-with-live-uses can ever occur.
  DenseSet<Operation *> acceptedSlots;
  for (cir::AllocaOp slot : privateSlotOrder)
    if (slotFacts.lookup(slot).isSpecific())
      acceptedSlots.insert(slot);

  DenseMap<std::pair<Value, Attribute>, bool> canMatMemo;
  auto canMaterialize = [&](auto &&self, Value v,
                            mlir::ptr::MemorySpaceAttrInterface targetAS,
                            DenseSet<Value> &visiting) -> bool {
    if (!v)
      return false;
    if (mlir::ptr::MemorySpaceAttrInterface curAS =
            specificAddrSpaceOf(v.getType(), isNVPTX))
      return curAS == targetAS;
    auto memoKey = std::make_pair(v, Attribute(targetAS));
    if (auto it = canMatMemo.find(memoKey); it != canMatMemo.end())
      return it->second;
    if (!visiting.insert(v).second)
      return false;
    auto guard = llvm::make_scope_exit([&] { visiting.erase(v); });
    auto memo = [&](bool res) {
      canMatMemo[memoKey] = res;
      return res;
    };
    if (!isa<cir::PointerType>(v.getType()))
      return memo(false);
    Operation *def = v.getDefiningOp();
    if (!def)
      return memo(false);
    if (auto ld = dyn_cast<cir::LoadOp>(def)) {
      Operation *slot = ld.getAddr().getDefiningOp();
      if (!slot || !acceptedSlots.contains(slot))
        return memo(false);
      ASFact sf = slotFacts.lookup(slot);
      return memo(sf.isSpecific() && sf.as == targetAS);
    }
    if (auto castOp = dyn_cast<cir::CastOp>(def)) {
      auto k = castOp.getKind();
      if (k == cir::CastKind::address_space)
        return memo(specificAddrSpaceOf(castOp.getSrc().getType(), isNVPTX) ==
                    targetAS);
      if (k == cir::CastKind::bitcast || k == cir::CastKind::array_to_ptrdecay)
        return memo(self(self, castOp.getSrc(), targetAS, visiting));
      return memo(false);
    }
    if (auto stride = dyn_cast<cir::PtrStrideOp>(def))
      return memo(self(self, stride.getBase(), targetAS, visiting));
    if (auto elem = dyn_cast<cir::GetElementOp>(def))
      return memo(self(self, elem.getBase(), targetAS, visiting));
    if (auto mem = dyn_cast<cir::GetMemberOp>(def))
      return memo(self(self, mem.getAddr(), targetAS, visiting));
    if (auto base = dyn_cast<cir::BaseClassAddrOp>(def))
      return memo(self(self, base.getDerivedAddr(), targetAS, visiting));
    if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(def))
      return memo(self(self, derived.getBaseAddr(), targetAS, visiting));
    if (auto sel = dyn_cast<cir::SelectOp>(def))
      return memo(self(self, sel.getTrueValue(), targetAS, visiting) &&
                  self(self, sel.getFalseValue(), targetAS, visiting));
    if (auto tern = dyn_cast<cir::TernaryOp>(def)) {
      if (tern.getNumResults() != 1 || !tern.getTrueRegion().hasOneBlock() ||
          !tern.getFalseRegion().hasOneBlock())
        return memo(false);
      auto ty = dyn_cast<cir::YieldOp>(
          tern.getTrueRegion()
              .front()
              .getTerminator()); // debug-ops: region terminator only
      auto fy = dyn_cast<cir::YieldOp>(
          tern.getFalseRegion()
              .front()
              .getTerminator()); // debug-ops: region terminator only
      if (!ty || !fy || ty.getNumOperands() != 1 || fy.getNumOperands() != 1)
        return memo(false);
      return memo(self(self, ty.getOperand(0), targetAS, visiting) &&
                  self(self, fy.getOperand(0), targetAS, visiting));
    }
    return memo(false);
  };

  bool prunedSlot = true;
  while (prunedSlot) {
    prunedSlot = false;
    for (cir::AllocaOp slot : privateSlotOrder) {
      if (!acceptedSlots.contains(slot))
        continue;
      ASFact f = slotFacts.lookup(slot);
      bool allOk = true;
      for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
        auto st = dyn_cast<cir::StoreOp>(u);
        if (!st)
          continue;
        DenseSet<Value> visiting;
        if (!canMaterialize(canMaterialize, st.getValue(), f.as, visiting)) {
          allOk = false;
          break;
        }
      }
      if (!allOk) {
        acceptedSlots.erase(slot);
        canMatMemo.clear();
        prunedSlot = true;
      }
    }
  }

  OpBuilder builder(fn.getContext());
  DenseMap<Value, Value> materialized;

  // Step 1b: Upgrade accepted private pointer slots in deterministic IR order.
  // Creating upgraded slots and mapping old loads BEFORE rewriting stores
  // cleanly handles loop-carried pointer induction variables in slots.
  struct UpgradedSlot {
    cir::AllocaOp oldSlot;
    cir::AllocaOp newSlot;
    mlir::ptr::MemorySpaceAttrInterface as;
    SmallVector<cir::StoreOp> stores;
    SmallVector<std::pair<cir::LoadOp, cir::LoadOp>> loadPairs;
  };
  SmallVector<UpgradedSlot> upgradedSlots;
  for (cir::AllocaOp oldSlot : privateSlotOrder) {
    if (!acceptedSlots.contains(oldSlot))
      continue;
    ASFact f = slotFacts.lookup(oldSlot);
    auto oldPtrTy = cast<cir::PointerType>(oldSlot.getAllocaType());
    auto newElemTy = cir::PointerType::get(oldPtrTy.getPointee(), f.as);
    auto oldSlotPtrTy = cast<cir::PointerType>(oldSlot.getType());
    auto newSlotPtrTy =
        cir::PointerType::get(newElemTy, oldSlotPtrTy.getAddrSpace());
    builder.setInsertionPointAfter(oldSlot);
    auto newSlot = cir::AllocaOp::create(
        builder, oldSlot.getLoc(), newSlotPtrTy, newElemTy, oldSlot.getName(),
        oldSlot.getAlignmentAttr());
    if (oldSlot.getInit())
      newSlot.setInit(true);
    if (oldSlot.getConstant())
      newSlot.setConstant(true);

    UpgradedSlot entry{oldSlot, newSlot, f.as, {}, {}};
    SmallVector<cir::LoadOp> loads;
    for (Operation *u : cir::nonDebugUsers(oldSlot.getResult())) {
      if (auto ld = dyn_cast<cir::LoadOp>(u))
        loads.push_back(ld);
      else if (auto st = dyn_cast<cir::StoreOp>(u))
        entry.stores.push_back(st);
    }
    for (cir::LoadOp ld : loads) {
      builder.setInsertionPointAfter(ld);
      auto newLd = cir::LoadOp::create(builder, ld.getLoc(), newElemTy,
                                       newSlot.getResult());
      if (auto a = ld.getAlignmentAttr())
        newLd.setAlignmentAttr(a);
      materialized[ld.getResult()] = newLd.getResult();
      entry.loadPairs.emplace_back(ld, newLd);
    }
    upgradedSlots.push_back(std::move(entry));
  }

  // Recursive on-demand materializer for a generic value `v` proven
  // Specific(as).
  DenseSet<Value> inProgress;
  DenseSet<std::pair<Value, Attribute>> failedMaterialize;
  auto materialize =
      [&](auto &&self, Value v,
          mlir::ptr::MemorySpaceAttrInterface targetAS) -> Value {
    if (!v)
      return Value();
    if (mlir::ptr::MemorySpaceAttrInterface curAS =
            specificAddrSpaceOf(v.getType(), isNVPTX))
      return curAS == targetAS ? v : Value();
    if (auto it = materialized.find(v); it != materialized.end()) {
      if (specificAddrSpaceOf(it->second.getType(), isNVPTX) == targetAS)
        return it->second;
      return Value();
    }
    auto failKey = std::make_pair(v, Attribute(targetAS));
    if (failedMaterialize.contains(failKey))
      return Value();
    if (!inProgress.insert(v).second)
      return Value();
    auto guard = llvm::make_scope_exit([&] {
      inProgress.erase(v);
      if (!materialized.contains(v))
        failedMaterialize.insert(failKey);
    });

    auto pt = dyn_cast<cir::PointerType>(v.getType());
    if (!pt)
      return Value();
    auto specTy = cir::PointerType::get(pt.getPointee(), targetAS);

    Operation *def = v.getDefiningOp();
    if (!def)
      return Value();

    if (auto cast = dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() == cir::CastKind::address_space) {
        if (specificAddrSpaceOf(cast.getSrc().getType(), isNVPTX) == targetAS) {
          materialized[v] = cast.getSrc();
          return cast.getSrc();
        }
        return Value();
      }
      if (cast.getKind() == cir::CastKind::bitcast ||
          cast.getKind() == cir::CastKind::array_to_ptrdecay) {
        Value srcSpec = self(self, cast.getSrc(), targetAS);
        if (!srcSpec)
          return Value();
        builder.setInsertionPointAfter(cast);
        auto nc = cir::CastOp::create(builder, cast.getLoc(), specTy,
                                      cast.getKind(), srcSpec);
        materialized[v] = nc.getResult();
        return nc.getResult();
      }
      return Value();
    }
    if (auto stride = dyn_cast<cir::PtrStrideOp>(def)) {
      Value baseSpec = self(self, stride.getBase(), targetAS);
      if (!baseSpec)
        return Value();
      builder.setInsertionPointAfter(stride);
      auto ns = cast<cir::PtrStrideOp>(builder.clone(*stride));
      ns.getBaseMutable().set(baseSpec);
      ns.getResult().setType(specTy);
      materialized[v] = ns.getResult();
      return ns.getResult();
    }
    if (auto elem = dyn_cast<cir::GetElementOp>(def)) {
      Value baseSpec = self(self, elem.getBase(), targetAS);
      if (!baseSpec)
        return Value();
      builder.setInsertionPointAfter(elem);
      auto ne = cir::GetElementOp::create(builder, elem.getLoc(), specTy,
                                          baseSpec, elem.getIndex());
      materialized[v] = ne.getResult();
      return ne.getResult();
    }
    if (auto mem = dyn_cast<cir::GetMemberOp>(def)) {
      Value baseSpec = self(self, mem.getAddr(), targetAS);
      if (!baseSpec)
        return Value();
      builder.setInsertionPointAfter(mem);
      auto nm =
          cir::GetMemberOp::create(builder, mem.getLoc(), specTy, baseSpec,
                                   mem.getNameAttr(), mem.getIndexAttr());
      materialized[v] = nm.getResult();
      return nm.getResult();
    }
    if (auto base = dyn_cast<cir::BaseClassAddrOp>(def)) {
      Value derivedSpec = self(self, base.getDerivedAddr(), targetAS);
      if (!derivedSpec)
        return Value();
      builder.setInsertionPointAfter(base);
      auto nb = cast<cir::BaseClassAddrOp>(builder.clone(*base));
      nb.getDerivedAddrMutable().set(derivedSpec);
      nb.getResult().setType(specTy);
      materialized[v] = nb.getResult();
      return nb.getResult();
    }
    if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(def)) {
      Value baseSpec = self(self, derived.getBaseAddr(), targetAS);
      if (!baseSpec)
        return Value();
      builder.setInsertionPointAfter(derived);
      auto nd = cast<cir::DerivedClassAddrOp>(builder.clone(*derived));
      nd.getBaseAddrMutable().set(baseSpec);
      nd.getResult().setType(specTy);
      materialized[v] = nd.getResult();
      return nd.getResult();
    }
    if (auto sel = dyn_cast<cir::SelectOp>(def)) {
      Value tSpec = self(self, sel.getTrueValue(), targetAS);
      Value fSpec = self(self, sel.getFalseValue(), targetAS);
      if (!tSpec || !fSpec)
        return Value();
      builder.setInsertionPointAfter(sel);
      auto ns = cir::SelectOp::create(builder, sel.getLoc(), specTy,
                                      sel.getCondition(), tSpec, fSpec);
      materialized[v] = ns.getResult();
      return ns.getResult();
    }
    if (auto tern = dyn_cast<cir::TernaryOp>(def)) {
      if (tern.getNumResults() != 1 || !tern.getTrueRegion().hasOneBlock() ||
          !tern.getFalseRegion().hasOneBlock())
        return Value();
      auto ty = dyn_cast<cir::YieldOp>(
          tern.getTrueRegion()
              .front()
              .getTerminator()); // debug-ops: region terminator only
      auto fy = dyn_cast<cir::YieldOp>(
          tern.getFalseRegion()
              .front()
              .getTerminator()); // debug-ops: region terminator only
      if (!ty || !fy || ty.getNumOperands() != 1 || fy.getNumOperands() != 1)
        return Value();
      Value tSpec = self(self, ty.getOperand(0), targetAS);
      Value fSpec = self(self, fy.getOperand(0), targetAS);
      if (!tSpec || !fSpec || tSpec.getType() != specTy ||
          fSpec.getType() != specTy)
        return Value();
      // Upgrade the `cir.ternary` in place (never cloning side-effecting
      // regions!), bridging remaining generic uses via a single post-ternary
      // `cir.cast address_space` that Step 3b removes once unused.
      Type oldGenericTy = tern.getResult().getType();
      ASFact oldFact = valFacts.lookup(tern.getResult());
      ty->setOperand(0, tSpec);
      fy->setOperand(0, fSpec);
      tern.getResult().setType(specTy);
      builder.setInsertionPointAfter(tern);
      auto bridge =
          cir::CastOp::create(builder, tern.getLoc(), oldGenericTy,
                              cir::CastKind::address_space, tern.getResult());
      tern.getResult().replaceAllUsesExcept(bridge.getResult(), bridge);
      valFacts[bridge.getResult()] = oldFact;
      materialized[tern.getResult()] = tern.getResult();
      materialized[bridge.getResult()] = tern.getResult();
      return tern.getResult();
    }
    return Value();
  };

  // Complete upgraded slot store rewrites; every slot in `upgradedSlots` was
  // pre-verified by the `canMaterialize` fixpoint so every store succeeds.
  for (UpgradedSlot &us : upgradedSlots) {
    for (cir::StoreOp st : us.stores) {
      Value specVal = materialize(materialize, st.getValue(), us.as);
      assert(specVal && "pre-verified slot store failed to materialize");
      builder.setInsertionPointAfter(st);
      auto newSt = cast<cir::StoreOp>(builder.clone(*st));
      newSt.getValueMutable().set(specVal);
      newSt.getAddrMutable().set(us.newSlot.getResult());
    }
  }

  // Step 2: Rewrite memory ops, round-trip address_space casts, same-AS
  // pointer comparisons, and NVPTX `nvvm.isspacep.*` predicates.
  SmallVector<Operation *> toErase;
  fn.getBody().walk([&](Operation *op) {
    if (auto load = dyn_cast<cir::LoadOp>(op)) {
      Value addr = load.getAddr();
      if (!isGenericPtrType(addr.getType()))
        return;
      ASFact f = factOf(addr);
      if (!f.isSpecific())
        return;
      // Atomic (ordered) and volatile loads on NVPTX are only valid in global
      // or shared space (not private/local or constant; see NVPTX
      // `hasVolatileVariant`).
      if ((load.getMemOrder().has_value() || load.getIsVolatile()) &&
          !isAtomicEligibleAddrSpace(f.as, isNVPTX))
        return;
      if (Value spec = materialize(materialize, addr, f.as)) {
        load.getAddrMutable().set(spec);
        ++numMemOpsRewritten;
      }
      return;
    }
    if (auto store = dyn_cast<cir::StoreOp>(op)) {
      Value addr = store.getAddr();
      if (!isGenericPtrType(addr.getType()))
        return;
      ASFact f = factOf(addr);
      if (!f.isSpecific() || isReadOnlyAddrSpace(f.as, isNVPTX))
        return;
      if ((store.getMemOrder().has_value() || store.getIsVolatile()) &&
          !isAtomicEligibleAddrSpace(f.as, isNVPTX))
        return;
      if (Value spec = materialize(materialize, addr, f.as)) {
        store.getAddrMutable().set(spec);
        ++numMemOpsRewritten;
      }
      return;
    }
    if (auto copy = dyn_cast<cir::CopyOp>(op)) {
      Value src = copy.getSrc();
      Value dst = copy.getDst();
      if (!isGenericPtrType(src.getType()) || !isGenericPtrType(dst.getType()))
        return;
      ASFact sf = factOf(src);
      ASFact df = factOf(dst);
      if (!sf.isSpecific() || !df.isSpecific() || sf.as != df.as ||
          isReadOnlyAddrSpace(df.as, isNVPTX))
        return;
      if (copy.getIsVolatile() && !isAtomicEligibleAddrSpace(df.as, isNVPTX))
        return;
      Value sSpec = materialize(materialize, src, sf.as);
      Value dSpec = materialize(materialize, dst, df.as);
      if (sSpec && dSpec && sSpec.getType() == dSpec.getType()) {
        copy.getSrcMutable().set(sSpec);
        copy.getDstMutable().set(dSpec);
        ++numMemOpsRewritten;
      }
      return;
    }
    if (auto ax = dyn_cast<cir::AtomicXchgOp>(op)) {
      Value ptr = ax.getPtr();
      if (!isGenericPtrType(ptr.getType()))
        return;
      ASFact f = factOf(ptr);
      if (!f.isSpecific() || !isAtomicEligibleAddrSpace(f.as, isNVPTX))
        return;
      if (Value spec = materialize(materialize, ptr, f.as)) {
        ax.getPtrMutable().set(spec);
        ++numMemOpsRewritten;
      }
      return;
    }
    if (auto af = dyn_cast<cir::AtomicFetchOp>(op)) {
      Value ptr = af.getPtr();
      if (!isGenericPtrType(ptr.getType()))
        return;
      ASFact f = factOf(ptr);
      if (!f.isSpecific() || !isAtomicEligibleAddrSpace(f.as, isNVPTX))
        return;
      if (Value spec = materialize(materialize, ptr, f.as)) {
        af.getPtrMutable().set(spec);
        ++numMemOpsRewritten;
      }
      return;
    }
    if (auto acx = dyn_cast<cir::AtomicCmpXchgOp>(op)) {
      Value ptr = acx.getPtr();
      if (!isGenericPtrType(ptr.getType()))
        return;
      ASFact f = factOf(ptr);
      if (!f.isSpecific() || !isAtomicEligibleAddrSpace(f.as, isNVPTX))
        return;
      if (Value spec = materialize(materialize, ptr, f.as)) {
        acx.getPtrMutable().set(spec);
        ++numMemOpsRewritten;
      }
      return;
    }
    auto isNullPtrConst = [](Value v) -> bool {
      auto cst = v.getDefiningOp<cir::ConstantOp>();
      if (!cst)
        return false;
      auto pa = dyn_cast<cir::ConstPtrAttr>(cst.getValue());
      return pa && pa.isNullValue();
    };
    if (auto cast = dyn_cast<cir::CastOp>(op)) {
      if (isNVPTX && cast.getKind() == cir::CastKind::ptr_to_bool &&
          isGenericPtrType(cast.getSrc().getType()) &&
          isa<cir::BoolType>(cast.getType())) {
        ASFact f = factOf(cast.getSrc());
        if (!f.isSpecific())
          return;
        // Fold ONLY for proven allocated objects (`isGuaranteedNonNull`:
        // `alloca`, non-weak `get_global`, and inbounds sub-objects, disabled
        // under `null_pointer_is_valid`). Nullable pointers — including
        // `global(1)` — are NOT narrowed because PTX ISA 8.7 §9.7.9.20 (`cvta`)
        // does not specify how a null (0) specific-space pointer converts to
        // generic (`cvta.shared` of 0 yields the shared window base, not 0).
        if (isGuaranteedNonNull(cast.getSrc(), fn, symbols)) {
          builder.setInsertionPoint(cast);
          auto tCst = cir::ConstantOp::create(
              builder, cast.getLoc(),
              cir::BoolAttr::get(fn.getContext(), true));
          cast.replaceAllUsesWith(tCst.getResult());
          toErase.push_back(cast);
          ++numCastsFolded;
        }
        return;
      }
      if (cast.getKind() != cir::CastKind::address_space)
        return;
      mlir::ptr::MemorySpaceAttrInterface dstAS =
          specificAddrSpaceOf(cast.getType(), isNVPTX);
      if (!dstAS || !isGenericPtrType(cast.getSrc().getType()))
        return;
      ASFact f = factOf(cast.getSrc());
      if (!f.isSpecific() || f.as != dstAS)
        return;
      if (Value spec = materialize(materialize, cast.getSrc(), dstAS)) {
        if (spec.getType() == cast.getType()) {
          cast.replaceAllUsesWith(spec);
          toErase.push_back(cast);
          ++numCastsFolded;
        }
      }
      return;
    }
    if (auto cmp = dyn_cast<cir::CmpOp>(op)) {
      Value lhs = cmp.getLhs(), rhs = cmp.getRhs();
      if (!isGenericPtrType(lhs.getType()) || !isGenericPtrType(rhs.getType()))
        return;
      bool isEqNe = (cmp.getKind() == cir::CmpOpKind::eq ||
                     cmp.getKind() == cir::CmpOpKind::ne);
      ASFact lf = factOf(lhs), rf = factOf(rhs);
      if (isNVPTX && isEqNe && isa<cir::BoolType>(cmp.getType())) {
        // Case 1: Comparing a specific-AS pointer against `nullptr`.
        bool lNull = isNullPtrConst(lhs);
        bool rNull = isNullPtrConst(rhs);
        if (lNull != rNull) {
          Value ptr = lNull ? rhs : lhs;
          ASFact pf = lNull ? rf : lf;
          if (pf.isSpecific() && isGuaranteedNonNull(ptr, fn, symbols)) {
            bool folded = (cmp.getKind() == cir::CmpOpKind::ne);
            builder.setInsertionPoint(cmp);
            auto cst = cir::ConstantOp::create(
                builder, cmp.getLoc(),
                cir::BoolAttr::get(fn.getContext(), folded));
            cmp.replaceAllUsesWith(cst.getResult());
            toErase.push_back(cmp);
            ++numCastsFolded;
            return;
          }
        }
        // Case 2: Disjoint-window equality fold for TWO proven allocated
        // objects (`isGuaranteedNonNull(lhs) && isGuaranteedNonNull(rhs)`).
        // PTX ISA 8.7 §6.4.1.1 ("Generic Addressing"):
        //   "The state spaces `.const`, Kernel Function Parameters (`.param`),
        //   `.local` and `.shared` are modeled as windows within the generic
        //   address space. Each window is defined by a window base and a window
        //   size that is equal to the size of the corresponding state space. A
        //   generic address maps to `global` memory unless it falls within the
        //   window for `const`, `local`, or `shared` memory. The Kernel
        //   Function Parameters (`.param`) window is contained within the
        //   `.global` window."
        // PTX ISA 8.7 §9.7.9.20 (`cvta`):
        //   "For variables declared in `.const`, Kernel Function Parameters
        //   (`.param`), `.global`, `.local`, or `.shared` state space, the
        //   generic address of the variable may be taken using `cvta`."
        // Because BOTH operands are proven live allocated objects (never
        // arbitrary/out-of-window parameters or null pointers, whose `cvta`
        // conversion is unspecified or maps 0 to a window base) and `.param` is
        // excluded from `nvptxBucketOf` (`{global(1), shared(3), const(4),
        // local(5)}`), their generic addresses fall in pairwise-disjoint
        // windows and can never compare equal.
        if (isNVPTX && lf.isSpecific() && rf.isSpecific()) {
          auto lb = nvptxBucketOf(lf.as);
          auto rb = nvptxBucketOf(rf.as);
          DataLayout dl(fn->getParentOfType<ModuleOp>());
          if (lb && rb && *lb != *rb &&
              isStrictlyInBoundsObject(lhs, fn, symbols, dl) &&
              isStrictlyInBoundsObject(rhs, fn, symbols, dl)) {
            bool folded = (cmp.getKind() == cir::CmpOpKind::ne);
            builder.setInsertionPoint(cmp);
            auto cst = cir::ConstantOp::create(
                builder, cmp.getLoc(),
                cir::BoolAttr::get(fn.getContext(), folded));
            cmp.replaceAllUsesWith(cst.getResult());
            toErase.push_back(cmp);
            ++numCastsFolded;
            return;
          }
        }
      }
      if (!lf.isSpecific() || !rf.isSpecific() || lf.as != rf.as)
        return;
      Value lSpec = materialize(materialize, lhs, lf.as);
      Value rSpec = materialize(materialize, rhs, lf.as);
      if (lSpec && rSpec && lSpec.getType() == rSpec.getType()) {
        cmp.getLhsMutable().set(lSpec);
        cmp.getRhsMutable().set(rSpec);
        ++numCastsFolded;
      }
      return;
    }
    if (auto pd = dyn_cast<cir::PtrDiffOp>(op)) {
      Value lhs = pd.getLhs(), rhs = pd.getRhs();
      if (!isGenericPtrType(lhs.getType()) || !isGenericPtrType(rhs.getType()))
        return;
      ASFact lf = factOf(lhs), rf = factOf(rhs);
      if (!lf.isSpecific() || !rf.isSpecific() || lf.as != rf.as)
        return;
      Value lSpec = materialize(materialize, lhs, lf.as);
      Value rSpec = materialize(materialize, rhs, lf.as);
      if (lSpec && rSpec && lSpec.getType() == rSpec.getType()) {
        pd.getLhsMutable().set(lSpec);
        pd.getRhsMutable().set(rSpec);
        ++numCastsFolded;
      }
      return;
    }
    if (auto call = dyn_cast<cir::CallOp>(op); call && !call.isIndirect()) {
      // Push `cir.cast address_space` down to direct call boundaries so pointer
      // arithmetic runs in the specific AS AND Phase 2 can specialize the call!
      for (unsigned i = 0, e = call.getArgOperands().size(); i < e; ++i) {
        Value arg = call.getArgOperand(i);
        if (!isGenericPtrType(arg.getType()))
          continue;
        // Already a direct cast from a specific AS: nothing to sink.
        if (auto c = arg.getDefiningOp<cir::CastOp>();
            c && c.getKind() == cir::CastKind::address_space &&
            specificAddrSpaceOf(c.getSrc().getType(), isNVPTX))
          continue;
        ASFact f = factOf(arg);
        if (!f.isSpecific())
          continue;
        if (Value spec = materialize(materialize, arg, f.as)) {
          builder.setInsertionPoint(call);
          auto sunk = cir::CastOp::create(builder, call.getLoc(), arg.getType(),
                                          cir::CastKind::address_space, spec);
          call->setOperand(i, sunk.getResult());
          ++numCastsFolded;
        }
      }
      return;
    }
    if (auto intr = dyn_cast<cir::LLVMIntrinsicCallOp>(op);
        intr && isNVPTX && intr.getNumOperands() == 1 &&
        intr.getNumResults() == 1) {
      std::optional<unsigned> wantedBucket =
          nvvmIsSpacePBucket(intr.getIntrinsicName());
      if (!wantedBucket)
        return;
      Value ptr = intr.getOperand(0);
      ASFact f = factOf(ptr);
      if (!f.isSpecific())
        return;
      std::optional<unsigned> actualBucket = nvptxBucketOf(f.as);
      if (!actualBucket)
        return;
      std::optional<bool> folded;
      if (*actualBucket != *wantedBucket) {
        // Disjoint specific AS (even if null) is always false.
        folded = false;
      } else if (isGuaranteedNonNull(ptr, fn, symbols)) {
        // Matching specific AS is true only when guaranteed non-null.
        folded = true;
      }
      if (!folded)
        return;
      builder.setInsertionPoint(intr);
      Type resTy = intr.getResult().getType();
      Value cst;
      if (isa<cir::BoolType>(resTy)) {
        cst = cir::ConstantOp::create(
            builder, intr.getLoc(),
            cir::BoolAttr::get(fn.getContext(), *folded));
      } else if (auto intTy = dyn_cast<cir::IntType>(resTy)) {
        cst = cir::ConstantOp::create(
            builder, intr.getLoc(), cir::IntAttr::get(intTy, *folded ? 1 : 0));
      }
      if (cst) {
        intr.getResult().replaceAllUsesWith(cst);
        toErase.push_back(intr);
        ++numPredicatesFolded;
      }
    }
  });

  for (Operation *op : toErase)
    if (cir::hasNoNonDebugUses(op))
      cir::eraseWithDebugUses(op);

  // Step 3a: Bridge any remaining non-rewritten generic uses (e.g. ptr_to_int)
  // of an upgraded slot's old loads through `cir.cast address_space` from
  // `newLd`, then erase the old loads, old stores, and old duplicate slot.
  // Doing this before dead-op cleanup ensures `oldLd` pointers are still live
  // AND exposes dead casts that previously fed old stores into `oldSlot`.
  for (UpgradedSlot &us : upgradedSlots) {
    for (auto [oldLd, newLd] : us.loadPairs) {
      if (cir::hasNonDebugUses(oldLd.getResult())) {
        builder.setInsertionPointAfter(newLd);
        auto bridge = cir::CastOp::create(
            builder, oldLd.getLoc(), oldLd.getType(),
            cir::CastKind::address_space, newLd.getResult());
        oldLd.replaceAllUsesWith(bridge.getResult());
      }
      cir::eraseWithDebugUses(oldLd);
    }
    // Preserve lifetime markers onto `newSlot`, and drop mismatched
    // `cir.debug.declare` ops (since `newSlot` holds a specific-space pointer
    // while the source variable is declared as a generic `T*`, retargeting
    // would make debuggers interpret a specific address as generic).
    for (Operation *u : llvm::make_early_inc_range(
             us.oldSlot.getResult()
                 .getUsers())) { // debug-uses: retargeting lifetime and
                                 // dropping mismatched debug.declare on
                                 // upgraded slot
      if (auto ls = dyn_cast<cir::LifetimeStartOp>(u)) {
        ls.getAddrMutable().set(us.newSlot.getResult());
      } else if (auto le = dyn_cast<cir::LifetimeEndOp>(u)) {
        le.getAddrMutable().set(us.newSlot.getResult());
      } else if (auto dd = dyn_cast<cir::DebugDeclareOp>(u)) {
        dd.erase();
      } else if (!cir::isDebugOp(u)) {
        cir::eraseWithDebugUses(u);
      }
    }
    cir::eraseWithDebugUses(us.oldSlot);
  }

  // Step 3b: Clean up dead generic pointer ops left behind by rewrites.
  bool erasedAny = true;
  while (erasedAny) {
    erasedAny = false;
    SmallVector<Operation *> dead;
    fn.getBody().walk([&](Operation *op) {
      if (!cir::hasNoNonDebugUses(op))
        return;
      if (auto cast = dyn_cast<cir::CastOp>(op)) {
        auto k = cast.getKind();
        if (k == cir::CastKind::address_space || k == cir::CastKind::bitcast ||
            k == cir::CastKind::array_to_ptrdecay)
          dead.push_back(op);
      } else if (isa<cir::PtrStrideOp, cir::GetElementOp, cir::GetMemberOp,
                     cir::BaseClassAddrOp, cir::DerivedClassAddrOp,
                     cir::SelectOp>(op)) {
        dead.push_back(op);
      }
    });
    for (Operation *op : dead) {
      if (cir::hasNoNonDebugUses(op)) {
        cir::eraseWithDebugUses(op);
        erasedAny = true;
      }
    }
  }
}

void InferAddressSpacesPass::specializeCallSites(ModuleOp module, bool isNVPTX,
                                                 SymbolTable &symbols) {
  DenseSet<Operation *> createdClones;
  DenseMap<Operation *, unsigned> cloneCounts;
  llvm::StringMap<cir::FuncOp> clonesByKey;
  SmallVector<cir::CastOp> deadCallerCasts;
  DenseSet<Operation *> seenDeadCallerCasts;

  SmallVector<cir::CallOp> calls;
  module.walk([&](cir::CallOp call) {
    if (call.isIndirect())
      return;
    if (auto parent = call->getParentOfType<cir::FuncOp>();
        parent && parent.getOptNone())
      return;
    calls.push_back(call);
  });

  OpBuilder builder(module.getContext());
  for (cir::CallOp call : calls) {
    auto symAttr = call.getCalleeAttr();
    if (!symAttr)
      continue;
    auto callee =
        dyn_cast_or_null<cir::FuncOp>(symbols.lookup(symAttr.getAttr()));
    if (!callee || createdClones.contains(callee) ||
        !isSpecializableCallee(callee))
      continue;
    cir::FuncType fty = callee.getFunctionType();
    if (!llvm::equal(call.getArgOperands().getTypes(), fty.getInputs()))
      continue;
    if (callee.getBody()
            .empty()) // debug-ops: checking for entry block existence only
      continue;
    Block &entry = callee.getBody().front();
    if (entry.getNumArguments() != fty.getNumInputs())
      continue;

    DenseMap<unsigned, mlir::ptr::MemorySpaceAttrInterface> candParamAS;
    SmallVector<std::pair<unsigned, cir::CastOp>> candParams;
    for (unsigned i = 0, e = fty.getNumInputs(); i < e; ++i) {
      if (!isGenericPtrType(fty.getInput(i)))
        continue;
      Value arg = call.getArgOperand(i);
      auto castOp = arg.getDefiningOp<cir::CastOp>();
      if (!castOp || castOp.getKind() != cir::CastKind::address_space)
        continue;
      mlir::ptr::MemorySpaceAttrInterface srcAS =
          specificAddrSpaceOf(castOp.getSrc().getType(), isNVPTX);
      if (!srcAS)
        continue;
      auto dstPt = cast<cir::PointerType>(fty.getInput(i));
      auto srcPt = cast<cir::PointerType>(castOp.getSrc().getType());
      if (dstPt.getPointee() != srcPt.getPointee())
        continue;
      candParamAS[i] = srcAS;
      candParams.emplace_back(i, castOp);
    }

    DenseMap<std::pair<Value, Attribute>, MatchMemoEntry> matchMemo;
    SmallVector<std::pair<unsigned, mlir::ptr::MemorySpaceAttrInterface>>
        specParams;
    SmallVector<Value> newCallArgs(call.getArgOperands().begin(),
                                   call.getArgOperands().end());
    for (auto [i, castOp] : candParams) {
      mlir::ptr::MemorySpaceAttrInterface srcAS = candParamAS[i];
      if (!paramHasAddressSpaceUse(entry.getArgument(i), srcAS, entry,
                                   candParamAS, isNVPTX, matchMemo))
        continue;
      specParams.emplace_back(i, srcAS);
      newCallArgs[i] = castOp.getSrc();
    }
    if (specParams.empty())
      continue;

    std::string suffix = ".as";
    for (auto [idx, as] : specParams)
      suffix += ".p" + std::to_string(idx) + "_" + addrSpaceTag(as);
    std::string cloneKey = (callee.getSymName() + suffix).str();

    cir::FuncOp targetClone;
    if (auto it = clonesByKey.find(cloneKey); it != clonesByKey.end()) {
      targetClone = it->second;
    } else {
      if (cloneCounts[callee] >= maxClonesPerFunc)
        continue;
      // Ensure symbol name uniqueness.
      std::string symName = cloneKey;
      unsigned disamb = 0;
      while (symbols.lookup(symName))
        symName = cloneKey + "." + std::to_string(++disamb);

      cir::FuncOp clone = callee.clone();
      clone.setSymName(symName);
      clone.setSymVisibility("private");
      clone.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
      clone.setComdat(false);
      clone->removeAttr("comdat_name");
      clone.setGlobalVisibilityAttr(
          cir::VisibilityAttr::get(module.getContext()));
      clone.removeAstAttr();

      SmallVector<Type> newInputs(fty.getInputs().begin(),
                                  fty.getInputs().end());
      Block &cloneEntry = clone.getBody().front();
      builder.setInsertionPointToStart(&cloneEntry);
      for (auto [idx, as] : specParams) {
        auto oldPt = cast<cir::PointerType>(newInputs[idx]);
        auto newPt = cir::PointerType::get(oldPt.getPointee(), as);
        newInputs[idx] = newPt;
        BlockArgument barg = cloneEntry.getArgument(idx);
        barg.setType(newPt);
        auto genericCast = cir::CastOp::create(
            builder, barg.getLoc(), oldPt, cir::CastKind::address_space, barg);
        barg.replaceAllUsesExcept(genericCast.getResult(), genericCast);
      }
      clone.setFunctionTypeAttr(TypeAttr::get(
          cir::FuncType::get(newInputs, fty.getReturnType(), fty.isVarArg())));

      callee->getBlock()->getOperations().insertAfter(callee->getIterator(),
                                                      clone);
      symbols.insert(clone);
      createdClones.insert(clone);
      clonesByKey[cloneKey] = clone;
      ++cloneCounts[callee];
      ++numFuncsSpecialized;

      // Propagate the newly specialized parameter address spaces through the
      // clone body!
      inferInFunction(clone, isNVPTX, symbols);
      targetClone = clone;
    }

    call.setCalleeAttr(FlatSymbolRefAttr::get(targetClone.getSymNameAttr()));
    for (unsigned i = 0, e = newCallArgs.size(); i < e; ++i) {
      Value oldArg = call->getOperand(i);
      if (oldArg != newCallArgs[i]) {
        if (auto oldCast = oldArg.getDefiningOp<cir::CastOp>();
            oldCast && oldCast.getKind() == cir::CastKind::address_space &&
            seenDeadCallerCasts.insert(oldCast.getOperation()).second)
          deadCallerCasts.push_back(oldCast);
      }
      call->setOperand(i, newCallArgs[i]);
    }
    ++numCallsSpecialized;
  }

  // Clean up only the specific caller `cir.cast address_space` operands
  // bypassed by call specialization above — never touching `optnone` or
  // unrelated functions.
  for (cir::CastOp castOp : deadCallerCasts) {
    if (cir::hasNoNonDebugUses(castOp.getOperation()))
      cir::eraseWithDebugUses(castOp.getOperation());
  }
}

} // namespace

std::unique_ptr<Pass> mlir::createInferAddressSpacesPass() {
  return std::make_unique<InferAddressSpacesPass>();
}
