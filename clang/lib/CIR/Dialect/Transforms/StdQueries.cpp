//===- StdQueries.cpp - Queries over code that uses libc++ ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "StdQueries.h"
#include "StdLibraryModel.h"

#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Type.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/TargetParser/Triple.h"

using namespace mlir;

namespace cir::stdlib {

bool isAutoInitFill(mlir::Operation *op) {
  return op->hasAttr("cir.auto_init");
}

mlir::Value singleStoredValue(cir::AllocaOp slot) {
  cir::StoreOp real;
  llvm::SmallVector<mlir::Operation *> loads;
  for (mlir::OpOperand &use : slot.getResult().getUses()) {
    mlir::Operation *u = use.getOwner();
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u) ||
        isAutoInitFill(u))
      continue;
    if (mlir::isa<cir::LoadOp>(u)) {
      loads.push_back(u);
      continue;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (store.getAddr() != slot.getResult() || real)
        return nullptr;
      real = store;
      continue;
    }
    // A cast of the slot that only feeds auto-init fills.
    if (mlir::isa<cir::CastOp>(u) && !u->use_empty() &&
        llvm::all_of(u->getUsers(),
                     [](mlir::Operation *x) { return isAutoInitFill(x); }))
      continue;
    return nullptr;
  }
  if (!real)
    return nullptr;
  for (mlir::Operation *load : loads) {
    mlir::Operation *ancestor = real->getBlock()->findAncestorOpInBlock(*load);
    if (!ancestor || !real->isBeforeInBlock(ancestor))
      return nullptr;
  }
  return real.getValue();
}

/// True when `call` is a library iterator operation that takes the iterator
/// at `addr` only as an iterator operand: it moves the iterator within its
/// sequence (++, --, +=, -=) or reads it. Any other call may reseat it.
static bool isIteratorOperationOn(cir::CallOp call, mlir::Value addr,
                                  mlir::SymbolTableCollection &symbols) {
  auto info = classifyStdCall(call, symbols);
  if (!info || getKind(info->family) != StdKind::Iterator)
    return false;
  for (auto [i, v] : llvm::enumerate(call.getArgOperands()))
    if (v == addr && i != info->objectOperand &&
        (!info->otherObjectOperand || i != *info->otherObjectOperand))
      return false;
  return true;
}

mlir::Value canonicalPointer(mlir::Value v) {
  for (unsigned i = 0; i < 16 && v; ++i) {
    v = stripPointerCasts(v);
    auto load = v.getDefiningOp<cir::LoadOp>();
    if (!load)
      return v;
    auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot)
      return v;
    mlir::Value stored = singleStoredValue(slot);
    if (!stored)
      return v;
    v = stored;
  }
  return v;
}

std::optional<IteratorOrigin>
traceIteratorOrigin(mlir::Value iterator,
                    mlir::SymbolTableCollection &symbols) {
  llvm::SmallVector<mlir::Value> work{canonicalPointer(iterator)};
  llvm::DenseSet<mlir::Value> seen;
  IteratorOrigin origin;
  while (!work.empty()) {
    mlir::Value it = work.pop_back_val();
    if (!seen.insert(it).second)
      continue;
    if (seen.size() > 32)
      return std::nullopt;
    auto slot = it.getDefiningOp<cir::AllocaOp>();
    if (!slot)
      return std::nullopt;
    bool sawStore = false;
    for (mlir::OpOperand &use : slot.getResult().getUses()) {
      mlir::Operation *u = use.getOwner();
      mlir::Value src;
      if (auto store = mlir::dyn_cast<cir::StoreOp>(u)) {
        // The iterator's address stored elsewhere: writes through that copy
        // would go unseen.
        if (store.getAddr() != slot.getResult())
          return std::nullopt;
        sawStore = true;
        auto call = store.getValue().getDefiningOp<cir::CallOp>();
        if (!call)
          return std::nullopt;
        auto info = classifyStdCall(call, symbols);
        if (!info)
          return std::nullopt;
        if (info->member == StdMember::Begin ||
            info->member == StdMember::End) {
          mlir::Value c = canonicalPointer(info->object);
          if (origin.container && origin.container != c)
            return std::nullopt;
          origin.container = c;
          origin.family = info->family;
          (info->member == StdMember::Begin ? origin.fromBegin
                                            : origin.fromEnd) = true;
          continue;
        }
        if (info->member == StdMember::IterOffset) {
          origin.offset = true;
          work.push_back(canonicalPointer(info->object));
          continue;
        }
        return std::nullopt;
      } else if (auto copy = mlir::dyn_cast<cir::CopyOp>(u)) {
        if (copy.getDst() != slot.getResult())
          continue;
        sawStore = true;
        src = copy.getSrc();
        work.push_back(canonicalPointer(src));
      } else if (auto call = mlir::dyn_cast<cir::CallOp>(u)) {
        // ++, --, +=, -= move the iterator within its container; other
        // iterator operations read it.
        if (!isIteratorOperationOn(call, slot.getResult(), symbols))
          return std::nullopt;
      } else if (!mlir::isa<cir::LoadOp, cir::LifetimeStartOp,
                            cir::LifetimeEndOp>(u) &&
                 !isAutoInitFill(u) &&
                 !(mlir::isa<cir::CastOp>(u) &&
                   llvm::all_of(u->getUsers(), [](mlir::Operation *x) {
                     return isAutoInitFill(x);
                   }))) {
        return std::nullopt;
      }
    }
    if (!sawStore)
      return std::nullopt;
  }
  if (!origin.container)
    return std::nullopt;
  return origin;
}

bool isIdentityCall(cir::CallOp call, mlir::SymbolTableCollection &symbols) {
  if (call.isIndirect() || call.getNumResults() != 1 ||
      call.getArgOperands().size() != 1)
    return false;
  auto callee =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  if (!callee)
    return false;
  auto tag = classifyFunction(callee);
  return tag && tag->member == StdMember::Identity && isAudited(tag->family);
}

unsigned stampCalleeSummaries(mlir::ModuleOp module) {
  mlir::SymbolTableCollection symbols;
  WriteFreeCache wf;
  ParamSummaryCache cache;
  unsigned stamped = 0;
  mlir::MLIRContext *ctx = module.getContext();
  module.walk([&](cir::FuncOp fn) {
    if (fn.isDeclaration() || fn.getAliasee())
      return;
    llvm::SmallVector<int32_t> operands;
    mlir::Block &entry = fn.getFunctionBody().front();
    for (unsigned i = 0; i < entry.getNumArguments(); ++i)
      if (mlir::isa<cir::PointerType>(entry.getArgument(i).getType()) &&
          isReadOnlyNoCaptureOperand(fn, i, symbols, wf, cache))
        operands.push_back(i);
    if (!operands.empty()) {
      fn->setAttr(kReadOnlyNoCaptureAttrName,
                  mlir::DenseI32ArrayAttr::get(ctx, operands));
      ++stamped;
    }
    if (isWriteFreeFunction(fn, symbols, wf))
      fn->setAttr(kWriteFreeAttrName, mlir::UnitAttr::get(ctx));
  });
  return stamped;
}

//===----------------------------------------------------------------------===//
// Write-freedom
//===----------------------------------------------------------------------===//

/// The local alloca an address points into, through member and base-class
/// projections and pointer casts.
static cir::AllocaOp traceToLocalAlloca(mlir::Value addr, cir::FuncOp fn) {
  while (addr) {
    if (auto alloca = addr.getDefiningOp<cir::AllocaOp>())
      return alloca->getParentOfType<cir::FuncOp>() == fn ? alloca : nullptr;
    mlir::Operation *def = addr.getDefiningOp();
    if (!def)
      return nullptr;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() != cir::CastKind::bitcast &&
          cast.getKind() != cir::CastKind::array_to_ptrdecay)
        return nullptr;
      addr = cast.getSrc();
    } else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
      addr = member.getAddr();
    } else if (auto elem = mlir::dyn_cast<cir::GetElementOp>(def)) {
      addr = elem.getBase();
    } else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
      addr = base.getDerivedAddr();
    } else {
      return nullptr;
    }
  }
  return nullptr;
}

cir::FuncOp resolveAlias(cir::FuncOp fn, mlir::SymbolTableCollection &symbols) {
  for (unsigned i = 0; fn && i < 8; ++i) {
    std::optional<llvm::StringRef> aliasee = fn.getAliasee();
    if (!aliasee)
      return fn.getFunctionBody().empty() ? cir::FuncOp() : fn;
    // A weak or preemptible alias may be replaced by another definition, and
    // an ifunc names its resolver: the aliasee's body is not what a call to
    // it runs.
    if (!isExactDefinition(fn))
      return nullptr;
    fn = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
        fn, mlir::StringAttr::get(fn.getContext(), *aliasee));
  }
  return nullptr;
}

bool externalBindsLocally(bool dsoLocal, cir::VisibilityKind visibility) {
  return dsoLocal || visibility == cir::VisibilityKind::Hidden ||
         visibility == cir::VisibilityKind::Protected;
}

bool isExactDefinition(cir::FuncOp fn) {
  // An ifunc names its resolver, not what a call to it runs.
  if (fn->hasAttr("cir.ifunc"))
    return false;
  cir::GlobalLinkageKind linkage = fn.getLinkage();
  if (cir::isInterposableLinkage(linkage))
    return false;
  // An external definition the dynamic linker may preempt is not the code a
  // call runs. The MLIR symbol visibility says nothing about that: an alias
  // has no body, so its symbol is private whatever its linkage.
  return linkage != cir::GlobalLinkageKind::ExternalLinkage ||
         externalBindsLocally(fn.getDsoLocal(), fn.getGlobalVisibility());
}

static bool isSyncLLVMIntrinsic(llvm::StringRef name) {
  return name.starts_with("nvvm.barrier") || name.starts_with("nvvm.bar.") ||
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
         name.starts_with("amdgcn.atomic.") ||
         name.starts_with("amdgcn.global.atomic.") ||
         name.starts_with("amdgcn.flat.atomic.") ||
         name.starts_with("amdgcn.ds.") || name == "x86.sse2.mfence" ||
         name == "x86.sse2.lfence" || name == "x86.sse.sfence" ||
         name == "x86.sse2.pause" || name == "aarch64.dmb" ||
         name == "aarch64.dsb" || name == "aarch64.isb" ||
         name.starts_with("aarch64.ldxr") || name.starts_with("aarch64.stxr") ||
         name.starts_with("aarch64.ldaxr") ||
         name.starts_with("aarch64.stlxr") || name == "arm.dmb" ||
         name == "arm.dsb" || name == "arm.isb" ||
         name.starts_with("arm.ldrex") || name.starts_with("arm.strex") ||
         name.starts_with("arm.ldaex") || name.starts_with("arm.stlex");
}

static bool isPureReadnoneAsm(mlir::Operation *op) {
  auto asmOp = mlir::dyn_cast<cir::InlineAsmOp>(op);
  if (!asmOp || asmOp.getSideEffects() || !asmOp->hasAttr("cir.asm_readnone"))
    return false;
  auto isPtr = [](mlir::Type t) { return mlir::isa<cir::PointerType>(t); };
  return llvm::none_of(asmOp->getOperandTypes(), isPtr) &&
         llvm::none_of(asmOp->getResultTypes(), isPtr);
}

bool synchronizes(mlir::Operation *op) {
  if (auto load = mlir::dyn_cast<cir::LoadOp>(op))
    return load.getMemOrder() || load.getIsVolatile();
  if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
    return store.getMemOrder() || store.getIsVolatile();
  if (auto msi = mlir::dyn_cast<cir::MemSetInlineOp>(op))
    return msi.getIsVolatile();
  if (auto mci = mlir::dyn_cast<cir::MemCpyInlineOp>(op))
    return mci.getIsVolatile();
  if (mlir::isa<cir::InlineAsmGotoOp>(op))
    return true;
  if (mlir::isa<cir::InlineAsmOp>(op))
    return !isPureReadnoneAsm(op);
  if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op))
    return isSyncLLVMIntrinsic(intr.getIntrinsicName());
  return op->getName().getStringRef().starts_with("cir.atomic");
}

static bool isYieldOnlyRegion(mlir::Region &r) {
  if (r.empty())
    return true;
  if (!llvm::hasSingleElement(r))
    return false;
  mlir::Block &b = r.front();
  return llvm::hasSingleElement(b) && mlir::isa<cir::YieldOp>(b.front());
}

/// True when `tryOp` is a synthetic noexcept-enforcement `cir.try` whose sole
/// handler is `catch all { [catch_param]; _ZSt9terminatev(); unreachable }`.
static bool isSyntheticTerminateTry(cir::TryOp tryOp) {
  if (!tryOp.getSynthetic() || tryOp.getCleanup())
    return false;
  auto handlerTypes = tryOp.getHandlerTypesAttr();
  if (!handlerTypes || handlerTypes.size() != 1 ||
      !mlir::isa<cir::CatchAllAttr>(handlerTypes[0]))
    return false;
  if (tryOp.getHandlerRegions().size() != 1)
    return false;
  mlir::Region &handler = tryOp.getHandlerRegions().front();
  if (!llvm::hasSingleElement(handler))
    return false;
  bool sawTerminate = false;
  bool sawUnreachable = false;
  for (mlir::Operation &op : handler.front()) {
    if (mlir::isa<cir::CatchParamOp>(op))
      continue;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (!call.isIndirect() && !call.getException() &&
          call.getCleanup().empty() && call.getCallee() == "_ZSt9terminatev") {
        sawTerminate = true;
        continue;
      }
      return false;
    }
    if (mlir::isa<cir::UnreachableOp>(op)) {
      sawUnreachable = true;
      continue;
    }
    return false;
  }
  return sawTerminate && sawUnreachable;
}

static bool isPureNvLibdeviceScalarMath(llvm::StringRef name) {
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
      .Cases(
          {"__nv_sin",       "__nv_cos",        "__nv_tan",       "__nv_asin",
           "__nv_acos",      "__nv_atan",       "__nv_atan2",     "__nv_sinh",
           "__nv_cosh",      "__nv_tanh",       "__nv_asinh",     "__nv_acosh",
           "__nv_atanh",     "__nv_exp",        "__nv_exp2",      "__nv_exp10",
           "__nv_expm1",     "__nv_log",        "__nv_log2",      "__nv_log10",
           "__nv_log1p",     "__nv_pow",        "__nv_sqrt",      "__nv_rsqrt",
           "__nv_cbrt",      "__nv_rcbrt",      "__nv_fabs",      "__nv_floor",
           "__nv_ceil",      "__nv_trunc",      "__nv_round",     "__nv_rint",
           "__nv_nearbyint", "__nv_fmod",       "__nv_remainder", "__nv_fmin",
           "__nv_fmax",      "__nv_fdim",       "__nv_fma",       "__nv_fma_rn",
           "__nv_fma_rz",    "__nv_fma_rd",     "__nv_fma_ru",    "__nv_erf",
           "__nv_erfc",      "__nv_erfinv",     "__nv_erfcinv",   "__nv_erfcx",
           "__nv_normcdf",   "__nv_normcdfinv", "__nv_hypot",     "__nv_rhypot",
           "__nv_copysign",  "__nv_ldexp",      "__nv_scalbn",    "__nv_ilogb",
           "__nv_logb",      "__nv_isfinited",  "__nv_isinfd",    "__nv_isnand",
           "__nv_signbitd"},
          true)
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
}

bool isKnownReadOnlyLibcDecl(cir::FuncOp callee, cir::FuncOp caller,
                             std::optional<unsigned> argIdx) {
  if (!callee || !callee.isDeclaration() || callee.getAliasee())
    return false;
  auto ft = callee.getFunctionType();
  if (ft.isVarArg())
    return false;
  unsigned n = ft.getNumInputs();
  if (argIdx && *argIdx >= n)
    return false;
  llvm::Triple tr;
  bool hasTriple = false;
  mlir::ModuleOp mod = caller ? caller->getParentOfType<mlir::ModuleOp>()
                              : callee->getParentOfType<mlir::ModuleOp>();
  if (mod)
    if (auto t = mod->getAttrOfType<mlir::StringAttr>("cir.triple")) {
      tr = llvm::Triple(llvm::Triple::normalize(t.getValue()));
      hasTriple = true;
    }
  llvm::StringRef nm = callee.getSymName();
  auto hasNoBuiltin = [&](cir::FuncOp f) {
    if (!f)
      return false;
    auto extra = f.getExtraAttrs();
    if (!extra)
      return false;
    auto elts = extra->getElements();
    return elts.contains("no-builtins") ||
           elts.contains(("no-builtin-" + nm).str());
  };
  if (hasNoBuiltin(caller) || hasNoBuiltin(callee))
    return false;
  auto isPtr = [&](unsigned idx) {
    return idx < n && mlir::isa<cir::PointerType>(ft.getInput(idx));
  };
  auto isInt = [&](unsigned idx) {
    return idx < n && mlir::isa<cir::IntType>(ft.getInput(idx));
  };
  auto argMask = [&](unsigned mask) {
    return !argIdx || (*argIdx < 32 && (mask & (1u << *argIdx)) != 0);
  };
  mlir::Type retTy = ft.getReturnType();
  // On NVPTX device triples, recognize only mechanically-verified CUDA
  // `libdevice.10.bc` pure scalar math and read-only L2-norm helpers (never
  // host libc names).
  if (hasTriple && tr.isNVPTX()) {
    auto isStrictFP = [](cir::FuncOp f) {
      return f && f.getExtraAttrs() &&
             f.getExtraAttrs()->getElements().contains("strictfp");
    };
    if (isStrictFP(caller) || isStrictFP(callee))
      return false;
    auto isScalarMath = [](mlir::Type t) {
      return mlir::isa<cir::IntType, cir::BoolType, cir::SingleType,
                       cir::DoubleType, cir::FP16Type, cir::BF16Type>(t);
    };
    if (n >= 1 && n <= 4 && isPureNvLibdeviceScalarMath(nm) &&
        isScalarMath(retTy) && llvm::all_of(ft.getInputs(), isScalarMath))
      return argMask(0);
    if (n == 2 && isInt(0) &&
        mlir::cast<cir::IntType>(ft.getInput(0)).getWidth() == 32 && isPtr(1) &&
        ((mlir::isa<cir::SingleType>(retTy) &&
          (nm == "__nv_normf" || nm == "__nv_rnormf")) ||
         (mlir::isa<cir::DoubleType>(retTy) &&
          (nm == "__nv_norm" || nm == "__nv_rnorm"))))
      return argMask(1u << 1);
    return false;
  }
  bool isPOSIX =
      hasTriple && (tr.isOSLinux() || tr.isOSDarwin() || tr.isOSFreeBSD() ||
                    tr.isOSNetBSD() || tr.isOSOpenBSD());
  bool isGNU = hasTriple && tr.isGNUEnvironment() && !tr.isAndroid();
  // POSIX zero-arg process/thread identity and page-size queries (never write
  // memory or invoke callbacks; `gettid` is Linux-only).
  if (isPOSIX && n == 0) {
    if (nm == "pthread_self" &&
        (mlir::isa<cir::IntType>(retTy) || mlir::isa<cir::PointerType>(retTy)))
      return argMask(0);
    if (auto it = mlir::dyn_cast<cir::IntType>(retTy);
        it && it.getWidth() == 32 &&
        ((nm == "gettid" && tr.isOSLinux()) || nm == "getpid" ||
         nm == "getppid" || nm == "getpgrp" || nm == "getuid" ||
         nm == "geteuid" || nm == "getgid" || nm == "getegid" ||
         nm == "getpagesize"))
      return argMask(0);
  }
  if (isPOSIX && n == 2 && nm == "pthread_equal") {
    if (auto it = mlir::dyn_cast<cir::IntType>(retTy);
        it && it.getWidth() == 32 && ft.getInput(0) == ft.getInput(1)) {
      if (isInt(0))
        return argMask(0);
      if (isPtr(0))
        return argMask((1u << 0) | (1u << 1));
    }
  }
  // Disassembly-verified leaf read-only C++ stdlib hash and
  // RB-tree traversal runtime helpers (matching `FunctionAttrs.cpp` and
  // `ModRefSummary.cpp`).
  if (mlir::isa<cir::IntType>(retTy)) {
    if (n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
        (nm == "_ZSt11_Hash_bytesPKvmm" || nm == "_ZSt15_Fnv_hash_bytesPKvmm" ||
         nm == "_ZSt11_Hash_bytesPKvjj" || nm == "_ZSt15_Fnv_hash_bytesPKvjj"))
      return argMask(1u << 0);
    if (n == 2 && isPtr(0) && isInt(1) &&
        (nm == "_ZNSt3__113__hash_memoryEPKvm" ||
         nm == "_ZNSt3__113__hash_memoryEPKvj" ||
         nm == "_ZNSt3__213__hash_memoryEPKvm" ||
         nm == "_ZNSt3__213__hash_memoryEPKvj" ||
         nm == "_ZNSt3__ndk113__hash_memoryEPKvm" ||
         nm == "_ZNSt3__ndk113__hash_memoryEPKvj"))
      return argMask(1u << 0);
    if (n == 2 && isPtr(0) && isPtr(1) &&
        nm == "_ZSt20_Rb_tree_black_countPKSt18_Rb_tree_node_baseS1_")
      return argMask((1u << 0) | (1u << 1));
    if (n == 1 && isInt(0) &&
        llvm::StringSwitch<bool>(nm)
            .Cases({"abs",     "labs",    "llabs",   "imaxabs", "ffs",
                    "ffsl",    "ffsll",   "htons",   "htonl",   "ntohs",
                    "ntohl",   "isascii", "toascii", "isalnum", "isalpha",
                    "isblank", "iscntrl", "isdigit", "isgraph", "islower",
                    "isprint", "ispunct", "isspace", "isupper", "isxdigit",
                    "tolower", "toupper"},
                   true)
            .Default(false))
      return argMask(0);
    if (isGNU && n == 1 && isInt(0) &&
        llvm::StringSwitch<bool>(nm)
            .Cases({"iswalnum", "iswalpha", "iswblank", "iswcntrl", "iswdigit",
                    "iswgraph", "iswlower", "iswprint", "iswpunct", "iswspace",
                    "iswupper", "iswxdigit", "towlower", "towupper"},
                   true)
            .Default(false))
      return argMask(0);
    if (n == 2 && isInt(0) && isPtr(1) &&
        llvm::StringSwitch<bool>(nm)
            .Cases({"isalnum_l", "isalpha_l", "isblank_l", "iscntrl_l",
                    "isdigit_l", "isgraph_l", "islower_l", "isprint_l",
                    "ispunct_l", "isspace_l", "isupper_l", "isxdigit_l",
                    "tolower_l", "toupper_l"},
                   true)
            .Default(false))
      return argMask(1u << 1);
    if (isGNU && n == 2 && isInt(0) && isPtr(1) &&
        llvm::StringSwitch<bool>(nm)
            .Cases({"iswalnum_l", "iswalpha_l", "iswblank_l", "iswcntrl_l",
                    "iswdigit_l", "iswgraph_l", "iswlower_l", "iswprint_l",
                    "iswpunct_l", "iswspace_l", "iswupper_l", "iswxdigit_l",
                    "towlower_l", "towupper_l"},
                   true)
            .Default(false))
      return argMask(1u << 1);
    if (n == 1 && isPtr(0) && (nm == "strlen" || nm == "wcslen"))
      return argMask(1u << 0);
    if (n == 2 && isPtr(0) && isInt(1) && (nm == "strnlen" || nm == "wcsnlen"))
      return argMask(1u << 0);
    if (n == 2 && isPtr(0) && isPtr(1) &&
        (llvm::StringSwitch<bool>(nm)
             .Cases({"strcmp", "strspn", "strcspn", "strverscmp", "wcscmp",
                     "wcsspn", "wcscspn", "strcasecmp", "strcoll"},
                    true)
             .Default(false) ||
         (isGNU && nm == "wcscasecmp")))
      return argMask((1u << 0) | (1u << 1));
    if (n == 3 && isPtr(0) && isPtr(1) && isInt(2) &&
        (llvm::StringSwitch<bool>(nm)
             .Cases({"strncmp", "memcmp", "bcmp", "timingsafe_bcmp",
                     "timingsafe_memcmp", "wcsncmp", "wmemcmp", "strncasecmp"},
                    true)
             .Default(false) ||
         (isGNU && nm == "wcsncasecmp")))
      return argMask((1u << 0) | (1u << 1));
    if (n == 3 && isPtr(0) && isPtr(1) && isPtr(2) &&
        (nm == "strcasecmp_l" || (isGNU && nm == "wcscasecmp_l")))
      return argMask((1u << 0) | (1u << 1) | (1u << 2));
    if (n == 4 && isPtr(0) && isPtr(1) && isInt(2) && isPtr(3) &&
        (nm == "strncasecmp_l" || (isGNU && nm == "wcsncasecmp_l")))
      return argMask((1u << 0) | (1u << 1) | (1u << 3));
    return false;
  }
  if (mlir::isa<cir::PointerType>(retTy)) {
    if (!argIdx && n == 1 && isPtr(0) &&
        (nm == "_ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base" ||
         nm == "_ZSt18_Rb_tree_incrementPKSt18_Rb_tree_node_base" ||
         nm == "_ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base" ||
         nm == "_ZSt18_Rb_tree_decrementPKSt18_Rb_tree_node_base"))
      return true;
    if (n == 2 && isPtr(0) && isInt(1) &&
        llvm::StringSwitch<bool>(nm)
            .Cases({"strchr", "strrchr", "rawmemchr", "strchrnul", "index",
                    "rindex", "wcschr", "wcsrchr", "wcschrnul"},
                   true)
            .Default(false))
      return argMask(1u << 0);
    if (n == 2 && isPtr(0) && isPtr(1) &&
        llvm::StringSwitch<bool>(nm)
            .Cases({"strstr", "strpbrk", "strcasestr", "wcsstr", "wcspbrk"},
                   true)
            .Default(false))
      return argMask((1u << 0) | (1u << 1));
    if (n == 3 && isPtr(0) && isInt(1) && isInt(2) &&
        (nm == "memchr" || nm == "memrchr" || nm == "wmemchr"))
      return argMask(1u << 0);
    if (n == 4 && isPtr(0) && isInt(1) && isPtr(2) && isInt(3) &&
        nm == "memmem")
      return argMask((1u << 0) | (1u << 2));
  }
  return false;
}

static bool isWriteFreeImpl(cir::FuncOp fn,
                            mlir::SymbolTableCollection &symbols,
                            WriteFreeCache &cache, unsigned depth,
                            bool allowSyntheticTry) {
  if (fn && fn.isDeclaration() && !fn.getAliasee())
    return fn->hasAttr(kWriteFreeAttrName);
  if (fn && !isExactDefinition(fn))
    return false;
  fn = fn ? resolveAlias(fn, symbols) : fn;
  if (!fn || fn.isDeclaration() || !isExactDefinition(fn))
    return false;
  // Keyed by the remaining depth too: a recursion always reaches a smaller
  // depth, so the answer for (fn, depth) is the same whatever ran before.
  auto key = std::make_pair(fn.getOperation(), depth);
  if (!allowSyntheticTry) {
    if (auto it = cache.find(key); it != cache.end())
      return it->second;
  } else if (auto it = cache.find(key); it != cache.end() && it->second) {
    return true;
  }
  if (depth == 0)
    return false;
  bool ok = true;
  std::function<void(mlir::Region &, bool)> walkRegion =
      [&](mlir::Region &region, bool inSyntheticTerminateTry) {
        for (mlir::Block &block : region) {
          for (mlir::Operation &opRef : block) {
            if (!ok)
              return;
            mlir::Operation *op = &opRef;
            // Another thread may write anything after a synchronizing op.
            if (synchronizes(op)) {
              ok = false;
              return;
            }
            if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
              if (!allowSyntheticTry || !isSyntheticTerminateTry(tryOp)) {
                ok = false;
                return;
              }
              walkRegion(tryOp.getTryRegion(),
                         /*inSyntheticTerminateTry=*/true);
              continue;
            }
            if (mlir::isa<cir::IfOp, cir::ScopeOp, cir::TernaryOp,
                          cir::SwitchOp, cir::CaseOp>(op)) {
              for (mlir::Region &nested : op->getRegions()) {
                walkRegion(nested, inSyntheticTerminateTry);
                if (!ok)
                  return;
              }
              continue;
            }
            if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op);
                g && mayRunThreadLocalInit(g)) {
              ok = false;
              return;
            }
            if (mlir::isa<cir::AllocaOp, cir::LoadOp, cir::ReturnOp,
                          cir::YieldOp, cir::BreakOp, cir::ConditionOp,
                          cir::GetMemberOp, cir::GetElementOp,
                          cir::BaseClassAddrOp, cir::CastOp, cir::ConstantOp,
                          cir::BinOp, cir::UnaryOp, cir::CmpOp, cir::SelectOp,
                          cir::PtrStrideOp, cir::LifetimeStartOp,
                          cir::LifetimeEndOp, cir::GetGlobalOp, cir::ShiftOp,
                          cir::PrefetchOp, cir::AssumeOp, cir::AssumeAlignedOp,
                          cir::AssumeSepStorageOp, cir::AssumeDereferenceableOp,
                          cir::ExpectOp>(op) ||
                isPureLLVMIntrinsic(op) || isPureReadnoneAsm(op))
              continue;
            if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
              if (!traceToLocalAlloca(store.getAddr(), fn) ||
                  store.getIsVolatile())
                ok = false;
              continue;
            }
            if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
              if (!traceToLocalAlloca(copy.getDst(), fn))
                ok = false;
              continue;
            }
            if (auto ms = mlir::dyn_cast<cir::MemSetOp>(op)) {
              if (!traceToLocalAlloca(ms.getDst(), fn))
                ok = false;
              continue;
            }
            if (auto msi = mlir::dyn_cast<cir::MemSetInlineOp>(op)) {
              if (!traceToLocalAlloca(msi.getDst(), fn) || msi.getIsVolatile())
                ok = false;
              continue;
            }
            if (auto mc = mlir::dyn_cast<cir::MemCpyOp>(op)) {
              if (!traceToLocalAlloca(mc.getDst(), fn))
                ok = false;
              continue;
            }
            if (auto mci = mlir::dyn_cast<cir::MemCpyInlineOp>(op)) {
              if (!traceToLocalAlloca(mci.getDst(), fn) || mci.getIsVolatile())
                ok = false;
              continue;
            }
            if (auto mm = mlir::dyn_cast<cir::MemMoveOp>(op)) {
              if (!traceToLocalAlloca(mm.getDst(), fn))
                ok = false;
              continue;
            }
            if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
              if (call.isIndirect()) {
                ok = false;
                return;
              }
              auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
                  call, call.getCalleeAttr());
              if (call.getException() || !call.getCleanup().empty()) {
                if (!inSyntheticTerminateTry ||
                    !isYieldOnlyRegion(call.getCleanup())) {
                  ok = false;
                  return;
                }
                cir::FuncOp resolved =
                    callee ? resolveAlias(callee, symbols) : callee;
                if (!resolved || resolved.isDeclaration() ||
                    !isExactDefinition(resolved) ||
                    !isWriteFreeImpl(resolved, symbols, cache, depth - 1,
                                     /*allowSyntheticTry=*/true))
                  ok = false;
                continue;
              }
              if (allowSyntheticTry && isKnownReadOnlyLibcDecl(callee, fn))
                continue;
              if (!isWriteFreeImpl(callee, symbols, cache, depth - 1,
                                   allowSyntheticTry))
                ok = false;
              continue;
            }
            if (op->getNumRegions() == 0) {
              if (mlir::isMemoryEffectFree(op))
                continue;
              if (auto mem =
                      mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
                llvm::SmallVector<mlir::MemoryEffects::EffectInstance> effects;
                mem.getEffects(effects);
                if (llvm::all_of(effects, [](const auto &e) {
                      return mlir::isa<mlir::MemoryEffects::Read>(
                          e.getEffect());
                    }))
                  continue;
              }
            }
            ok = false;
            return;
          }
        }
      };
  walkRegion(fn.getFunctionBody(), /*inSyntheticTerminateTry=*/false);
  if (!allowSyntheticTry)
    cache[key] = ok;
  return ok;
}

bool isPureLLVMIntrinsic(mlir::Operation *op) {
  auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op);
  if (!intr || intr->getNumResults() == 0)
    return false;
  auto isPtr = [](mlir::Type t) { return mlir::isa<cir::PointerType>(t); };
  if (llvm::any_of(intr->getOperandTypes(), isPtr) ||
      llvm::any_of(intr->getResultTypes(), isPtr))
    return false;
  llvm::StringRef name = intr.getIntrinsicName();
  if (isSyncLLVMIntrinsic(name) || name.starts_with("eh.") ||
      name.starts_with("seh.") || name.starts_with("coro.") ||
      name.starts_with("dbg.") || name.starts_with("experimental.") ||
      name.starts_with("nvvm.shfl.") || name.starts_with("nvvm.vote.") ||
      name.starts_with("nvvm.match.") || name.starts_with("nvvm.redux."))
    return false;
  bool fastPath =
      llvm::StringSwitch<bool>(name)
          .Cases({"nvvm.read.ptx.sreg.tid.x",
                  "nvvm.read.ptx.sreg.tid.y",
                  "nvvm.read.ptx.sreg.tid.z",
                  "nvvm.read.ptx.sreg.ntid.x",
                  "nvvm.read.ptx.sreg.ntid.y",
                  "nvvm.read.ptx.sreg.ntid.z",
                  "nvvm.read.ptx.sreg.ctaid.x",
                  "nvvm.read.ptx.sreg.ctaid.y",
                  "nvvm.read.ptx.sreg.ctaid.z",
                  "nvvm.read.ptx.sreg.nctaid.x",
                  "nvvm.read.ptx.sreg.nctaid.y",
                  "nvvm.read.ptx.sreg.nctaid.z",
                  "nvvm.read.ptx.sreg.warpsize",
                  "nvvm.read.ptx.sreg.laneid",
                  "nvvm.read.ptx.sreg.lanemask.eq",
                  "nvvm.read.ptx.sreg.lanemask.lt",
                  "nvvm.read.ptx.sreg.lanemask.le",
                  "nvvm.read.ptx.sreg.lanemask.gt",
                  "nvvm.read.ptx.sreg.lanemask.ge",
                  "nvvm.read.ptx.sreg.clusterid.x",
                  "nvvm.read.ptx.sreg.clusterid.y",
                  "nvvm.read.ptx.sreg.clusterid.z",
                  "nvvm.read.ptx.sreg.nclusterid.x",
                  "nvvm.read.ptx.sreg.nclusterid.y",
                  "nvvm.read.ptx.sreg.nclusterid.z",
                  "nvvm.read.ptx.sreg.cluster.ctaid.x",
                  "nvvm.read.ptx.sreg.cluster.ctaid.y",
                  "nvvm.read.ptx.sreg.cluster.ctaid.z",
                  "nvvm.read.ptx.sreg.cluster.nctaid.x",
                  "nvvm.read.ptx.sreg.cluster.nctaid.y",
                  "nvvm.read.ptx.sreg.cluster.nctaid.z",
                  "nvvm.read.ptx.sreg.cluster.ctarank",
                  "nvvm.read.ptx.sreg.cluster.nctarank"},
                 true)
          .Cases({"nvvm.fma.rn.f",
                  "nvvm.fma.rz.f",
                  "nvvm.fma.rm.f",
                  "nvvm.fma.rp.f",
                  "nvvm.fma.rn.ftz.f",
                  "nvvm.fma.rz.ftz.f",
                  "nvvm.fma.rm.ftz.f",
                  "nvvm.fma.rp.ftz.f",
                  "nvvm.fma.rn.d",
                  "nvvm.fma.rz.d",
                  "nvvm.fma.rm.d",
                  "nvvm.fma.rp.d",
                  "nvvm.add.rn.f",
                  "nvvm.add.rn.ftz.f",
                  "nvvm.add.rn.d",
                  "nvvm.mul.rn.f",
                  "nvvm.mul.rn.ftz.f",
                  "nvvm.mul.rn.d",
                  "nvvm.div.rn.f",
                  "nvvm.div.rn.ftz.f",
                  "nvvm.div.rn.d",
                  "nvvm.div.approx.f",
                  "nvvm.div.approx.ftz.f",
                  "nvvm.rcp.rn.f",
                  "nvvm.rcp.rn.ftz.f",
                  "nvvm.rcp.rn.d",
                  "nvvm.rcp.approx.ftz.d",
                  "nvvm.sqrt.rn.f",
                  "nvvm.sqrt.rn.ftz.f",
                  "nvvm.sqrt.rn.d",
                  "nvvm.sqrt.approx.f",
                  "nvvm.sqrt.approx.ftz.f",
                  "nvvm.rsqrt.approx.f",
                  "nvvm.rsqrt.approx.ftz.f",
                  "nvvm.rsqrt.approx.d",
                  "nvvm.fmax.f",
                  "nvvm.fmax.ftz.f",
                  "nvvm.fmax.d",
                  "nvvm.fmin.f",
                  "nvvm.fmin.ftz.f",
                  "nvvm.fmin.d",
                  "nvvm.fabs.f",
                  "nvvm.fabs.ftz.f",
                  "nvvm.fabs.d",
                  "nvvm.ceil.f",
                  "nvvm.ceil.ftz.f",
                  "nvvm.ceil.d",
                  "nvvm.floor.f",
                  "nvvm.floor.ftz.f",
                  "nvvm.floor.d",
                  "nvvm.trunc.f",
                  "nvvm.trunc.ftz.f",
                  "nvvm.trunc.d",
                  "nvvm.round.f",
                  "nvvm.round.ftz.f",
                  "nvvm.round.d",
                  "nvvm.sin.approx.f",
                  "nvvm.sin.approx.ftz.f",
                  "nvvm.cos.approx.f",
                  "nvvm.cos.approx.ftz.f",
                  "nvvm.ex2.approx.f",
                  "nvvm.ex2.approx.ftz.f",
                  "nvvm.ex2.approx.d",
                  "nvvm.lg2.approx.f",
                  "nvvm.lg2.approx.ftz.f",
                  "nvvm.lg2.approx.d",
                  "nvvm.saturate.f",
                  "nvvm.saturate.ftz.f",
                  "nvvm.saturate.d",
                  "nvvm.clz.i",
                  "nvvm.clz.ll",
                  "nvvm.popc.i",
                  "nvvm.popc.ll",
                  "nvvm.brev32",
                  "nvvm.brev64",
                  "nvvm.mulhi.i",
                  "nvvm.mulhi.ui",
                  "nvvm.mulhi.ll",
                  "nvvm.mulhi.ull",
                  "nvvm.mul24.i",
                  "nvvm.mul24.ui",
                  "nvvm.prmt",
                  "nvvm.sad.s",
                  "nvvm.sad.u",
                  "nvvm.sad.ui"},
                 true)
          .Cases({"x86.sse2.pmovmskb.128", "x86.avx2.pmovmskb",
                  "x86.sse.movmsk.ps",     "x86.sse2.movmsk.pd",
                  "x86.avx.movmsk.ps.256", "x86.avx.movmsk.pd.256",
                  "x86.bmi.bzhi.32",       "x86.bmi.bzhi.64",
                  "x86.bmi.bextr.32",      "x86.bmi.bextr.64",
                  "x86.bmi.pdep.32",       "x86.bmi.pdep.64",
                  "x86.bmi.pext.32",       "x86.bmi.pext.64",
                  "x86.sse42.crc32.32.8",  "x86.sse42.crc32.32.16",
                  "x86.sse42.crc32.32.32", "x86.sse42.crc32.64.8",
                  "x86.sse42.crc32.64.64", "x86.ssse3.pshuf.b.128",
                  "x86.avx2.pshuf.b",      "x86.sse41.ptestz",
                  "x86.sse41.ptestc",      "x86.sse41.ptestnzc",
                  "x86.avx.ptestz.256",    "x86.avx.ptestc.256",
                  "x86.avx.ptestnzc.256",  "x86.sse2.psad.bw",
                  "x86.avx2.psad.bw",      "x86.pclmulqdq"},
                 true)
          .Cases({"aarch64.crc32b", "aarch64.crc32h", "aarch64.crc32w",
                  "aarch64.crc32x", "aarch64.crc32cb", "aarch64.crc32ch",
                  "aarch64.crc32cw", "aarch64.crc32cx", "aarch64.rbit",
                  "aarch64.neon.addv", "aarch64.neon.smaxv",
                  "aarch64.neon.sminv", "aarch64.neon.umaxv",
                  "aarch64.neon.uminv", "aarch64.neon.fmaxv",
                  "aarch64.neon.fminv", "aarch64.neon.tbl1",
                  "aarch64.neon.pmull", "aarch64.neon.pmull64"},
                 true)
          .Cases({"abs",
                  "smin",
                  "smax",
                  "umin",
                  "umax",
                  "bswap",
                  "bitreverse",
                  "ctpop",
                  "ctlz",
                  "cttz",
                  "fshl",
                  "fshr",
                  "fabs",
                  "copysign",
                  "fma",
                  "fmuladd",
                  "minnum",
                  "maxnum",
                  "minimum",
                  "maximum",
                  "floor",
                  "ceil",
                  "trunc",
                  "round",
                  "roundeven",
                  "rint",
                  "nearbyint",
                  "sqrt",
                  "sin",
                  "cos",
                  "exp",
                  "exp2",
                  "log",
                  "log2",
                  "log10",
                  "pow",
                  "powi",
                  "sadd.sat",
                  "ssub.sat",
                  "uadd.sat",
                  "usub.sat",
                  "sadd.with.overflow",
                  "ssub.with.overflow",
                  "smul.with.overflow",
                  "uadd.with.overflow",
                  "usub.with.overflow",
                  "umul.with.overflow"},
                 true)
          .Default(false);
  if (fastPath)
    return true;
  if (name.starts_with("nvvm.read.ptx.sreg."))
    return false;
  llvm::Intrinsic::ID id =
      llvm::Intrinsic::lookupIntrinsicID(("llvm." + name).str());
  if (id == llvm::Intrinsic::not_intrinsic)
    return false;
  llvm::LLVMContext ctx;
  llvm::AttributeSet fnAttrs = llvm::Intrinsic::getFnAttributes(ctx, id);
  return !fnAttrs.hasAttribute(llvm::Attribute::Convergent) &&
         !fnAttrs.hasAttribute(llvm::Attribute::NoReturn) &&
         fnAttrs.getMemoryEffects() == llvm::MemoryEffects::none() &&
         fnAttrs.hasAttribute(llvm::Attribute::NoUnwind) &&
         fnAttrs.hasAttribute(llvm::Attribute::WillReturn) &&
         fnAttrs.hasAttribute(llvm::Attribute::NoFree) &&
         fnAttrs.hasAttribute(llvm::Attribute::NoSync) &&
         fnAttrs.hasAttribute(llvm::Attribute::NoCallback);
}

bool isWriteFreeFunction(cir::FuncOp fn, mlir::SymbolTableCollection &symbols,
                         WriteFreeCache &cache, unsigned depth) {
  return isWriteFreeImpl(fn, symbols, cache, depth,
                         /*allowSyntheticTry=*/false);
}

bool isWriteFreeThroughSyntheticTry(cir::FuncOp fn,
                                    mlir::SymbolTableCollection &symbols,
                                    WriteFreeCache &cache, unsigned depth) {
  return isWriteFreeImpl(fn, symbols, cache, depth,
                         /*allowSyntheticTry=*/true);
}

//===----------------------------------------------------------------------===//
// What a destructor touches
//===----------------------------------------------------------------------===//

/// The address `addr` is in an object of `fn`: one of its allocas, or with
/// `firstParam` the object its first parameter points to (that parameter, or a
/// load of the one slot it is spilled to), followed by member and base-class
/// projections alone. A cast, a stride or any other load may leave the
/// object.
static bool isInObject(mlir::Value addr, cir::FuncOp fn, bool firstParam) {
  mlir::Region &body = fn.getFunctionBody();
  mlir::Value self;
  if (firstParam && !body.empty() && // debug-ops: entry block arguments only
      body.front().getNumArguments() > 0) // debug-ops: arguments only
    self = body.front().getArgument(0);   // debug-ops: arguments only
  for (unsigned hops = 0; addr && hops < 16; ++hops) {
    if (self && addr == self)
      return mlir::isa<cir::PointerType>(self.getType());
    mlir::Operation *def = addr.getDefiningOp();
    if (auto alloca = mlir::dyn_cast_if_present<cir::AllocaOp>(def))
      return alloca->getParentOfType<cir::FuncOp>() == fn;
    if (auto member = mlir::dyn_cast_if_present<cir::GetMemberOp>(def)) {
      addr = member.getAddr();
      continue;
    }
    if (auto base = mlir::dyn_cast_if_present<cir::BaseClassAddrOp>(def)) {
      addr = base.getDerivedAddr();
      continue;
    }
    auto load = mlir::dyn_cast_if_present<cir::LoadOp>(def);
    if (!self || !load || load.getIsVolatile())
      return false;
    auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot || slot->getParentOfType<cir::FuncOp>() != fn)
      return false;
    // The slot is stored once, with the parameter, and is only loaded.
    unsigned stores = 0;
    for (mlir::Operation *user :
         slot.getResult()
             .getUsers()) { // debug-uses: debug users are skipped below
      if (cir::isDebugOp(user))
        continue;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (st.getAddr() != slot.getResult() || st.getValue() != self)
          return false;
        ++stores;
      } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (ld.getAddr() != slot.getResult())
          return false;
      } else if (!mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) {
        return false;
      }
    }
    return stores == 1;
  }
  return false;
}

namespace {
/// Decides touchesOnlyLocalsAndObject, memoized by function, remaining depth
/// and whether the first parameter points to an object the caller may touch.
class LocalsAndObjectChecker {
public:
  explicit LocalsAndObjectChecker(mlir::SymbolTableCollection &symbols)
      : symbols(symbols) {}

  bool check(cir::FuncOp fn, unsigned depth, bool firstParam) {
    if (fn && fn.isDeclaration() && !fn.getAliasee())
      return false;
    if (!fn || !isExactDefinition(fn))
      return false;
    fn = resolveAlias(fn, symbols);
    if (!fn || fn.isDeclaration() || !isExactDefinition(fn) || depth == 0)
      return false;
    auto key = std::make_tuple(fn.getOperation(), depth, unsigned(firstParam));
    if (auto it = memo.find(key); it != memo.end())
      return it->second;
    bool ok = walk(fn.getFunctionBody(), fn, depth, firstParam,
                   /*inSyntheticTry=*/false);
    memo[key] = ok;
    return ok;
  }

private:
  bool walk(mlir::Region &region, cir::FuncOp fn, unsigned depth,
            bool firstParam, bool inSyntheticTry) {
    for (mlir::Block &block : region) {
      for (mlir::Operation &opRef : block) {
        mlir::Operation *op = &opRef;
        if (cir::isDebugOp(op))
          continue;
        if (synchronizes(op))
          return false;
        if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
          if (!isSyntheticTerminateTry(tryOp) ||
              !walk(tryOp.getTryRegion(), fn, depth, firstParam,
                    /*inSyntheticTry=*/true))
            return false;
          continue;
        }
        if (mlir::isa<cir::IfOp, cir::ScopeOp, cir::TernaryOp, cir::SwitchOp,
                      cir::CaseOp>(op)) {
          for (mlir::Region &nested : op->getRegions())
            if (!walk(nested, fn, depth, firstParam, inSyntheticTry))
              return false;
          continue;
        }
        if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op);
            g && mayRunThreadLocalInit(g))
          return false;
        if (mlir::isa<cir::AllocaOp, cir::ReturnOp, cir::YieldOp, cir::BreakOp,
                      cir::GetMemberOp, cir::GetElementOp, cir::BaseClassAddrOp,
                      cir::CastOp, cir::ConstantOp, cir::BinOp, cir::UnaryOp,
                      cir::CmpOp, cir::SelectOp, cir::PtrStrideOp,
                      cir::PtrDiffOp, cir::LifetimeStartOp, cir::LifetimeEndOp,
                      cir::GetGlobalOp, cir::ShiftOp, cir::AssumeOp,
                      cir::AssumeAlignedOp, cir::AssumeSepStorageOp,
                      cir::AssumeDereferenceableOp, cir::ExpectOp,
                      cir::IsConstantOp>(op))
          continue;
        if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
          if (load.getIsVolatile() || load.getMemOrder() ||
              !isInObject(load.getAddr(), fn, firstParam))
            return false;
          continue;
        }
        if (auto get = mlir::dyn_cast<cir::GetBitfieldOp>(op)) {
          if (get.getIsVolatile() || !isInObject(get.getAddr(), fn, firstParam))
            return false;
          continue;
        }
        if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
          if (store.getIsVolatile() || store.getMemOrder() ||
              !isInObject(store.getAddr(), fn, firstParam))
            return false;
          continue;
        }
        if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
          if (copy.getIsVolatile() ||
              !isInObject(copy.getDst(), fn, firstParam) ||
              !isInObject(copy.getSrc(), fn, firstParam))
            return false;
          continue;
        }
        if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
          if (call.isIndirect())
            return false;
          if ((call.getException() || !call.getCleanup().empty()) &&
              (!inSyntheticTry || !isYieldOnlyRegion(call.getCleanup())))
            return false;
          auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
              call, call.getCalleeAttr());
          bool passesObject =
              !call.getArgOperands().empty() &&
              isInObject(call.getArgOperands()[0], fn, firstParam);
          if (!check(callee, depth - 1, passesObject))
            return false;
          continue;
        }
        return false;
      }
    }
    return true;
  }

  mlir::SymbolTableCollection &symbols;
  llvm::DenseMap<std::tuple<mlir::Operation *, unsigned, unsigned>, bool> memo;
};
} // namespace

bool touchesOnlyLocalsAndObject(cir::FuncOp fn,
                                mlir::SymbolTableCollection &symbols,
                                unsigned depth) {
  return LocalsAndObjectChecker(symbols).check(fn, depth, /*firstParam=*/true);
}

bool isReadOnlyNoCaptureOperand(cir::FuncOp fn, unsigned operand,
                                mlir::SymbolTableCollection &symbols,
                                WriteFreeCache &wf, ParamSummaryCache &cache,
                                unsigned depth) {
  if (fn && fn.isDeclaration() && !fn.getAliasee()) {
    auto stamped =
        fn->getAttrOfType<mlir::DenseI32ArrayAttr>(kReadOnlyNoCaptureAttrName);
    return stamped && llvm::is_contained(stamped.asArrayRef(), int(operand));
  }
  if (fn && !isExactDefinition(fn))
    return false;
  // The entry block can carry fewer arguments than the call has operands
  // (variadic and unprototyped callees).
  fn = fn ? resolveAlias(fn, symbols) : fn;
  if (!fn || fn.isDeclaration() || !isExactDefinition(fn) ||
      operand >= fn.getFunctionBody().front().getNumArguments())
    return false;
  auto key = std::make_tuple(fn.getOperation(), operand, depth);
  if (auto it = cache.find(key); it != cache.end())
    return it->second;
  if (depth == 0)
    return false;

  // Values that may carry a pointer into the object (or into memory it owns,
  // such as the string's heap buffer): the argument, and pointer or record
  // results of anything that uses one (begin() returns an iterator record
  // holding such a pointer). A local slot that receives one is a holder:
  // loads from it are derived, and its address handed to a call lets the
  // callee reach the pointer, so such a call is checked like one taking a
  // derived pointer. Writing into a holder (moving an iterator) writes no
  // part of the object.
  llvm::DenseSet<mlir::Value> derived{
      fn.getFunctionBody().front().getArgument(operand)};
  llvm::DenseSet<mlir::Operation *> holders;
  auto isLocalSlot = [&](mlir::Value addr) -> cir::AllocaOp {
    return traceToLocalAlloca(addr, fn);
  };
  auto isHolderAddr = [&](mlir::Value v) {
    auto a = isLocalSlot(v);
    return a && holders.count(a);
  };
  auto carries = [&](mlir::Value v) {
    return derived.count(v) || isHolderAddr(v);
  };
  auto mayCarryPointer = [](mlir::Type t) {
    return mlir::isa<cir::PointerType, cir::RecordType, cir::ArrayType>(t);
  };
  // Grow both sets until neither changes: a chain can run against the walk
  // order, so one walk can miss what a later op adds.
  for (bool changed = true; changed;) {
    size_t before = derived.size() + holders.size();
    fn.walk([&](mlir::Operation *op) {
      if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (carries(store.getValue()))
          if (auto slot = isLocalSlot(store.getAddr()))
            holders.insert(slot);
        return;
      }
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
        if (carries(copy.getSrc()))
          if (auto slot = isLocalSlot(copy.getDst()))
            holders.insert(slot);
        return;
      }
      if (auto mc = mlir::dyn_cast<cir::MemCpyOp>(op)) {
        if (carries(mc.getSrc()))
          if (auto slot = isLocalSlot(mc.getDst()))
            holders.insert(slot);
        return;
      }
      if (auto mci = mlir::dyn_cast<cir::MemCpyInlineOp>(op)) {
        if (carries(mci.getSrc()))
          if (auto slot = isLocalSlot(mci.getDst()))
            holders.insert(slot);
        return;
      }
      if (auto mm = mlir::dyn_cast<cir::MemMoveOp>(op)) {
        if (carries(mm.getSrc()))
          if (auto slot = isLocalSlot(mm.getDst()))
            holders.insert(slot);
        return;
      }
      if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (isHolderAddr(load.getAddr()) || derived.count(load.getAddr()))
          if (mayCarryPointer(load.getResult().getType()))
            derived.insert(load.getResult());
        return;
      }
      if (auto yield = mlir::dyn_cast<cir::YieldOp>(op)) {
        mlir::Operation *parent = op->getParentOp();
        for (auto [i, v] : llvm::enumerate(yield.getOperands()))
          if (carries(v) && i < parent->getNumResults())
            derived.insert(parent->getResult(i));
        return;
      }
      if (llvm::none_of(op->getOperands(), carries))
        return;
      for (mlir::Value r : op->getResults())
        if (mayCarryPointer(r.getType()))
          derived.insert(r);
    });
    changed = derived.size() + holders.size() != before;
  }

  bool ok = true;
  fn.walk([&](mlir::Operation *op) {
    if (!ok)
      return mlir::WalkResult::interrupt();
    if (synchronizes(op)) {
      ok = false;
      return mlir::WalkResult::advance();
    }
    if (llvm::none_of(op->getOperands(), carries) || isAutoInitFill(op))
      return mlir::WalkResult::advance();
    // A pointer into the object made an integer can be kept or turned back
    // into a pointer that the walk does not follow.
    if (auto cast = mlir::dyn_cast<cir::CastOp>(op);
        cast && cast.getKind() == cir::CastKind::ptr_to_int) {
      ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      // Writing into the object, or storing what reaches it outside a local
      // slot.
      if (derived.count(store.getAddr()) ||
          (carries(store.getValue()) && !isLocalSlot(store.getAddr())))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
      if (derived.count(copy.getDst()) ||
          (carries(copy.getSrc()) && !isLocalSlot(copy.getDst())))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto mc = mlir::dyn_cast<cir::MemCpyOp>(op)) {
      if (!isLocalSlot(mc.getDst()) &&
          (derived.count(mc.getDst()) || carries(mc.getSrc())))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto mci = mlir::dyn_cast<cir::MemCpyInlineOp>(op)) {
      if (mci.getIsVolatile() ||
          (!isLocalSlot(mci.getDst()) &&
           (derived.count(mci.getDst()) || carries(mci.getSrc()))))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto mm = mlir::dyn_cast<cir::MemMoveOp>(op)) {
      if (!isLocalSlot(mm.getDst()) &&
          (derived.count(mm.getDst()) || carries(mm.getSrc())))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto ms = mlir::dyn_cast<cir::MemSetOp>(op)) {
      if (!isLocalSlot(ms.getDst()))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto msi = mlir::dyn_cast<cir::MemSetInlineOp>(op)) {
      if (msi.getIsVolatile() || !isLocalSlot(msi.getDst()))
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (mlir::isa<cir::GetElementOp>(op))
      return mlir::WalkResult::advance();
    if (mlir::isa<cir::LoadOp>(op))
      return mlir::WalkResult::advance();
    if (mlir::isa<cir::ReturnOp>(op)) {
      ok = false; // The caller would hold a pointer into the object.
      return mlir::WalkResult::advance();
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (call.isIndirect()) {
        ok = false;
        return mlir::WalkResult::advance();
      }
      auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
          call, call.getCalleeAttr());
      auto info = classifyStdCall(call, symbols);
      for (auto [i, v] : llvm::enumerate(call.getArgOperands())) {
        if (!carries(v))
          continue;
        if (info) {
          const StdMemberTraits &t = getTraits(info->family, info->member);
          bool asObject = i == info->objectOperand;
          const LibraryModel *model = getModel(info->family);
          bool asSource = info->otherObjectOperand &&
                          i == *info->otherObjectOperand &&
                          (getKind(info->family) == StdKind::Iterator ||
                           (model && model->readsSourceOnly(*info)));
          // Library members that do not change the object; what they return
          // is derived and checked like anything else. ++, --, +=, -= change
          // only the iterator they are called on: skipped when that iterator
          // is a local holder, checked when it may be part of the object.
          bool movesIterator = info->member == StdMember::IterInc ||
                               info->member == StdMember::IterDec ||
                               info->member == StdMember::IterAdvance ||
                               info->member == StdMember::IterRetreat;
          if ((asObject && !t.mutatesHeader && !t.constructs && !t.destroys &&
               info->member != StdMember::MutateOther &&
               (!movesIterator || isHolderAddr(v))) ||
              asSource)
            continue;
        }
        if (isIdentityCall(call, symbols))
          continue;
        if (isKnownReadOnlyLibcDecl(callee, fn, i))
          continue;
        if (!isReadOnlyNoCaptureOperand(callee, i, symbols, wf, cache,
                                        depth - 1)) {
          ok = false;
          break;
        }
      }
      return mlir::WalkResult::advance();
    }
    if (op->getNumRegions() == 0 && !mlir::isMemoryEffectFree(op) &&
        !mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::PrefetchOp,
                   cir::AssumeOp, cir::AssumeAlignedOp, cir::AssumeSepStorageOp,
                   cir::AssumeDereferenceableOp, cir::ExpectOp>(op) &&
        !isPureLLVMIntrinsic(op) && !isPureReadnoneAsm(op)) {
      if (auto mem = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
        llvm::SmallVector<mlir::MemoryEffects::EffectInstance> effects;
        mem.getEffects(effects);
        if (llvm::all_of(effects, [](const auto &e) {
              return mlir::isa<mlir::MemoryEffects::Read>(e.getEffect());
            }))
          return mlir::WalkResult::advance();
      }
      ok = false;
    }
    return mlir::WalkResult::advance();
  });
  cache[key] = ok;
  return ok;
}

bool isVerifiedObserver(const StdCallInfo &info,
                        mlir::SymbolTableCollection &symbols,
                        WriteFreeCache &cache) {
  if (!getTraits(info.family, info.member).observer)
    return false;
  if (info.call.getException() || !info.call.getCleanup().empty())
    return false;
  return isWriteFreeFunction(info.callee, symbols, cache);
}

} // namespace cir::stdlib
