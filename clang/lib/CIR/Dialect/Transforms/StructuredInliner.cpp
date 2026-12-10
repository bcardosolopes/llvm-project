//===- StructuredInliner.cpp - Inline small callees on structured CIR -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Inlines small callees into their callers on structured CIR, before the
// passes that read structured loops and containers. A callee's body is cloned
// into a `cir.scope` at the call, which yields the returned value. A local of
// the callee that is stored once, before every read, and never has its
// address taken, such as a parameter slot, is replaced by the stored value,
// and a scope left without locals is merged into the enclosing block. The
// caller then sees the callee's loads and addresses as its own.
//
// CIRInliner.cpp inlines on flat CIR through MLIR's inliner interface. This
// pass does not register that interface.
//
//===----------------------------------------------------------------------===//

#include "StructuredInliner.h"
#include "LoopContainerAdapter.h"
#include "PassDetail.h"
#include "StdHelpers.h"
#include "StdLibrary.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/AutoVarInit.h"

#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"

#include "mlir/Analysis/CallGraph.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/Iterators.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Pass/PassRegistry.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SCCIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Support/CommandLine.h"

#include <cstdlib>
#include <functional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_STRUCTUREDINLINER
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

static llvm::cl::opt<bool> clStructuredInline(
    "clangir-structured-inline", llvm::cl::Hidden,
    llvm::cl::desc("Inline small callees on structured ClangIR before the "
                   "loop and container passes"));

static llvm::cl::opt<unsigned> clStructuredInlineThreshold(
    "clangir-structured-inline-threshold", llvm::cl::Hidden, llvm::cl::init(10),
    llvm::cl::desc("Largest weighted callee size that "
                   "-clangir-structured-inline inlines"));

static llvm::cl::opt<cir::StructuredInlinePolicy> clStructuredInlinePolicy(
    "clangir-structured-inline-policy", llvm::cl::Hidden,
    llvm::cl::desc("Which calls -clangir-structured-inline inlines"),
    llvm::cl::init(cir::StructuredInlinePolicy::Fires),
    llvm::cl::values(
        clEnumValN(cir::StructuredInlinePolicy::Fires, "fires",
                   "the calls of a loop that the loop pass then changes "
                   "(the default; needs -clangir-loop-opt)"),
        clEnumValN(cir::StructuredInlinePolicy::Loops, "loops",
                   "every call inside a loop"),
        clEnumValN(cir::StructuredInlinePolicy::All, "all", "every call"),
        clEnumValN(cir::StructuredInlinePolicy::SlotA, "slot-a",
                   "the compile's inliner of a link-time compile (see "
                   "cir-structured-inline's `policy=slot-a`), here run in "
                   "this pipeline")));

static llvm::cl::opt<bool> clStructuredInlineRemarks(
    "clangir-structured-inline-remarks", llvm::cl::Hidden,
    llvm::cl::desc("Emit a remark for each call -clangir-structured-inline "
                   "inlines"));

static llvm::cl::opt<bool> clFreeAutoVarInit(
    "cir-inline-free-auto-var-init", llvm::cl::Hidden, llvm::cl::init(false),
    llvm::cl::desc("The slot (a) inliner does not count in a callee's size "
                   "the fill of -ftrivial-auto-var-init into a local that "
                   "only loads, stores and copies use: LLVM's SROA removes "
                   "such a fill before LLVM sizes the callee"));

static llvm::cl::opt<bool> clForwardAutoVarInit(
    "cir-inline-forward-auto-var-init", llvm::cl::Hidden, llvm::cl::init(false),
    llvm::cl::desc("The slot (a) inliner reads the fill of "
                   "-ftrivial-auto-var-init as the initial value of a local "
                   "of an inlined body: a local that the fill and then one "
                   "store write before every load is forwarded as a local "
                   "stored once"));

bool cir::isInterposableDefinition(cir::FuncOp func) {
  switch (func.getLinkage()) {
  case cir::GlobalLinkageKind::LinkOnceAnyLinkage:
  case cir::GlobalLinkageKind::WeakAnyLinkage:
  case cir::GlobalLinkageKind::ExternalWeakLinkage:
  case cir::GlobalLinkageKind::CommonLinkage:
    return true;
  case cir::GlobalLinkageKind::InternalLinkage:
  case cir::GlobalLinkageKind::PrivateLinkage:
    return false;
  default:
    break;
  }
  if (func.getDsoLocal())
    return false;
  auto module = func->getParentOfType<mlir::ModuleOp>();
  return module && module->hasAttr("cir.semantic_interposition");
}

namespace {

/// The weight of a call in a callee's size: the call and its operands.
constexpr unsigned kCallWeight = 3;

bool hasExtraAttr(mlir::Operation *op, llvm::StringRef name) {
  auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  return extra && extra.getElements().contains(name);
}

using cir::eraseWithDebugUses;
using cir::hasNoNonDebugUses;
using cir::hasOneNonDebugUse;
using cir::isDebugOp;
using cir::isNotDebugOp;
using cir::nonDebugUsers;
using cir::poisonAtEntry;
using cir::releaseDebugUses;

/// Whether `op` at most reads memory, as wouldOpBeTriviallyDead asks: a
/// volatile load also writes.
bool onlyReads(mlir::Operation *op) {
  if (mlir::isMemoryEffectFree(op))
    return true;
  auto iface = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op);
  if (!iface)
    return false;
  llvm::SmallVector<mlir::MemoryEffects::EffectInstance> effects;
  iface.getEffects(effects);
  return llvm::all_of(effects, [](const auto &effect) {
    return mlir::isa<mlir::MemoryEffects::Read>(effect.getEffect());
  });
}

/// Whether `op` is there only with -g: a debug op, an op mem2reg made only
/// for debug values (`cir.debug_only_value`, a copy's load), or the poison a
/// released debug value holds. A read the code does not use is not one of
/// them although only a debug value may use it: without -g the same read is
/// there, unused, and the pass has to treat both alike.
bool isDebugOnly(mlir::Operation *op) {
  if (isDebugOp(op) || op->hasAttr("cir.debug_only_value"))
    return true;
  auto constant = mlir::dyn_cast<cir::ConstantOp>(op);
  return constant && mlir::isa<cir::PoisonAttr>(constant.getValue()) &&
         !op->use_empty() && // debug-uses: has uses, and all are debug ops
         hasNoNonDebugUses(op);
}

/// Whether `callee` may run inside `caller` as far as the target is concerned:
/// every feature it enables is enabled in the caller too, and the same
/// target-cpu.
bool targetCompatible(cir::FuncOp caller, cir::FuncOp callee) {
  // CallConvLowering runs after structured inlining and picks indirect-call /
  // va_arg ABIs from the enclosing function's cir.lang (e.g. empty-record
  // argument passing and strict-return noundef differ between C and C++) and
  // cir.clang_abi_compat. Never inline across differing per-function cir.lang
  // or cir.clang_abi_compat attributes.
  if (caller->getAttr(cir::CIRDialect::getSourceLanguageAttrName()) !=
      callee->getAttr(cir::CIRDialect::getSourceLanguageAttrName()))
    return false;
  if (caller->getAttr("cir.clang_abi_compat") !=
      callee->getAttr("cir.clang_abi_compat"))
    return false;
  auto attr = [](cir::FuncOp func, llvm::StringRef name) -> mlir::StringAttr {
    auto extra = func.getExtraAttrs();
    if (!extra)
      return {};
    return extra->getElements().getAs<mlir::StringAttr>(name);
  };
  if (mlir::StringAttr calleeCPU = attr(callee, "target-cpu"))
    if (calleeCPU != attr(caller, "target-cpu"))
      return false;
  mlir::StringAttr calleeFeatures = attr(callee, "target-features");
  mlir::StringAttr callerFeatures = attr(caller, "target-features");
  if (!calleeFeatures || calleeFeatures == callerFeatures)
    return true;
  llvm::SmallVector<llvm::StringRef> enabled;
  if (callerFeatures)
    callerFeatures.getValue().split(enabled, ',', /*MaxSplit=*/-1,
                                    /*KeepEmpty=*/false);
  llvm::SmallVector<llvm::StringRef> needed;
  calleeFeatures.getValue().split(needed, ',', /*MaxSplit=*/-1,
                                  /*KeepEmpty=*/false);
  // The instruction set must match exactly, as in LLVM's ARM inliner
  // (ARMTTIImpl::areInlineCompatible): an ARM callee's code, inline asm
  // included, cannot run inside a Thumb function, nor the reverse. A module
  // links ARM and Thumb units of one library (see cir-link's cir.triple rule).
  for (llvm::StringRef mode : {"+thumb-mode", "-thumb-mode"})
    if (llvm::is_contained(needed, mode) && !llvm::is_contained(enabled, mode))
      return false;
  return llvm::all_of(needed, [&](llvm::StringRef feature) {
    return !feature.starts_with("+") || llvm::is_contained(enabled, feature);
  });
}

/// Whether a function of namespace std may be inlined. Only the comparisons
/// and std::unique_ptr accessors that loops call qualify; the members of the
/// containers stay calls, which the loop and container passes recognize by
/// name.
bool stdCalleeAllowed(llvm::StringRef mangled) {
  llvm::ItaniumPartialDemangler demangler;
  std::string name = mangled.str();
  if (demangler.partialDemangle(name.c_str()))
    return true;
  size_t size = 0;
  char *contextBuf = demangler.getFunctionDeclContextName(nullptr, &size);
  char *baseBuf = demangler.getFunctionBaseName(nullptr, &size);
  std::string contextName = contextBuf ? contextBuf : "";
  std::string baseName = baseBuf ? baseBuf : "";
  std::free(contextBuf);
  std::free(baseBuf);
  llvm::StringRef context(contextName);
  if (!context.consume_front("std"))
    return true;
  if (!context.empty() && !context.consume_front("::"))
    return true;
  cir::consumeLibcxxInlineNamespace(context);
  llvm::StringRef base(baseName);
  llvm::StringRef cls =
      context.take_until([](char c) { return c == '<' || c == ':'; });
  if (cls.empty())
    return llvm::StringSwitch<bool>(base)
        .Cases("max", "min", "abs", "clamp", true)
        .Cases("addressof", "__to_address", "move", "forward", true)
        .Default(false);
  if (llvm::is_contained(
          {"__less", "__greater", "__equal_to", "less", "greater", "equal_to"},
          cls))
    return base == "operator()";
  if (cls == "unique_ptr")
    return llvm::StringSwitch<bool>(base)
        .Cases("get", "operator[]", "operator*", "operator->", true)
        .Default(false);
  return false;
}

/// Ops that keep a callee from being inlined: exception handling and
/// cleanups, which this pass does not map onto the call site; varargs and
/// stack manipulation; control flow out of the structure; function-local
/// static initialization; the vtable and class-information ops that
/// devirtualization keys on; and the return and frame address, which name
/// the callee's frame.
bool isUnsupportedInCallee(mlir::Operation *op) {
  if (mlir::isa<cir::TryOp, cir::ThrowOp, cir::CleanupScopeOp, cir::GotoOp,
                cir::LabelOp, cir::IndirectBrOp, cir::BlockAddressOp,
                cir::AwaitOp, cir::LocalStaticInitOp, cir::VAStartOp,
                cir::VAEndOp, cir::VACopyOp, cir::VAArgOp, cir::StackSaveOp,
                cir::StackRestoreOp, cir::EhSetjmpOp, cir::EhLongjmpOp,
                cir::VTableAddrPointOp, cir::VTableGetVPtrOp,
                cir::VTableGetVirtualFnAddrOp, cir::VTTAddrPointOp,
                cir::DynamicCastOp, cir::ReturnAddrOp, cir::FrameAddrOp,
                cir::AddrOfReturnAddrOp>(op))
    return true;
  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op))
    return static_cast<bool>(alloca.getDynAllocSize());
  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op))
    return !scope.getCleanupRegion().empty();
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return !call.getCleanup().empty() || call.getMustTail() ||
           hasExtraAttr(op, "returns_twice");
  return false;
}

/// Whether only loads and stores of it, copies into and out of it, the
/// member addresses of it that only those use, lifetime markers and debug
/// ops use `addr`, but for the use `except`.
bool onlyAccessed(mlir::Value addr, mlir::OpOperand *except) {
  auto uses = addr.getUses(); // debug-uses: debug users pass below
  for (mlir::OpOperand &use : uses) {
    mlir::Operation *user = use.getOwner();
    if (&use == except || isDebugOp(user) ||
        mlir::isa<cir::LoadOp, cir::CopyOp, cir::LifetimeStartOp,
                  cir::LifetimeEndOp>(user))
      continue;
    if (auto st = mlir::dyn_cast<cir::StoreOp>(user);
        st && st.getAddr() == addr && st.getValue() != addr)
      continue;
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(user);
        member && onlyAccessed(member.getResult(), nullptr))
      continue;
    return false;
  }
  return true;
}

/// With -cir-inline-free-auto-var-init, whether `op` is the memset fill of
/// -ftrivial-auto-var-init, or the bitcast it fills through, into a local
/// that `onlyAccessed` holds for.
bool isFreeAutoVarInit(mlir::Operation *op) {
  if (!clFreeAutoVarInit)
    return false;
  mlir::OpOperand *use = nullptr;
  if (mlir::isa<cir::CastOp>(op)) {
    use = &op->getOpOperand(0);
  } else if (auto memset = mlir::dyn_cast<cir::MemSetOp>(op)) {
    if (auto cast = memset.getDst().getDefiningOp<cir::CastOp>())
      use = &cast->getOpOperand(0);
  }
  if (!use)
    return false;
  cir::AutoVarInitWrite fill = cir::getAutoVarInit(*use);
  return fill && (fill.write == op || fill.cast == op) &&
         onlyAccessed(use->get(), use);
}

/// A load or store of one of the function's own locals, which the parameter
/// and return-value slots are: free once inlined, when forwarding removes it
/// or later promotion does. Also the fill that `isFreeAutoVarInit` takes as
/// free.
bool isLocalSlotAccess(mlir::Operation *op) {
  mlir::Value addr;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
    addr = ld.getAddr();
  else if (auto st = mlir::dyn_cast<cir::StoreOp>(op))
    addr = st.getAddr();
  if (addr && addr.getDefiningOp<cir::AllocaOp>())
    return true;
  return isFreeAutoVarInit(op);
}

/// Address arithmetic that LLVM's inline cost counts as free, since it
/// folds into the access that uses it: member and element addresses with
/// constant indices, non-null base-class addresses, and casts that change
/// no bits.
bool isFreeAddressing(mlir::Operation *op) {
  auto constant = [](mlir::Value v) {
    return static_cast<bool>(v.getDefiningOp<cir::ConstantOp>());
  };
  if (mlir::isa<cir::GetMemberOp>(op))
    return true;
  if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(op))
    return base.getAssumeNotNull();
  if (auto element = mlir::dyn_cast<cir::GetElementOp>(op))
    return constant(element.getIndex());
  if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(op))
    return constant(stride.getStride());
  if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
    switch (cast.getKind()) {
    case cir::CastKind::bitcast:
    case cir::CastKind::integral:
    case cir::CastKind::array_to_ptrdecay:
    case cir::CastKind::address_space:
      return true;
    default:
      return false;
    }
  }
  return false;
}

/// Whether `call` is a call of one of ClangIR's own lowering stubs
/// (`__cir_virtual_memptr_slot_load`, `__cir_type_test`, the `__cir_ubsan_*`
/// handlers): the conversion rewrites them into intrinsics or runtime calls
/// that do not unwind, and handles only the plain call form.
bool callsLoweringStub(cir::CallOp call) {
  std::optional<llvm::StringRef> callee = call.getCallee();
  return callee && callee->starts_with("__cir_");
}

struct CalleeInfo {
  bool inlinable = false;
  /// Some call in the body may throw.
  bool mayThrow = false;
};

CalleeInfo analyzeCallee(cir::FuncOp callee, unsigned threshold) {
  CalleeInfo info;
  if (callee.isDeclaration() || callee.getAliasee() || callee.getCoroutine() ||
      callee.getOptNone() ||
      callee.getInlineKind() == cir::InlineKind::NoInline ||
      callee.getFunctionType().isVarArg() ||
      hasExtraAttr(callee, "returns_twice"))
    return info;
  // A definition that the dynamic linker may replace is not the body that
  // runs.
  if (cir::isInterposableDefinition(callee))
    return info;
  for (mlir::NamedAttribute attr : callee->getDiscardableAttrs())
    if (attr.getName().getValue().starts_with("cir.class_info"))
      return info;
  // By-value arguments need the copy the callee would have made.
  if (mlir::ArrayAttr argAttrs = callee.getArgAttrsAttr())
    for (auto dict : argAttrs.getAsRange<mlir::DictionaryAttr>())
      if (dict && (dict.contains("cir.byval") || dict.contains("cir.inalloca")))
        return info;
  mlir::Region &body = callee.getBody();
  if (!body.hasOneBlock())
    return info;
  mlir::Block &entry = body.front();
  for (mlir::BlockArgument arg : entry.getArguments())
    if (mlir::isa<cir::RecordType>(arg.getType()))
      return info;
  auto ret = mlir::dyn_cast<cir::ReturnOp>(entry.getTerminator());
  if (!ret)
    return info;
  for (mlir::Value v : ret.getOperands())
    if (mlir::isa<cir::RecordType>(v.getType()))
      return info;
  bool nothrow = hasExtraAttr(callee, "nothrow");
  unsigned size = 0;
  bool ok = true;
  body.walk([&](mlir::Operation *op) {
    // A return inside a nested region would return from the caller.
    if (op != ret.getOperation() && mlir::isa<cir::ReturnOp>(op))
      ok = false;
    if (isUnsupportedInCallee(op))
      ok = false;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (!call.getNothrow() && !callsLoweringStub(call))
        info.mayThrow = true;
      if (call.getCallee() && *call.getCallee() == callee.getSymName())
        ok = false;
      size += 3;
    } else if (!mlir::isa<cir::ConstantOp, cir::AllocaOp, cir::LifetimeStartOp,
                          cir::LifetimeEndOp, cir::ReturnOp, cir::YieldOp,
                          cir::ScopeOp>(op) &&
               !isLocalSlotAccess(op) && !isDebugOp(op)) {
      ++size;
    }
  });
  // Inlined into a caller, a noexcept callee's throwing call would unwind
  // past the point where the callee would have called std::terminate.
  if (!ok || size > threshold || (nothrow && info.mayThrow))
    return info;
  info.inlinable = true;
  return info;
}

bool inlinableAt(cir::CallOp call, cir::FuncOp caller, cir::FuncOp callee,
                 const CalleeInfo &info) {
  if (!info.inlinable || callee == caller || caller.getOptNone())
    return false;
  if (hasExtraAttr(call, "noinline") || call.getMustTail() ||
      !call.getCleanup().empty() ||
      callee.getCallingConv() != call.getCallingConv() ||
      !targetCompatible(caller, callee))
    return false;
  mlir::Block &entry = callee.getBody().front();
  if (entry.getNumArguments() != call.getArgOperands().size())
    return false;
  for (auto [arg, operand] :
       llvm::zip(entry.getArguments(), call.getArgOperands()))
    if (arg.getType() != operand.getType())
      return false;
  if (call.getNumResults() !=
      mlir::cast<cir::ReturnOp>(entry.getTerminator()).getNumOperands())
    return false;
  // A throwing call moved into a `try` would need the handlers and cleanups
  // mapped onto it.
  if (info.mayThrow && call->getParentOfType<cir::TryOp>())
    return false;
  if (cir::loopopt::classifyContainerCall(call) ||
      cir::loopopt::classifyWrapIterCall(call) ||
      cir::loopopt::isContainerLifetimeCall(call))
    return false;
  return stdCalleeAllowed(callee.getSymName());
}

/// Replace each local of `block` that is stored once, before every load, and
/// used only by those loads and lifetime markers by the stored value. A local
/// that holds a record or an array stays: its value would go from one call
/// to the next as a whole, and when the first returns it through memory and
/// the second takes it through memory, the conversion writes the result into
/// the argument's temporary before that temporary's lifetime starts, and
/// LLVM deletes the write. With -cir-inline-forward-auto-var-init, the fill
/// of -ftrivial-auto-var-init before the store does not count as a store:
/// no load reads it.
void forwardSingleStoreLocals(mlir::Block &block) {
  llvm::SmallVector<cir::AllocaOp> allocas(block.getOps<cir::AllocaOp>());
  for (cir::AllocaOp alloca : allocas) {
    cir::StoreOp store;
    mlir::Operation *fill = nullptr;
    mlir::Value fillValue;
    llvm::SmallVector<cir::LoadOp> loads;
    llvm::SmallVector<mlir::Operation *> markers;
    bool ok = true;
    auto uses = alloca->getUses(); // debug-uses: debug users pass below
    for (mlir::OpOperand &use : uses) {
      mlir::Operation *user = use.getOwner();
      if (clForwardAutoVarInit) {
        cir::AutoVarInitWrite init = cir::getAutoVarInit(use);
        if (init && !init.isMemSet()) {
          ok = ok && !fill;
          fill = init.write;
          fillValue = init.value;
          continue;
        }
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(user);
          st && st.getAddr() == alloca.getResult() &&
          st.getValue() != alloca.getResult()) {
        ok = ok && !store;
        store = st;
      } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(user);
                 ld && !ld.getIsVolatile() && !ld.getMemOrder()) {
        loads.push_back(ld);
      } else if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) {
        markers.push_back(user);
      } else if (!isDebugOp(user)) {
        ok = false;
      }
    }
    // Without another store, the fill is the one store.
    mlir::Operation *writer = store ? store.getOperation() : fill;
    mlir::Value value = store ? store.getValue() : fillValue;
    if (!store)
      fill = nullptr;
    if (!ok || !writer ||
        (store && (store.getIsVolatile() || store.getMemOrder())) ||
        writer->getBlock() != &block ||
        mlir::isa<cir::RecordType, cir::ArrayType>(value.getType()))
      continue;
    if (fill && (fill->getBlock() != &block || !fill->isBeforeInBlock(writer)))
      continue;
    for (cir::LoadOp ld : loads) {
      mlir::Operation *ancestor = block.findAncestorOpInBlock(*ld);
      if (!ancestor || ancestor == writer ||
          !writer->isBeforeInBlock(ancestor) ||
          ld.getType() != value.getType()) {
        ok = false;
        break;
      }
    }
    if (!ok)
      continue;
    for (cir::LoadOp ld : loads) {
      ld.getResult().replaceAllUsesWith(value);
      ld.erase();
    }
    for (mlir::Operation *marker : markers)
      marker->erase();
    writer->erase();
    if (fill)
      fill->erase();
    eraseWithDebugUses(alloca);
  }
}

/// Replace each `cir.select` in `region` whose condition is a constant by the
/// value it picks. A constant argument makes such selects, and nothing after
/// this pass folds them; the lowering to the LLVM dialect cannot fold one
/// once the constant is converted.
void foldConstantSelects(mlir::Region &region) {
  llvm::SmallVector<cir::SelectOp> selects;
  region.walk([&](cir::SelectOp sel) { selects.push_back(sel); });
  for (cir::SelectOp sel : selects) {
    auto cond = sel.getCondition().getDefiningOp<cir::ConstantOp>();
    auto value =
        cond ? mlir::dyn_cast<cir::BoolAttr>(cond.getValue()) : cir::BoolAttr();
    if (!value)
      continue;
    sel.getResult().replaceAllUsesWith(value.getValue() ? sel.getTrueValue()
                                                        : sel.getFalseValue());
    sel.erase();
  }
}

/// Merge a scope that declares no local into the enclosing block.
void mergeScopeWithoutLocals(cir::ScopeOp scope) {
  mlir::Region &region = scope.getScopeRegion();
  if (!region.hasOneBlock() || !scope.getCleanupRegion().empty())
    return;
  mlir::Block &block = region.front();
  if (!block.getOps<cir::AllocaOp>().empty())
    return;
  auto yield = mlir::dyn_cast<cir::YieldOp>(block.getTerminator());
  if (!yield)
    return;
  mlir::Value result = yield.getNumOperands() ? yield.getOperand(0) : nullptr;
  scope->getBlock()->getOperations().splice(
      scope->getIterator(), block.getOperations(), block.begin(),
      yield->getIterator());
  if (result)
    scope->getResult(0).replaceAllUsesWith(result);
  scope.erase();
}

void inlineCall(cir::CallOp call, cir::FuncOp callee) {
  mlir::OpBuilder builder(call);
  mlir::Location loc = call.getLoc();
  mlir::Block &entry = callee.getBody().front();
  auto ret = mlir::cast<cir::ReturnOp>(entry.getTerminator());
  mlir::IRMapping mapping;
  for (auto [arg, operand] :
       llvm::zip(entry.getArguments(), call.getArgOperands()))
    mapping.map(arg, operand);
  auto cloneBody = [&](mlir::OpBuilder &b) {
    for (mlir::Operation &op : entry.without_terminator())
      b.clone(op, mapping);
  };
  cir::ScopeOp scope;
  if (call.getNumResults()) {
    scope = cir::ScopeOp::create(
        builder, loc,
        [&](mlir::OpBuilder &b, mlir::Type &yieldType, mlir::Location l) {
          cloneBody(b);
          mlir::Value value = mapping.lookupOrDefault(ret.getOperand(0));
          yieldType = value.getType();
          cir::YieldOp::create(b, l, mlir::ValueRange{value});
        });
    call->getResult(0).replaceAllUsesWith(scope->getResult(0));
  } else {
    scope = cir::ScopeOp::create(builder, loc,
                                 [&](mlir::OpBuilder &b, mlir::Location l) {
                                   cloneBody(b);
                                   cir::YieldOp::create(b, l);
                                 });
  }
  call.erase();
  // The inlined ops take the call's location, which is not in the callee's
  // scope, so the callee's debug values would not verify: they go, and so
  // do the variables recorded on its allocas, which a later mem2reg would
  // declare in the caller.
  scope->walk([](mlir::Operation *op) {
    if (isDebugOp(op)) {
      op->erase();
      return;
    }
    llvm::SmallVector<mlir::StringAttr> names;
    for (mlir::NamedAttribute attr : op->getDiscardableAttrs())
      if (attr.getName().getValue().starts_with("cir.debug_local") ||
          attr.getName().getValue() == "cir.debug_more_locals")
        names.push_back(attr.getName());
    for (mlir::StringAttr name : names)
      op->removeDiscardableAttr(name);
  });
  scope->walk([&](mlir::Operation *op) { op->setLoc(loc); });
  // The callee's return slot is an ordinary local of the caller; kept as a
  // return slot, lowering would take it for the caller's own.
  scope->walk([](cir::AllocaOp alloca) { alloca.setReturnSlot(false); });
  forwardSingleStoreLocals(scope.getScopeRegion().front());
  foldConstantSelects(scope.getScopeRegion());
  mergeScopeWithoutLocals(scope);
}

//===----------------------------------------------------------------------===//
// The compile's inliner: policy `slot-a`
//===----------------------------------------------------------------------===//
//
// With `policy=slot-a` the pass is the per-unit inliner of a link-time
// compile. It runs on the structured CIR a compile writes, bottom-up over the
// call graph, and inlines the calls to always_inline callees, to callees of at
// most `threshold` weighted size, to discardable callees with one use, and to
// discardable callees that inlining every call deletes at no cost in size.
// Unlike the loop policies it takes callees that pass or return records by
// value, callees that return from nested regions (always_inline ones and
// ones with one use), and callees that hold exception handling, and the
// inlined code keeps its callee's debug scope, as on flat CIR.

namespace slota {

struct Config {
  unsigned threshold = 10;
  unsigned optSizeThreshold = 6;
  unsigned minSizeThreshold = 4;
  unsigned maxCallerSize = 20000;
  /// A caller past `maxCallerSize` still takes a callee that is no bigger
  /// than the call it replaces (`no-growth-past-cap`).
  bool noGrowthPastCap = false;
  bool keepStdCalls = true;
  bool keepStdCallsByName = false;
  bool inlineClassOps = false;
  bool freeAddressing = true;
  bool remarks = false;
  std::string singleUse = "local";
  /// Run on each function of an SCC once the calls in it are inlined, before
  /// any caller sizes it (`simplify-pipeline`).
  std::function<void(cir::FuncOp)> simplify;
  std::string nestedReturns = "only-use";
  bool deadCallee = false;
  bool castPointerArgs = false;
  /// Weigh calls as LLVM's inline cost does (`call-accounting=llvm`): a
  /// call in a callee weighs `callWeight`, the call the inlining removes
  /// is credited the same, and a `minsize` caller takes callees up to
  /// `kLlvmMinSizeThreshold`.
  bool llvmCallAccounting = false;
  /// With LLVM's accounting, apply it to `minsize` callers only and the
  /// flat rule to the others (`call-accounting=llvm-minsize`).
  bool llvmCallAccountingMinSizeOnly = false;
  /// Inline an always_inline callee called in a cleanup too, as clang's
  /// AlwaysInliner does (`always-inline-cleanups`).
  bool alwaysInlineCleanups = false;
  bool cleanupCalls = false;
  bool sccCalls = false;
  /// Size a callee under the call's constant arguments, and consider again
  /// a call an inlined body brings that takes one (`const-args`).
  bool constArgs = false;
};

/// LLVM's `-Oz` inline threshold, 5, in units of one `InstrCost`.
constexpr unsigned kLlvmMinSizeThreshold = 1;

/// The weight of a call in a callee's weighted size. With LLVM's
/// accounting it is LLVM's cost of a call site in units of one
/// `InstrCost`: one per argument, one for the call and five for
/// `CallPenalty`; that is also what inlining the call saves.
unsigned callWeight(cir::CallOp call, bool llvmCallAccounting) {
  if (!llvmCallAccounting)
    return 3;
  return static_cast<unsigned>(call.getArgOperands().size()) + 6;
}

struct Counts {
  unsigned callsSeen = 0;
  unsigned alwaysInline = 0;
  unsigned trivial = 0;
  unsigned onlyUse = 0;
  unsigned deadCallee = 0;
  unsigned alwaysInlineKept = 0;
  unsigned recordArgsForwarded = 0;
  unsigned resultsInPlace = 0;
  unsigned nestedReturnBodies = 0;
  unsigned invokeSites = 0;
  unsigned dropped = 0;
  unsigned constArgSized = 0;
  unsigned constArgBrought = 0;
};

/// The functions GlobalDCE may delete from a unit once nothing references
/// them: local ones, and the ones every unit that uses them defines itself.
bool isDiscardable(cir::FuncOp func) {
  if (func.isDeclaration() || func.getGlobalCtorPriority() ||
      func.getGlobalDtorPriority())
    return false;
  switch (func.getLinkage()) {
  case cir::GlobalLinkageKind::InternalLinkage:
  case cir::GlobalLinkageKind::PrivateLinkage:
  case cir::GlobalLinkageKind::LinkOnceAnyLinkage:
  case cir::GlobalLinkageKind::LinkOnceODRLinkage:
  case cir::GlobalLinkageKind::AvailableExternallyLinkage:
    return true;
  default:
    return false;
  }
}

/// Whether the single-use rule takes `func`: `local` takes local functions,
/// as LLVM's inliner gives only them its last-call bonus; `hidden` also takes
/// hidden linkonce_odr and available_externally ones, as the flat-CIR
/// inliner does; `discardable` takes every function GlobalDCE may delete.
bool takesSingleUse(cir::FuncOp func, llvm::StringRef rule) {
  if (rule == "none" || func.isDeclaration() || func.getGlobalCtorPriority() ||
      func.getGlobalDtorPriority())
    return false;
  switch (func.getLinkage()) {
  case cir::GlobalLinkageKind::InternalLinkage:
  case cir::GlobalLinkageKind::PrivateLinkage:
    return true;
  case cir::GlobalLinkageKind::AvailableExternallyLinkage:
    return rule != "local";
  case cir::GlobalLinkageKind::LinkOnceODRLinkage:
    return rule == "discardable" ||
           (rule == "hidden" && func.getGlobalVisibilityAttr().getValue() ==
                                    cir::VisibilityKind::Hidden);
  default:
    return false;
  }
}

/// How a call passes a value of `type`, from the record facts CIRGen writes
/// on the module (`cir.record_abi`): `Address` for a record the Itanium ABI
/// passes by the address of a temporary the caller owns, which the callee
/// then uses as its parameter (a record that is not trivial for the purposes
/// of calls). A record the facts do not name is passed by value; without the
/// facts nothing is known.
enum class Passing { Value, Address, Unknown };

Passing passingOf(mlir::ModuleOp module, mlir::Type type) {
  auto record = mlir::dyn_cast<cir::RecordType>(type);
  if (!record)
    return Passing::Value;
  auto facts = module->getAttrOfType<mlir::DictionaryAttr>(
      cir::CIRDialect::getRecordABIFactsAttrName());
  if (!facts || !record.getName())
    return Passing::Unknown;
  auto bits = facts.getAs<mlir::IntegerAttr>(record.getName());
  if (!bits)
    return Passing::Value;
  // Destroyed in the callee is not an Itanium rule.
  if (bits.getInt() & 4)
    return Passing::Unknown;
  return bits.getInt() & 1 ? Passing::Address : Passing::Value;
}

/// Ops that keep a callee out of this policy. Exception handling, cleanups
/// and nested returns are mapped onto the call site; what stays refused names
/// the callee's frame, leaves the structure, or is what devirtualization and
/// the class tables key on.
bool isUnsupportedInSlotA(mlir::Operation *op, bool classOps) {
  if (mlir::isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp,
                cir::BlockAddressOp, cir::AwaitOp, cir::LocalStaticInitOp,
                cir::VAStartOp, cir::VAEndOp, cir::VACopyOp, cir::VAArgOp,
                cir::StackSaveOp, cir::StackRestoreOp, cir::EhSetjmpOp,
                cir::EhLongjmpOp, cir::ReturnAddrOp, cir::FrameAddrOp,
                cir::AddrOfReturnAddrOp>(op))
    return true;
  if (!classOps && mlir::isa<cir::VTableAddrPointOp, cir::VTableGetVPtrOp,
                             cir::VTableGetVirtualFnAddrOp, cir::VTTAddrPointOp,
                             cir::DynamicCastOp>(op))
    return true;
  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op))
    return static_cast<bool>(alloca.getDynAllocSize());
  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op))
    return !scope.getCleanupRegion().empty();
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return call.getMustTail() || hasExtraAttr(op, "returns_twice");
  return false;
}

/// Whether `op` is nested in a `cir.try` or `cir.cleanup.scope` below `root`.
bool isInsideEH(mlir::Operation *op, mlir::Operation *root) {
  for (mlir::Operation *parent = op->getParentOp(); parent && parent != root;
       parent = parent->getParentOp())
    if (mlir::isa<cir::TryOp, cir::CleanupScopeOp>(parent))
      return true;
  return false;
}

/// Whether `op` is in the body of a `cir.try` below `root`, so that what it
/// throws reaches that try's handlers.
bool isInTryBody(mlir::Operation *op, mlir::Operation *root) {
  for (mlir::Operation *child = op; child->getParentOp() != root;
       child = child->getParentOp())
    if (auto tryOp = mlir::dyn_cast<cir::TryOp>(child->getParentOp()))
      if (child->getParentRegion() == &tryOp.getTryRegion())
        return true;
  return false;
}

/// Whether `call` comes after a `__builtin_coro_end` in its block or in the
/// block of one of its parents: the tail of a coroutine's ramp, where CIRGen
/// destroys callee-destructed parameters. FlattenCFG gives every suspend the
/// block that holds the ramp's `coro.end` as its return, and finds it only
/// when it reaches `cir.return` without control flow; an inlined body there
/// makes it add a second `coro.end`, which CoroSplit rejects.
bool followsCoroEnd(mlir::Operation *call, mlir::Operation *func) {
  for (mlir::Operation *op = call; op && op != func; op = op->getParentOp())
    for (mlir::Operation *prev = op->getPrevNode(); // debug-ops: finds a call
         prev; prev = prev->getPrevNode())          // debug-ops: finds a call
      if (auto prevCall = mlir::dyn_cast<cir::CallOp>(prev))
        if (auto callee = prevCall.getCalleeAttr();
            callee && callee.getValue() == "__builtin_coro_end")
          return true;
  return false;
}

/// Whether a `cir.return` nested in the callee's body can become an exit of
/// the inlined body: it ends a region that a `cir.yield` or a `cir.break` can
/// end the same way, and every region between it and the body ends without a
/// value and is not a handler, a cleanup scope, a loop's condition or step, or
/// a ternary. A handler is left out because a return there has already ended
/// the catch, which a handler's normal exit may end again.
bool isExitableReturn(cir::ReturnOp ret, mlir::Block &entry) {
  for (mlir::Operation *op = ret; op->getBlock() != &entry;
       op = op->getParentOp()) {
    mlir::Block *block = op->getBlock();
    mlir::Operation *parent = op->getParentOp();
    mlir::Region *region = block->getParent();
    // A region whose blocks branch to each other, such as CIRGen's shared
    // return block of a constant `switch`, has no single end to guard.
    if (llvm::any_of(llvm::drop_begin(*region), [](mlir::Block &other) {
          return !other.hasNoPredecessors();
        }))
      return false;
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(parent)) {
      if (scope.getNumResults() || region != &scope.getScopeRegion())
        return false;
    } else if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent)) {
      if (region != &tryOp.getTryRegion())
        return false;
    } else if (auto loop = mlir::dyn_cast<cir::LoopOpInterface>(parent)) {
      if (region != &loop.getBody())
        return false;
    } else if (auto ifOp = mlir::dyn_cast<cir::IfOp>(parent)) {
      // The exit would end the region with a `cir.yield` that gives none of
      // the values the `cir.if` results need.
      if (ifOp.getNumResults())
        return false;
    } else if (!mlir::isa<cir::SwitchOp, cir::CaseOp>(parent)) {
      return false;
    }
    if (op != ret.getOperation() && block->mightHaveTerminator()) {
      mlir::Operation *terminator = block->getTerminator();
      if (terminator->getNumOperands() && !mlir::isa<cir::ReturnOp>(terminator))
        return false;
    }
  }
  return true;
}

/// A record argument stored once into a local of the entry block, before any
/// other use of that local: the parameter's own slot.
cir::AllocaOp parameterSlot(mlir::BlockArgument arg, mlir::Block &entry) {
  if (!hasOneNonDebugUse(arg))
    return {};
  auto store = mlir::dyn_cast<cir::StoreOp>(*nonDebugUsers(arg).begin());
  if (!store || store.getValue() != arg || store->getBlock() != &entry ||
      store.getIsVolatile())
    return {};
  auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot || slot->getBlock() != &entry || slot.getDynAllocSize())
    return {};
  for (mlir::Operation *user : nonDebugUsers(slot.getOperation())) {
    if (user == store.getOperation())
      continue;
    mlir::Operation *ancestor = entry.findAncestorOpInBlock(*user);
    if (!ancestor || !store->isBeforeInBlock(ancestor))
      return {};
  }
  return slot;
}

/// Whether `func` passes its first argument, its `this`, through casts and
/// base or derived class addresses, as the first argument of a call to
/// anything but a constructor or destructor, or of an indirect call.
bool passesThisToCall(cir::FuncOp func, mlir::SymbolTable &symbols) {
  mlir::Block &entry = func.getBody().front();
  if (!entry.getNumArguments())
    return false;
  llvm::SmallVector<mlir::Value> worklist{entry.getArgument(0)};
  llvm::SmallPtrSet<mlir::Value, 8> seen;
  while (!worklist.empty()) {
    mlir::Value value = worklist.pop_back_val();
    if (!seen.insert(value).second)
      continue;
    auto uses = value.getUses(); // debug-uses: calls, casts, stores count
    for (mlir::OpOperand &use : uses) {
      mlir::Operation *user = use.getOwner();
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (call.getArgOperands().empty() ||
            call.getArgOperands().front() != value)
          continue;
        // A constructor or destructor it calls marks the phase itself.
        auto target = call.getCallee()
                          ? symbols.lookup<cir::FuncOp>(*call.getCallee())
                          : cir::FuncOp();
        if (!target || !(target.isCxxConstructor() || target.isCxxDestructor()))
          return true;
      } else if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp,
                           cir::DerivedClassAddrOp>(user)) {
        worklist.push_back(user->getResult(0));
      } else if (auto store = mlir::dyn_cast<cir::StoreOp>(user);
                 store && store.getValue() == value) {
        // CIRGen keeps `this` in a local: follow its loads.
        if (auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>())
          for (mlir::Operation *slotUser :
               slot->getUsers()) // debug-uses: only loads count
            if (auto load = mlir::dyn_cast<cir::LoadOp>(slotUser))
              worklist.push_back(load.getResult());
      }
    }
  }
  return false;
}

/// The attribute CIRGen puts on the calls of a synthetic try that reuse the
/// landing pad of the try's first call with a cleanup (FlattenCFG.cpp).
constexpr llvm::StringLiteral kShareSyntheticCleanupAttrName =
    "cir.share_synthetic_cleanup";

/// Whether a call in the body of `tryOp` shares its landing pad.
bool sharesSyntheticCleanup(cir::TryOp tryOp) {
  return tryOp.getTryRegion()
      .walk([](cir::CallOp call) {
        return call->hasAttr(kShareSyntheticCleanupAttrName)
                   ? mlir::WalkResult::interrupt()
                   : mlir::WalkResult::advance();
      })
      .wasInterrupted();
}

struct CalleeSummary {
  /// Why the callee cannot be inlined anywhere, or null.
  const char *refusal = nullptr;
  bool alwaysInline = false;
  unsigned size = 0;
  /// Some call in the body may throw, or the body throws.
  bool mayThrow = false;
  bool nestedReturns = false;
  bool hasTry = false;
  bool hasCleanupScope = false;
  /// A `cir.throw` outside any `cir.try` and `cir.cleanup.scope` of the body.
  bool hasTopLevelThrow = false;
  /// A call with a cleanup region outside any `cir.try` of the body, which
  /// CIRGen does not make.
  bool hasTopLevelCleanupCall = false;
  /// The body calls a builtin that may unwind, such as
  /// `__builtin_coro_resume`. Lowering turns only a plain `cir.call` of one
  /// into an intrinsic, so it cannot unwind to a handler of a caller.
  bool hasUnroutableCall = false;
  /// An exception can leave the body past every `cir.try` of its own: a call
  /// with `exception`, a throw or a resume outside every try body, such as a
  /// rethrow in a handler.
  bool hasUncoveredUnwind = false;
  /// The local every return loads its value from, when there is one.
  cir::AllocaOp returnSlot;
  /// For each argument, the parameter slot of a record argument, or null.
  llvm::SmallVector<cir::AllocaOp> paramSlots;
  /// The weighted size with a call weighing 3, whatever the accounting.
  unsigned flatSize = 0;
  /// Some op in the body holds a region, other than a call's empty
  /// cleanup region.
  bool hasRegions = false;
  bool hasAlloca = false;
};

CalleeSummary summarize(cir::FuncOp callee, bool classOps, bool freeAddressing,
                        bool llvmCallAccounting, mlir::SymbolTable &symbols) {
  CalleeSummary s;
  auto refuse = [&](const char *why) {
    s.refusal = why;
    return s;
  };
  if (callee.isDeclaration())
    return refuse("declaration");
  if (callee.getAliasee() || callee.getCoroutine() || callee.getOptNone() ||
      callee.getInlineKind() == cir::InlineKind::NoInline ||
      callee.getFunctionType().isVarArg() ||
      hasExtraAttr(callee, "returns_twice"))
    return refuse("callee attributes");
  if (cir::isInterposableDefinition(callee))
    return refuse("interposable");
  if (!classOps) {
    for (mlir::NamedAttribute attr : callee->getDiscardableAttrs())
      if (attr.getName().getValue().starts_with("cir.class_info"))
        return refuse("class information");
    // Class-hierarchy devirtualization reads a virtual call on the `this` of
    // a constructor or destructor as reaching the class under construction,
    // and a method's `this` from the method's `cir.this_class`. A body that
    // hands its `this` to a method would, inlined, give that method's calls
    // the caller's object, read as complete. Handing it to another
    // constructor or destructor keeps the phase, which that callee marks.
    if ((callee.isCxxConstructor() || callee.isCxxDestructor() ||
         callee->hasAttr("cir.this_class")) &&
        passesThisToCall(callee, symbols))
      return refuse("class operation");
  }
  if (mlir::ArrayAttr argAttrs = callee.getArgAttrsAttr())
    for (auto dict : argAttrs.getAsRange<mlir::DictionaryAttr>())
      if (dict && (dict.contains("cir.byval") || dict.contains("cir.inalloca")))
        return refuse("byval argument");
  mlir::Region &body = callee.getBody();
  if (!body.hasOneBlock())
    return refuse("several blocks");
  mlir::Block &entry = body.front();
  mlir::Operation *terminator = entry.getTerminator();
  if (!mlir::isa<cir::ReturnOp, cir::UnreachableOp>(terminator))
    return refuse("terminator");
  s.alwaysInline = callee.getInlineKind() == cir::InlineKind::AlwaysInline;
  for (mlir::BlockArgument arg : entry.getArguments())
    s.paramSlots.push_back(mlir::isa<cir::RecordType>(arg.getType())
                               ? parameterSlot(arg, entry)
                               : cir::AllocaOp());

  llvm::SmallVector<cir::ReturnOp> returns;
  body.walk([&](cir::ReturnOp ret) { returns.push_back(ret); });
  if (returns.empty())
    return refuse("never returns");
  bool returnsValue = !callee.getCallableResults().empty();
  cir::AllocaOp slot;
  bool fromSlot = returnsValue;
  for (cir::ReturnOp ret : returns) {
    if (!ret.getNumOperands()) {
      fromSlot = false;
      break;
    }
    auto load = ret.getOperand(0).getDefiningOp<cir::LoadOp>();
    auto alloca =
        load ? load.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
    // The inlined body reads the slot again at its end, so nothing may come
    // between the load and the return: a local's `cir.lifetime.end` there
    // would leave that read after the end of the local's lifetime.
    mlir::Operation *afterLoad =
        load ? load->getNextNode() : nullptr; // debug-ops: skipped below
    while (afterLoad && isDebugOp(afterLoad))
      afterLoad = afterLoad->getNextNode(); // debug-ops: skips them
    if (!alloca || alloca->getBlock() != &entry || load.getIsVolatile() ||
        load->getBlock() != ret->getBlock() ||
        afterLoad != ret.getOperation() ||
        !hasOneNonDebugUse(load.getOperation()) || (slot && alloca != slot)) {
      fromSlot = false;
      break;
    }
    slot = alloca;
  }
  if (fromSlot)
    s.returnSlot = slot;
  for (cir::ReturnOp ret : returns) {
    if (ret.getOperation() == terminator)
      continue;
    s.nestedReturns = true;
    if (!isExitableReturn(ret, entry))
      return refuse("return in a region the inlined body cannot leave");
  }

  const char *why = nullptr;
  body.walk([&](mlir::Operation *op) -> mlir::WalkResult {
    if (isUnsupportedInSlotA(op, classOps)) {
      why = mlir::isa<cir::VTableAddrPointOp, cir::VTableGetVPtrOp,
                      cir::VTableGetVirtualFnAddrOp, cir::VTTAddrPointOp,
                      cir::DynamicCastOp>(op)
                ? "class operation"
                : "unsupported operation";
      return mlir::WalkResult::interrupt();
    }
    if (mlir::isa<cir::TryOp>(op))
      s.hasTry = true;
    if (mlir::isa<cir::CleanupScopeOp>(op))
      s.hasCleanupScope = true;
    if (op->getNumRegions() &&
        !(mlir::isa<cir::CallOp>(op) &&
          llvm::all_of(op->getRegions(),
                       [](mlir::Region &r) { return r.empty(); })))
      s.hasRegions = true;
    if (mlir::isa<cir::AllocaOp>(op))
      s.hasAlloca = true;
    if (mlir::isa<cir::ThrowOp>(op)) {
      s.mayThrow = true;
      if (!isInsideEH(op, callee))
        s.hasTopLevelThrow = true;
    }
    auto unwinding = mlir::dyn_cast<cir::CallOp>(op);
    if (((unwinding && unwinding.getException()) ||
         mlir::isa<cir::ThrowOp, cir::ResumeOp>(op)) &&
        !isInTryBody(op, callee))
      s.hasUncoveredUnwind = true;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (!call.getNothrow() && !callsLoweringStub(call))
        s.mayThrow = true;
      if (call.getCallee() && *call.getCallee() == callee.getSymName()) {
        why = "recursive";
        return mlir::WalkResult::interrupt();
      }
      if (!call.getCleanup().empty() && !op->getParentOfType<cir::TryOp>())
        s.hasTopLevelCleanupCall = true;
      if (!call.getNothrow() && call.getCallee())
        if (auto target = symbols.lookup<cir::FuncOp>(*call.getCallee());
            target && target.getBuiltin())
          s.hasUnroutableCall = true;
      s.size += callWeight(call, llvmCallAccounting);
      s.flatSize += callWeight(call, /*llvmCallAccounting=*/false);
    } else if (!mlir::isa<cir::ConstantOp, cir::AllocaOp, cir::LifetimeStartOp,
                          cir::LifetimeEndOp, cir::ReturnOp, cir::YieldOp,
                          cir::ScopeOp>(op) &&
               !isLocalSlotAccess(op) &&
               !(freeAddressing && isFreeAddressing(op)) && !isDebugOp(op)) {
      ++s.size;
      ++s.flatSize;
    }
    return mlir::WalkResult::advance();
  });
  if (why)
    return refuse(why);
  return s;
}

/// Whether `before` runs before `op` on every path: in the innermost block
/// that holds both, its op comes first.
bool runsBefore(mlir::Operation *before, mlir::Operation *op) {
  for (mlir::Operation *cur = op; cur; cur = cur->getParentOp()) {
    mlir::Block *block = cur->getBlock();
    if (!block)
      return false;
    if (mlir::Operation *ancestor = block->findAncestorOpInBlock(*before))
      return ancestor != cur && ancestor->isBeforeInBlock(cur);
    if (mlir::isa<cir::FuncOp>(cur->getParentOp()))
      return false;
  }
  return false;
}

bool isDestructorCall(mlir::Operation *op, mlir::SymbolTable &symbols) {
  auto call = mlir::dyn_cast<cir::CallOp>(op);
  if (!call || !call.getCallee())
    return false;
  auto func = symbols.lookup<cir::FuncOp>(*call.getCallee());
  return func && func.getCxxSpecialMemberAttr() &&
         mlir::isa<cir::CXXDtorAttr>(func.getCxxSpecialMemberAttr());
}

/// The caller's temporary a record argument passed by address was loaded
/// from, when the callee can use it as its parameter: the load feeds only the
/// call, nothing between them touches memory, and every other use of the
/// temporary initializes it before the load, destroys it, or marks its
/// lifetime. That is how CIRGen passes such a record.
cir::AllocaOp argumentTemporary(cir::CallOp call, mlir::Value operand,
                                mlir::SymbolTable &symbols) {
  auto load = operand.getDefiningOp<cir::LoadOp>();
  if (!load || !hasOneNonDebugUse(load.getOperation()) ||
      load->getBlock() != call->getBlock() || load.getIsVolatile())
    return {};
  auto temporary = load.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!temporary || temporary.getDynAllocSize())
    return {};
  for (mlir::Operation *op = load->getNextNode(); op != call.getOperation();
       op = op->getNextNode())
    if (!mlir::isa<cir::LoadOp>(op) && !mlir::isMemoryEffectFree(op) &&
        !isDebugOp(op))
      return {};
  for (mlir::Operation *user : nonDebugUsers(temporary.getOperation())) {
    if (user == load.getOperation() ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
        isDestructorCall(user, symbols) || runsBefore(user, load))
      continue;
    return {};
  }
  return temporary;
}

/// The store that puts a record result passed by address into the object it
/// initializes, right after the call, when the callee can construct that
/// object in place: the result feeds only that store, nothing between them
/// touches memory, and the address exists before the call.
cir::StoreOp resultDestination(cir::CallOp call) {
  if (!hasOneNonDebugUse(call.getOperation()))
    return {};
  auto store =
      mlir::dyn_cast<cir::StoreOp>(*nonDebugUsers(call.getOperation()).begin());
  if (!store || store.getValue() != call.getResult() ||
      store->getBlock() != call->getBlock() || store.getIsVolatile())
    return {};
  for (mlir::Operation *op = call->getNextNode(); op != store.getOperation();
       op = op->getNextNode())
    if (!mlir::isMemoryEffectFree(op) && !isDebugOp(op))
      return {};
  mlir::Value address = store.getAddr();
  if (mlir::Operation *def = address.getDefiningOp())
    if (def->getBlock() == call->getBlock() && !def->isBeforeInBlock(call))
      return {};
  return store;
}

/// A call site the policy inlines, with what the inlining maps onto it.
struct Site {
  cir::CallOp call;
  /// The call may unwind to a handler of the caller.
  bool invoke = false;
  /// The call's cleanup region, when it runs code on unwind.
  mlir::Region *cleanup = nullptr;
  /// For each argument, the temporary the callee's parameter slot becomes.
  llvm::SmallVector<cir::AllocaOp> argTemporaries;
  /// The store a result constructed in place replaces.
  cir::StoreOp resultStore;
  /// The `cir.try` ops whose bodies hold the call, innermost first, up to
  /// the first handler around it.
  llvm::SmallVector<cir::TryOp, 2> enclosingTries;
};

bool hasCode(mlir::Region &region) {
  if (region.empty())
    return false;
  if (!region.hasOneBlock())
    return true;
  for (mlir::Operation &op : region.front())
    if (!isDebugOp(&op))
      return !mlir::isa<cir::YieldOp>(op);
  return false;
}

/// Whether `operand` and the parameter `arg` are both pointers in one
/// address space, so that a bitcast passes one as the other: a structor alias
/// calls a base destructor with a derived object at offset zero, which LLVM's
/// opaque pointers do not tell apart.
bool isPointerOnlyMismatch(mlir::Value arg, mlir::Value operand) {
  auto argType = mlir::dyn_cast<cir::PointerType>(arg.getType());
  auto operandType = mlir::dyn_cast<cir::PointerType>(operand.getType());
  return argType && operandType &&
         argType.getAddrSpace() == operandType.getAddrSpace();
}

/// Why `site` cannot be inlined, or null. Fills in the site's mapping.
const char *checkSite(Site &site, cir::FuncOp caller, cir::FuncOp callee,
                      const CalleeSummary &s, mlir::ModuleOp module,
                      mlir::SymbolTable &symbols, const Config &config,
                      llvm::DenseMap<mlir::Operation *, bool> &sharedTries) {
  cir::CallOp call = site.call;
  if (s.refusal)
    return s.refusal;
  if (callee == caller)
    return "recursive";
  if (caller.getOptNone())
    return "optnone caller";
  if (caller.getCoroutine() && followsCoroEnd(call, caller))
    return "after coro.end";
  if (hasExtraAttr(call, "noinline") || call.getMustTail())
    return "noinline call";
  if (callee.getCallingConv() != call.getCallingConv() ||
      !targetCompatible(caller, callee))
    return "target";
  mlir::Block &entry = callee.getBody().front();
  if (entry.getNumArguments() != call.getArgOperands().size())
    return "signature";
  for (auto [arg, operand] :
       llvm::zip(entry.getArguments(), call.getArgOperands()))
    if (arg.getType() != operand.getType() &&
        !(config.castPointerArgs && isPointerOnlyMismatch(arg, operand)))
      return "signature";
  if (call.getNumResults() != callee.getCallableResults().size())
    return "signature";
  // The whole-app std-library passes read the calls to the functions the
  // std-library layer stamped.
  if (config.keepStdCalls && callee->hasAttr(cir::stdlib::kStdTagAttrName))
    return "std call";
  if (config.keepStdCallsByName) {
    llvm::StringRef name = callee.getSymName();
    if (name.starts_with("_ZNSt") || name.starts_with("_ZNKSt") ||
        name.starts_with("_ZSt"))
      return "std call";
  }

  site.argTemporaries.assign(entry.getNumArguments(), cir::AllocaOp());
  for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
    Passing passing = passingOf(module, operand.getType());
    if (passing == Passing::Value)
      continue;
    cir::AllocaOp temporary = s.paramSlots[i]
                                  ? argumentTemporary(call, operand, symbols)
                                  : cir::AllocaOp();
    if (!temporary)
      return "record argument";
    site.argTemporaries[i] = temporary;
  }
  if (call.getNumResults()) {
    Passing passing = passingOf(module, call.getResult().getType());
    if (passing == Passing::Unknown)
      return "record result";
    if (passing == Passing::Address) {
      site.resultStore =
          s.returnSlot ? resultDestination(call) : cir::StoreOp();
      if (!site.resultStore)
        return "record result";
    }
  }

  site.invoke = call.getException();
  mlir::Region &cleanup = call.getCleanup();
  if (hasCode(cleanup)) {
    if (!cleanup.hasOneBlock())
      return "call cleanup";
    site.cleanup = &cleanup;
  }
  // The innermost `cir.try` or cleanup scope around the call, and whether
  // any `cir.try` around the call holds it in a handler rather than in its
  // body.
  mlir::Operation *context = nullptr;
  bool inHandler = false;
  bool innermostInHandler = false;
  bool inCleanup = false;
  for (mlir::Region *region = call->getParentRegion();
       region->getParentOp() != caller;
       region = region->getParentOp()->getParentRegion()) {
    mlir::Operation *parent = region->getParentOp();
    auto tryOp = mlir::dyn_cast<cir::TryOp>(parent);
    bool handler = tryOp && region != &tryOp.getTryRegion();
    inHandler |= handler;
    if (tryOp && !inHandler)
      site.enclosingTries.push_back(tryOp);
    // Any region but structured control flow, a `cir.try` and the body of
    // a `cir.cleanup.scope` is a cleanup: of a call, a cleanup scope or a
    // `cir.dyn_cast`.
    if (auto scopeOp = mlir::dyn_cast<cir::CleanupScopeOp>(parent))
      inCleanup |= region != &scopeOp.getBody();
    else if (!mlir::isa<cir::TryOp, cir::ScopeOp, cir::IfOp, cir::SwitchOp,
                        cir::CaseOp, cir::TernaryOp, cir::LoopOpInterface>(
                 parent))
      inCleanup = true;
    if (!context && mlir::isa<cir::TryOp, cir::CleanupScopeOp>(parent)) {
      context = parent;
      innermostInHandler = handler;
    }
  }
  bool inTry =
      mlir::isa_and_nonnull<cir::TryOp>(context) && !innermostInHandler;
  bool inCleanupScope = mlir::isa_and_nonnull<cir::CleanupScopeOp>(context);
  if (s.hasTopLevelCleanupCall)
    return "exception handling";
  if (site.invoke && s.hasUnroutableCall)
    return "builtin call that may unwind";
  // An exception that leaves a noexcept callee must terminate. CIRGen gives
  // the callee's throwing calls a catch-all try that terminates, which comes
  // along when it is inlined; an exception that escapes every try of the
  // callee would reach the caller's handlers instead.
  if (call.getNothrow() && s.hasUncoveredUnwind)
    return "nothrow callee that throws";
  // Handlers are cold, and FlattenCFG lowers code in them by rules of its
  // own: a `cir.try` nested in a handler gets landing pads without the
  // handler's cleanup, and inlined scopes there have crashed it. Nothing is
  // inlined anywhere inside a handler.
  if (inHandler)
    return "call in a handler";
  // A cleanup runs on the paths FlattenCFG copies it to, once per landing
  // pad or exit: code inlined there is copied with it. With
  // `always-inline-cleanups`, an always_inline callee is inlined there all
  // the same, as clang's AlwaysInliner inlines it into a landing pad, unless
  // its body handles exceptions or may throw. FlattenCFG lowers a `cir.try`,
  // a cleanup scope or a throw in a cleanup by no rule of its own, and
  // CIRGen puts none there. An exception thrown while a cleanup runs on the
  // unwind path must terminate: CIRGen marks the cleanup's call that may
  // throw `cir.terminate_on_throw`, and the calls of an inlined body would
  // not carry the mark. A call that may unwind out of the cleanup stays a
  // call.
  // With `cleanup-calls`, a destructor whose body is straight-line code is
  // inlined there all the same, and each copy holds that code instead of the
  // call: one block with no op that holds a region (a call's cleanup region
  // counts only when it holds code), no local, and no call or throw that may
  // unwind, called by a call that does not unwind either and
  // whose result, the `this` a destructor returns under the ARM C++ ABI, is
  // unused.
  if (inCleanup) {
    bool straightLineDestructor =
        config.cleanupCalls && callee.isCxxDestructor() && !s.hasRegions &&
        !s.hasAlloca && !s.mayThrow && !s.nestedReturns &&
        !call.getException() &&
        (call.getNumResults() == 0 || hasNoNonDebugUses(call.getOperation()));
    if (!straightLineDestructor) {
      if (!config.alwaysInlineCleanups || !s.alwaysInline)
        return "call in a cleanup";
      if (s.hasTry || s.hasCleanupScope || s.hasTopLevelThrow ||
          s.hasUncoveredUnwind || s.mayThrow || call.getException())
        return "always_inline call in a cleanup that may throw";
    }
  }
  // Calls that share a synthetic try's landing pad (array initializers with
  // a partial-array cleanup) find it through the first call in the try that
  // has the cleanup. Inlining any call of such a try moves calls out of
  // that sharing.
  if (call->hasAttr(kShareSyntheticCleanupAttrName))
    return "exception handling";
  if (inTry) {
    auto [it, inserted] = sharedTries.try_emplace(context, false);
    if (inserted)
      it->second = sharesSyntheticCleanup(mlir::cast<cir::TryOp>(context));
    if (it->second)
      return "exception handling";
  }
  if (site.cleanup && (!inTry || !site.invoke))
    return "exception handling";
  // FlattenCFG routes neither a `cir.try` nor a `cir.throw` in a cleanup
  // scope to the scope's cleanup, and CIRGen makes neither.
  if (inCleanupScope && (s.hasTry || s.hasTopLevelThrow))
    return "exception handling";
  if (s.hasTry || s.hasCleanupScope)
    if (mlir::FlatSymbolRefAttr personality = caller.getPersonalityAttr())
      if (callee.getPersonalityAttr() &&
          personality != callee.getPersonalityAttr())
        return "personality";
  return nullptr;
}

/// Gives each location of the inlined code the frame of `callee` inlined at
/// `callLoc`, as the flat-CIR inliner does: a CallSiteLoc whose callee frame
/// fuses a #cir.inlined_function naming the callee. Lowering turns that into
/// the callee's DISubprogram, inlined at the call.
void tagInlinedLocations(mlir::Block &block, mlir::Location callLoc,
                         cir::FuncOp callee) {
  mlir::MLIRContext *ctx = callee.getContext();
  // In a compile, key instructions are a property of the module; cir-link
  // moves them onto each function, and drops the module's. The frame keeps
  // them, so that the callee's subprogram has them once linked.
  auto module = callee->getParentOfType<mlir::ModuleOp>();
  bool keyInstructions =
      callee->hasAttr("cir.debug_key_instructions") ||
      (module && module->hasAttr("cir.debug_key_instructions"));
  auto inlined = cir::InlinedFunctionAttr::get(
      ctx, mlir::FlatSymbolRefAttr::get(callee.getSymNameAttr()),
      callee.getLoc(), keyInstructions);
  llvm::DenseMap<mlir::Location, mlir::Location> tagged;
  auto tag = [&](mlir::Location loc) -> mlir::Location {
    if (auto it = tagged.find(loc); it != tagged.end())
      return it->second;
    llvm::SmallVector<mlir::CallSiteLoc> frames;
    mlir::Location last = loc;
    while (auto callSite = mlir::dyn_cast<mlir::CallSiteLoc>(last)) {
      frames.push_back(callSite);
      last = callSite.getCaller();
    }
    mlir::Location result = mlir::CallSiteLoc::get(
        mlir::FusedLoc::get(ctx, {last}, inlined), callLoc);
    for (mlir::CallSiteLoc frame : llvm::reverse(frames))
      result = mlir::CallSiteLoc::get(frame.getCallee(), result);
    tagged.try_emplace(loc, result);
    return result;
  };
  block.walk([&](mlir::Operation *op) {
    op->setLoc(tag(op->getLoc()));
    for (mlir::Region &region : op->getRegions())
      for (mlir::Block &nested : region)
        for (mlir::BlockArgument arg : nested.getArguments())
          arg.setLoc(tag(arg.getLoc()));
  });
}

/// Whether a `cir.break` in `block` would leave a loop or switch inside
/// `root`.
bool isInsideBreakable(mlir::Block &block, mlir::Operation *root) {
  for (mlir::Operation *op = block.getParentOp(); op && op != root;
       op = op->getParentOp())
    if (mlir::isa<cir::LoopOpInterface, cir::SwitchOp, cir::CaseOp>(op))
      return true;
  return false;
}

/// After each op of `block` that holds an exit, makes the rest of the block
/// run only when no exit was taken: `if (done) break;` where a `cir.break`
/// leaves the loop or switch the block is in, and otherwise the rest of the
/// block moved into `if (!done)`. `bodyEndsUnreachable` says that the
/// body's own block ended with `cir.unreachable`, which the caller took
/// off: the rest of that block, moved into `if (!done)`, ends with it again.
void guardAfterExits(mlir::Block &block, mlir::Value done,
                     const llvm::DenseSet<mlir::Operation *> &holdsExit,
                     mlir::Operation *root, bool bodyEndsUnreachable = false) {
  for (mlir::Operation *op = block.empty() ? nullptr : &block.front(); op;) {
    mlir::Operation *next = op->getNextNode();
    if (!holdsExit.contains(op) ||
        op->hasTrait<mlir::OpTrait::IsTerminator>()) {
      op = next;
      continue;
    }
    for (mlir::Region &region : op->getRegions())
      for (mlir::Block &nested : region)
        guardAfterExits(nested, done, holdsExit, root);
    // A switch's own region holds only its cases. A case never ends with the
    // flag set: its exits leave the switch with a `cir.break`.
    if (mlir::isa<cir::SwitchOp>(block.getParentOp())) {
      op = next;
      continue;
    }
    mlir::Operation *terminator =
        block.mightHaveTerminator() ? block.getTerminator() : nullptr;
    bool breakable = isInsideBreakable(block, root);
    // A nested block that ends with `cir.unreachable` (after a throw or
    // `__builtin_unreachable()`) does not fall through: with the flag set,
    // it has to leave with `cir.yield` instead. The body's own block loses
    // its terminator to the epilogue.
    bool fallsThrough = !terminator || mlir::isa<cir::YieldOp>(terminator) ||
                        block.getParentOp() == root;
    mlir::Operation *nextCode = next;
    while (nextCode && isDebugOnly(nextCode))
      nextCode = nextCode->getNextNode();
    // Falling off the end of a loop body or a case goes on with the loop or
    // the next case, so there the break is needed even with nothing after.
    if (breakable
            ? nextCode == terminator && mlir::isa<cir::BreakOp>(terminator)
            : (!nextCode || nextCode == terminator) && fallsThrough) {
      // Without a guard, the rest of the block runs when the exit was taken
      // too. Only the debug ops stay there: an op that only debug values
      // use may read memory the exit guarded, and without `-g` it is gone.
      for (mlir::Operation *rest = next; rest != nextCode;) {
        mlir::Operation *following = rest->getNextNode();
        if (!isDebugOp(rest))
          eraseWithDebugUses(rest);
        rest = following;
      }
      op = nextCode;
      continue;
    }
    mlir::OpBuilder builder(op->getContext());
    builder.setInsertionPointAfter(op);
    cir::CIRBaseBuilderTy cb(builder);
    mlir::Location loc = op->getLoc();
    mlir::Value taken = cb.createLoad(loc, done);
    if (breakable) {
      cir::IfOp::create(cb, loc, taken, /*withElseRegion=*/false,
                        [](mlir::OpBuilder &b, mlir::Location l) {
                          cir::BreakOp::create(b, l);
                        });
      op = next;
      continue;
    }
    auto guard = cir::IfOp::create(cb, loc, cb.createNot(taken),
                                   /*withElseRegion=*/false,
                                   [](mlir::OpBuilder &b, mlir::Location l) {
                                     cir::YieldOp::create(b, l);
                                   });
    mlir::Block &then = guard.getThenRegion().front();
    then.getOperations().splice(
        then.begin(), block.getOperations(), next->getIterator(),
        terminator ? terminator->getIterator() : block.end());
    if (!fallsThrough) {
      then.getTerminator()->erase();
      terminator->moveBefore(&then, then.end());
      mlir::OpBuilder atEnd = mlir::OpBuilder::atBlockEnd(&block);
      cir::YieldOp::create(atEnd, loc);
    } else if (bodyEndsUnreachable && !terminator &&
               block.getParentOp() == root) {
      // The rest of the body never fell through (it ended with a throw or
      // `__builtin_unreachable()`); `cir.throw` must not be followed by a
      // `cir.yield`.
      then.getTerminator()->erase();
      mlir::OpBuilder atEnd = mlir::OpBuilder::atBlockEnd(&then);
      cir::UnreachableOp::create(atEnd, loc);
    }
    guardAfterExits(then, done, holdsExit, root);
    return;
  }
}

/// Erases the blocks of `region` that no branch reaches, but its entry.
void eraseDeadBlocks(mlir::Region &region) {
  bool erased = true;
  while (erased) {
    erased = false;
    for (mlir::Block &dead :
         llvm::make_early_inc_range(llvm::drop_begin(region)))
      if (dead.hasNoPredecessors()) {
        dead.dropAllDefinedValueUses();
        dead.erase();
        erased = true;
      }
  }
}

/// Turns the returns of the inlined body in `block` into exits of the body:
/// each nested return records that it was taken in a flag and leaves its
/// region, and the ops after a region that holds one run only when the flag
/// is clear. The value a return gives is already in the return slot, which
/// `slot` is in the inlined body. Leaves `block` without its terminator.
void rewriteNestedReturns(mlir::Block &block, mlir::Operation *root,
                          mlir::Location callLoc) {
  mlir::MLIRContext *ctx = root->getContext();
  llvm::SmallVector<cir::ReturnOp> returns;
  block.walk([&](cir::ReturnOp ret) { returns.push_back(ret); });
  mlir::OpBuilder builder(ctx);
  builder.setInsertionPointToStart(&block);
  cir::CIRBaseBuilderTy cb(builder);
  auto boolType = cir::BoolType::get(ctx);
  mlir::Value done =
      cb.createAlloca(callLoc, cir::PointerType::get(boolType), boolType,
                      "__inline_done", cb.getI64IntegerAttr(1));
  cb.createStore(callLoc, cb.getBool(false, callLoc), done);

  llvm::DenseSet<mlir::Operation *> holdsExit;
  llvm::SetVector<mlir::Region *> exitRegions;
  for (cir::ReturnOp ret : returns) {
    mlir::Operation *valueOp =
        ret.getNumOperands() ? ret.getOperand(0).getDefiningOp() : nullptr;
    mlir::Location loc = ret.getLoc();
    if (ret->getBlock() == &block) {
      ret.erase();
    } else {
      mlir::OpBuilder at(ret);
      cir::CIRBaseBuilderTy rb(at);
      rb.createStore(loc, rb.getBool(true, loc), done);
      mlir::Operation *parent = ret->getParentOp();
      mlir::Operation *exit =
          mlir::isa<cir::LoopOpInterface, cir::SwitchOp, cir::CaseOp>(parent)
              ? cir::BreakOp::create(at, loc).getOperation()
              : cir::YieldOp::create(at, loc).getOperation();
      ret.erase();
      exitRegions.insert(exit->getParentRegion());
      for (mlir::Operation *op = exit->getParentOp(); op != root;
           op = op->getParentOp())
        holdsExit.insert(op);
    }
    if (valueOp && hasNoNonDebugUses(valueOp))
      eraseWithDebugUses(valueOp);
  }
  bool endsUnreachable = block.mightHaveTerminator() &&
                         mlir::isa<cir::UnreachableOp>(block.getTerminator());
  if (endsUnreachable)
    block.getTerminator()->erase();
  // CIRGen leaves the code after a return in blocks no branch reaches. With
  // the return now an exit, such a block would follow a block that ends the
  // region normally, which FlattenCFG does not expect inside a `cir.try`.
  for (mlir::Region *region : exitRegions)
    eraseDeadBlocks(*region);
  guardAfterExits(block, done, holdsExit, root, endsUnreachable);
  // The guard can end a block normally where a throw or an unreachable ended
  // it, ahead of the dead blocks CIRGen put after it, in any region.
  llvm::SmallVector<mlir::Region *> regions;
  block.walk([&](mlir::Operation *op) {
    for (mlir::Region &region : op->getRegions())
      regions.push_back(&region);
  });
  for (mlir::Region *region : regions)
    eraseDeadBlocks(*region);
}

/// Wraps the inlined body in a synthetic `cir.try` whose unwind handler
/// runs the call site's cleanup and resumes, as CIRGen wraps code under
/// active cleanups (a throw expression's, CIRGenException.cpp): whatever
/// unwinds out of the body, from its calls, its throws, its own handlers and
/// cleanup scopes, runs the cleanup once and goes on to the caller's
/// handler. The body's locals stay before the try, so that the result is
/// read from the return slot after it.
void wrapInCleanupTry(cir::ScopeOp scope, const Site &site,
                      mlir::Location loc) {
  mlir::MLIRContext *ctx = scope.getContext();
  mlir::Block &body = scope.getScopeRegion().front();
  mlir::Operation *epilogue = body.getTerminator();
  if (epilogue->getNumOperands())
    epilogue = epilogue->getOperand(0).getDefiningOp();
  mlir::Operation *firstOther = nullptr;
  for (mlir::Operation &op : llvm::make_early_inc_range(body)) {
    if (!mlir::isa<cir::AllocaOp>(op)) {
      if (!firstOther)
        firstOther = &op;
    } else if (firstOther) {
      op.moveBefore(firstOther);
    }
  }
  if (!firstOther || firstOther == epilogue)
    return;
  mlir::OpBuilder builder(epilogue);
  auto tryOp = cir::TryOp::create(
      builder, loc, [](mlir::OpBuilder &, mlir::Location) {},
      [&](mlir::OpBuilder &b, mlir::Location l, mlir::OperationState &state) {
        mlir::OpBuilder::InsertionGuard guard(b);
        b.createBlock(state.addRegion());
        mlir::IRMapping mapping;
        for (mlir::Operation &op : site.cleanup->front().without_terminator())
          b.clone(op, mapping);
        cir::ResumeOp::create(b, l);
      });
  tryOp.setSynthetic(true);
  tryOp.setCleanup(true);
  tryOp.setHandlerTypesAttr(
      mlir::ArrayAttr::get(ctx, {cir::UnwindAttr::get(ctx)}));
  mlir::Block &tryBlock = tryOp.getTryRegion().front();
  tryBlock.getOperations().splice(tryBlock.end(), body.getOperations(),
                                  firstOther->getIterator(),
                                  tryOp->getIterator());
  mlir::OpBuilder atEnd = mlir::OpBuilder::atBlockEnd(&tryBlock);
  cir::YieldOp::create(atEnd, loc);
}

/// Whether lowering moves a value of `type` as a first-class aggregate,
/// which LLVM's InstCombine splits into one access per element.
bool isAggregateValue(mlir::Type type) {
  return mlir::isa<cir::RecordType, cir::ArrayType>(type);
}

/// Whether nothing between `from` and `to`, in one block, touches memory.
bool noMemoryEffectsBetween(mlir::Operation *from, mlir::Operation *to) {
  for (mlir::Operation *op = from->getNextNode(); op && op != to;
       op = op->getNextNode())
    if (!mlir::isMemoryEffectFree(op) && !isDebugOp(op))
      return false;
  return true;
}

/// Whether `op` only reads memory, or writes a local other than `address`
/// that only copies write and loads read (another argument's temporary), so
/// that no other pointer reaches it.
bool readsOrWritesOtherTemporary(mlir::Operation *op, mlir::Value address) {
  if (mlir::isMemoryEffectFree(op) || isDebugOp(op))
    return true;
  if (auto load = mlir::dyn_cast<cir::LoadOp>(op);
      load && !load.getIsVolatile())
    return true;
  auto copy = mlir::dyn_cast<cir::CopyOp>(op);
  auto local = copy ? copy.getDst().getDefiningOp<cir::AllocaOp>() : nullptr;
  if (!copy || copy.getIsVolatile() || !local || copy.getDst() == address)
    return false;
  for (mlir::Operation *user : nonDebugUsers(local.getOperation())) {
    auto userCopy = mlir::dyn_cast<cir::CopyOp>(user);
    if (!mlir::isa<cir::LoadOp>(user) &&
        !(userCopy && userCopy.getDst() == local.getResult() &&
          userCopy.getSrc() != local.getResult()))
      return false;
  }
  return true;
}

/// Whether `from` runs before `to` with nothing in between but
/// readsOrWritesOtherTemporary ops: `to` is later in `from`'s block, or at
/// the start of the bodies of `cir.scope` and `cir.try` ops there, as CIRGen
/// puts a call that may unwind under a cleanup in a synthetic `cir.try`
/// after its arguments.
bool onlyReadsOrOtherLocalWritesBetween(mlir::Operation *from,
                                        mlir::Operation *to,
                                        mlir::Value address) {
  mlir::Operation *anchor = to;
  while (anchor->getBlock() != from->getBlock()) {
    mlir::Block *block = anchor->getBlock();
    mlir::Region *region = block ? block->getParent() : nullptr;
    mlir::Operation *parent = region ? region->getParentOp() : nullptr;
    auto scope = mlir::dyn_cast_or_null<cir::ScopeOp>(parent);
    auto tryOp = mlir::dyn_cast_or_null<cir::TryOp>(parent);
    if (!(scope && region == &scope.getScopeRegion()) &&
        !(tryOp && region == &tryOp.getTryRegion()))
      return false;
    if (&region->front() != block)
      return false;
    for (mlir::Operation &op : *block) {
      if (&op == anchor)
        break;
      if (!readsOrWritesOtherTemporary(&op, address))
        return false;
    }
    anchor = parent;
  }
  if (anchor == from || !from->isBeforeInBlock(anchor))
    return false;
  for (mlir::Operation *op = from->getNextNode(); op != anchor;
       op = op->getNextNode())
    if (!readsOrWritesOtherTemporary(op, address))
      return false;
  return true;
}

/// An inlined body that returns an aggregate yields the load of its return
/// slot, which a store then puts in the object the call initialized. As a
/// load and a store of the whole value, that lowers to a first-class
/// aggregate; copy the slot into the object instead, as clang's
/// EmitAggregateCopy does. Returns the scope that replaces `scope`.
cir::ScopeOp copyResultIntoDestination(cir::ScopeOp scope) {
  if (scope->getNumResults() != 1 || !hasOneNonDebugUse(scope.getOperation()) ||
      !isAggregateValue(scope->getResult(0).getType()) ||
      !scope.getCleanupRegion().empty() ||
      !scope.getScopeRegion().hasOneBlock())
    return scope;
  auto store = mlir::dyn_cast<cir::StoreOp>(
      *nonDebugUsers(scope.getOperation()).begin());
  if (!store || store.getValue() != scope->getResult(0) ||
      store.getIsVolatile() || store->getBlock() != scope->getBlock() ||
      !noMemoryEffectsBetween(scope, store))
    return scope;
  if (mlir::Operation *def = store.getAddr().getDefiningOp())
    if (def->getBlock() == scope->getBlock() && !def->isBeforeInBlock(scope))
      return scope;
  auto yield = mlir::dyn_cast<cir::YieldOp>(
      scope.getScopeRegion().front().getTerminator());
  if (!yield || yield->getNumOperands() != 1)
    return scope;
  auto load = yield->getOperand(0).getDefiningOp<cir::LoadOp>();
  if (!load || load.getIsVolatile() ||
      !hasOneNonDebugUse(load.getOperation()) ||
      load->getBlock() != yield->getBlock() ||
      !noMemoryEffectsBetween(load, yield))
    return scope;

  mlir::OpBuilder builder(load);
  mlir::MLIRContext *ctx = scope.getContext();
  auto alignment = [&](std::optional<uint64_t> align) -> mlir::IntegerAttr {
    if (!align)
      return {};
    return mlir::IntegerAttr::get(mlir::IntegerType::get(ctx, 64), *align);
  };
  cir::CopyOp::create(builder, load.getLoc(), store.getAddr(), load.getAddr(),
                      /*isVolatile=*/false, alignment(store.getAlignment()),
                      alignment(load.getAlignment()));
  builder.setInsertionPoint(yield);
  cir::YieldOp::create(builder, yield.getLoc());
  yield.erase();
  eraseWithDebugUses(load);

  builder.setInsertionPoint(scope);
  auto copied = cir::ScopeOp::create(builder, scope.getLoc(),
                                     [](mlir::OpBuilder &, mlir::Location) {});
  copied.getScopeRegion().takeBody(scope.getScopeRegion());
  store.erase();
  eraseWithDebugUses(scope);
  return copied;
}

/// A record argument passed as a value is the load of a temporary, which
/// the inlined body stores into its parameter's slot: copy the temporary
/// into the slot instead (see copyResultIntoDestination).
void copyArgumentIntoSlot(cir::ScopeOp scope, mlir::Value operand,
                          cir::CallOp call) {
  mlir::Block &body = scope.getScopeRegion().front();
  auto load = operand.getDefiningOp<cir::LoadOp>();
  if (!load || !isAggregateValue(operand.getType()) || load.getIsVolatile() ||
      !onlyReadsOrOtherLocalWritesBetween(load, scope, load.getAddr()))
    return;
  cir::StoreOp store;
  auto uses = operand.getUses(); // debug-uses: debug ops skipped below
  for (mlir::OpOperand &use : uses) {
    if (use.getOwner() == call.getOperation() || isDebugOp(use.getOwner()))
      continue;
    auto user = mlir::dyn_cast<cir::StoreOp>(use.getOwner());
    if (!user || store || user.getValue() != operand ||
        user->getBlock() != &body)
      return;
    store = user;
  }
  if (!store || store.getIsVolatile())
    return;
  // Only the parameters' own slots are written before the store, so the
  // temporary still holds the argument.
  auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot || slot->getBlock() != &body)
    return;
  for (mlir::Operation &op : body) {
    if (&op == store.getOperation())
      break;
    mlir::Value written;
    if (auto other = mlir::dyn_cast<cir::StoreOp>(op))
      written = other.getAddr();
    else if (auto copy = mlir::dyn_cast<cir::CopyOp>(op))
      written = copy.getDst();
    auto otherSlot = written ? written.getDefiningOp<cir::AllocaOp>() : nullptr;
    if (!mlir::isMemoryEffectFree(&op) && !mlir::isa<cir::AllocaOp>(op) &&
        !isDebugOp(&op) && !(otherSlot && otherSlot->getBlock() == &body))
      return;
  }
  // CIRGen copies the argument into a temporary that only that copy writes
  // and the load reads: copy the argument itself into the slot, so that the
  // temporary goes and no pass promotes it to a whole-record value.
  mlir::Value source = load.getAddr();
  std::optional<uint64_t> sourceAlignment = load.getAlignment();
  cir::CopyOp intoTemporary;
  if (auto temporary = source.getDefiningOp<cir::AllocaOp>()) {
    for (mlir::Operation *user : nonDebugUsers(temporary.getOperation())) {
      auto copy = mlir::dyn_cast<cir::CopyOp>(user);
      if (user == load.getOperation())
        continue;
      if (!copy || intoTemporary || copy.getDst() != source ||
          copy.getIsVolatile()) {
        intoTemporary = {};
        break;
      }
      intoTemporary = copy;
    }
    if (intoTemporary && (intoTemporary->getBlock() != load->getBlock() ||
                          !intoTemporary->isBeforeInBlock(load) ||
                          !onlyReadsOrOtherLocalWritesBetween(
                              intoTemporary, load, intoTemporary.getSrc()) ||
                          !onlyReadsOrOtherLocalWritesBetween(
                              load, scope, intoTemporary.getSrc())))
      intoTemporary = {};
  }
  if (intoTemporary) {
    source = intoTemporary.getSrc();
    sourceAlignment = intoTemporary.getSrcAlignment();
  }
  mlir::OpBuilder builder(store);
  mlir::MLIRContext *ctx = store.getContext();
  auto alignment = [&](std::optional<uint64_t> align) -> mlir::IntegerAttr {
    if (!align)
      return {};
    return mlir::IntegerAttr::get(mlir::IntegerType::get(ctx, 64), *align);
  };
  cir::CopyOp::create(builder, store.getLoc(), store.getAddr(), source,
                      /*isVolatile=*/false, alignment(store.getAlignment()),
                      alignment(sourceAlignment));
  store.erase();
  if (intoTemporary)
    intoTemporary.erase();
}

/// A constant an SSA value is known to hold under a call's constant
/// arguments: an integer (a bool is one bit wide) or a null pointer.
struct KnownConstant {
  llvm::APInt value;
  bool isSigned = false;
  bool nullPointer = false;
};

/// The constant `v` holds: one `known` records, or the value of a
/// `cir.const` of an integer, a bool or a null pointer.
std::optional<KnownConstant>
knownConstant(mlir::Value v,
              const llvm::DenseMap<mlir::Value, KnownConstant> &known) {
  if (auto it = known.find(v); it != known.end())
    return it->second;
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  mlir::Attribute value = c.getValue();
  if (auto i = mlir::dyn_cast<cir::IntAttr>(value)) {
    auto type = mlir::dyn_cast<cir::IntType>(i.getType());
    if (!type)
      return std::nullopt;
    return KnownConstant{i.getValue(), type.isSigned(), false};
  }
  if (auto b = mlir::dyn_cast<cir::BoolAttr>(value))
    return KnownConstant{llvm::APInt(1, b.getValue()), false, false};
  if (auto p = mlir::dyn_cast<cir::ConstPtrAttr>(value); p && p.isNullValue())
    return KnownConstant{llvm::APInt(64, 0), false, true};
  return std::nullopt;
}

KnownConstant boolConstant(bool b) {
  return KnownConstant{llvm::APInt(1, b), false, false};
}

/// The constant `op` folds to when its operands are known: a compare, an
/// integer cast, a unary or binary integer op (no division by zero), or a
/// select. Nothing is read from memory.
std::optional<KnownConstant>
foldUnderKnown(mlir::Operation *op,
               const llvm::DenseMap<mlir::Value, KnownConstant> &known) {
  if (auto cmp = mlir::dyn_cast<cir::CmpOp>(op)) {
    auto lhs = knownConstant(cmp.getLhs(), known);
    auto rhs = knownConstant(cmp.getRhs(), known);
    if (!lhs || !rhs)
      return std::nullopt;
    if (lhs->nullPointer || rhs->nullPointer) {
      if (!lhs->nullPointer || !rhs->nullPointer)
        return std::nullopt;
      if (cmp.getKind() == cir::CmpOpKind::eq)
        return boolConstant(true);
      if (cmp.getKind() == cir::CmpOpKind::ne)
        return boolConstant(false);
      return std::nullopt;
    }
    if (lhs->value.getBitWidth() != rhs->value.getBitWidth())
      return std::nullopt;
    const llvm::APInt &a = lhs->value, &b = rhs->value;
    bool isSigned = lhs->isSigned;
    switch (cmp.getKind()) {
    case cir::CmpOpKind::lt:
      return boolConstant(isSigned ? a.slt(b) : a.ult(b));
    case cir::CmpOpKind::le:
      return boolConstant(isSigned ? a.sle(b) : a.ule(b));
    case cir::CmpOpKind::gt:
      return boolConstant(isSigned ? a.sgt(b) : a.ugt(b));
    case cir::CmpOpKind::ge:
      return boolConstant(isSigned ? a.sge(b) : a.uge(b));
    case cir::CmpOpKind::eq:
      return boolConstant(a == b);
    case cir::CmpOpKind::ne:
      return boolConstant(a != b);
    default:
      return std::nullopt;
    }
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
    auto src = knownConstant(cast.getSrc(), known);
    if (!src || src->nullPointer)
      return std::nullopt;
    switch (cast.getKind()) {
    case cir::CastKind::integral: {
      auto to = mlir::dyn_cast<cir::IntType>(cast.getType());
      if (!to)
        return std::nullopt;
      unsigned width = to.getWidth();
      return KnownConstant{src->isSigned ? src->value.sextOrTrunc(width)
                                         : src->value.zextOrTrunc(width),
                           to.isSigned(), false};
    }
    case cir::CastKind::int_to_bool:
      return boolConstant(!src->value.isZero());
    case cir::CastKind::bool_to_int: {
      auto to = mlir::dyn_cast<cir::IntType>(cast.getType());
      if (!to)
        return std::nullopt;
      return KnownConstant{src->value.zextOrTrunc(to.getWidth()), to.isSigned(),
                           false};
    }
    default:
      return std::nullopt;
    }
  }
  if (auto unary = mlir::dyn_cast<cir::UnaryOp>(op)) {
    auto in = knownConstant(unary.getInput(), known);
    if (!in || in->nullPointer)
      return std::nullopt;
    if (unary.getKind() == cir::UnaryOpKind::Not)
      return KnownConstant{~in->value, in->isSigned, false};
    if (unary.getKind() == cir::UnaryOpKind::Minus &&
        mlir::isa<cir::IntType>(unary.getType()))
      return KnownConstant{-in->value, in->isSigned, false};
    return std::nullopt;
  }
  if (auto bin = mlir::dyn_cast<cir::BinOp>(op)) {
    auto lhs = knownConstant(bin.getLhs(), known);
    auto rhs = knownConstant(bin.getRhs(), known);
    if (!lhs || !rhs || lhs->nullPointer || rhs->nullPointer ||
        !mlir::isa<cir::IntType>(bin.getType()) ||
        lhs->value.getBitWidth() != rhs->value.getBitWidth())
      return std::nullopt;
    const llvm::APInt &a = lhs->value, &b = rhs->value;
    switch (bin.getKind()) {
    case cir::BinOpKind::Add:
      return KnownConstant{a + b, lhs->isSigned, false};
    case cir::BinOpKind::Sub:
      return KnownConstant{a - b, lhs->isSigned, false};
    case cir::BinOpKind::Mul:
      return KnownConstant{a * b, lhs->isSigned, false};
    case cir::BinOpKind::And:
      return KnownConstant{a & b, lhs->isSigned, false};
    case cir::BinOpKind::Or:
      return KnownConstant{a | b, lhs->isSigned, false};
    case cir::BinOpKind::Xor:
      return KnownConstant{a ^ b, lhs->isSigned, false};
    case cir::BinOpKind::Div:
    case cir::BinOpKind::Rem: {
      // A division by zero, or of the least signed value by -1, is left as
      // it is.
      if (b.isZero() ||
          (lhs->isSigned && a.isMinSignedValue() && b.isAllOnes()))
        return std::nullopt;
      bool div = bin.getKind() == cir::BinOpKind::Div;
      return KnownConstant{lhs->isSigned ? (div ? a.sdiv(b) : a.srem(b))
                                         : (div ? a.udiv(b) : a.urem(b)),
                           lhs->isSigned, false};
    }
    default:
      return std::nullopt;
    }
  }
  if (auto select = mlir::dyn_cast<cir::SelectOp>(op)) {
    auto cond = knownConstant(select.getCondition(), known);
    if (!cond || cond->nullPointer || cond->value.getBitWidth() != 1)
      return std::nullopt;
    return knownConstant(cond->value.isOne() ? select.getTrueValue()
                                             : select.getFalseValue(),
                         known);
  }
  return std::nullopt;
}

/// The constant `v` holds when it is a `cir.const` or folds, through at
/// most `depth` foldable ops, from `cir.const`s alone. `memo` keeps what
/// was found.
std::optional<KnownConstant>
evaluateConstant(mlir::Value v,
                 llvm::DenseMap<mlir::Value, KnownConstant> &memo,
                 unsigned depth = 8) {
  if (auto c = knownConstant(v, memo))
    return c;
  mlir::Operation *op = v.getDefiningOp();
  if (!depth || !op || op->getNumResults() != 1 ||
      !mlir::isa<cir::CmpOp, cir::CastOp, cir::UnaryOp, cir::BinOp,
                 cir::SelectOp>(op))
    return std::nullopt;
  for (mlir::Value operand : op->getOperands())
    if (!evaluateConstant(operand, memo, depth - 1) &&
        !mlir::isa<cir::SelectOp>(op))
      return std::nullopt;
  std::optional<KnownConstant> c = foldUnderKnown(op, memo);
  if (c)
    memo[v] = *c;
  return c;
}

/// Whether `v` folds to a constant from a `cir.const` outside `scope`, as a
/// value the call site passed to an inlined body.
bool foldsFromOutside(mlir::Value v, mlir::Operation *scope,
                      unsigned depth = 8) {
  mlir::Operation *op = v.getDefiningOp();
  if (!op)
    return false;
  if (mlir::isa<cir::ConstantOp>(op))
    return !scope->isAncestor(op);
  if (!depth || !mlir::isa<cir::CmpOp, cir::CastOp, cir::UnaryOp, cir::BinOp,
                           cir::SelectOp>(op))
    return false;
  return llvm::any_of(op->getOperands(), [&](mlir::Value operand) {
    return foldsFromOutside(operand, scope, depth - 1);
  });
}

/// The weight `op` adds to a callee's weighted size, as `summarize` counts
/// it.
unsigned opWeight(mlir::Operation *op, bool llvmCallAccounting,
                  bool freeAddressing) {
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return callWeight(call, llvmCallAccounting);
  if (mlir::isa<cir::ConstantOp, cir::AllocaOp, cir::LifetimeStartOp,
                cir::LifetimeEndOp, cir::ReturnOp, cir::YieldOp, cir::ScopeOp>(
          op) ||
      isLocalSlotAccess(op) || (freeAddressing && isFreeAddressing(op)) ||
      isDebugOp(op))
    return 0;
  return 1;
}

/// What the constant arguments of a call leave out of its callee.
struct ConstantArgSizing {
  /// The weight left out.
  unsigned saved = 0;
  /// Every nested return of the callee is in a dead arm.
  bool nestedReturnsDead = false;
};

/// How much of `callee`'s weighted size the constant arguments of `call`
/// leave out, as LLVM's inline cost leaves out what they simplify: each op
/// that folds to a constant, and each `cir.if` or `cir.ternary` whose
/// condition folds, with its dead arm. The body inlined is the whole one,
/// so every other fact of the callee's summary stays as it is.
ConstantArgSizing weightUnderConstantArgs(cir::FuncOp callee, cir::CallOp call,
                                          bool llvmCallAccounting,
                                          bool freeAddressing) {
  ConstantArgSizing sizing;
  llvm::DenseMap<mlir::Value, KnownConstant> known;
  mlir::Block &entry = callee.getBody().front();
  llvm::DenseMap<mlir::Value, KnownConstant> atSite;
  for (auto [arg, operand] :
       llvm::zip(entry.getArguments(), call.getArgOperands()))
    if (auto c = evaluateConstant(operand, atSite);
        c && arg.getType() == operand.getType())
      known[arg] = *c;
  if (known.empty())
    return sizing;
  unsigned saved = 0;
  unsigned deadReturns = 0;
  auto regionWeight = [&](mlir::Region &region) {
    unsigned weight = 0;
    region.walk([&](mlir::Operation *op) {
      weight += opWeight(op, llvmCallAccounting, freeAddressing);
      if (mlir::isa<cir::ReturnOp>(op))
        ++deadReturns;
    });
    return weight;
  };
  std::function<void(mlir::Region &)> visit = [&](mlir::Region &region) {
    for (mlir::Block &block : region)
      for (mlir::Operation &op : block) {
        std::optional<KnownConstant> cond;
        mlir::Region *live = nullptr, *dead = nullptr;
        if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
          cond = knownConstant(ifOp.getCondition(), known);
          live = &ifOp.getThenRegion();
          dead = &ifOp.getElseRegion();
        } else if (auto ternary = mlir::dyn_cast<cir::TernaryOp>(op)) {
          cond = knownConstant(ternary.getCond(), known);
          live = &ternary.getTrueRegion();
          dead = &ternary.getFalseRegion();
        }
        if (live) {
          if (cond && !cond->nullPointer && cond->value.getBitWidth() == 1) {
            if (cond->value.isZero())
              std::swap(live, dead);
            saved += opWeight(&op, llvmCallAccounting, freeAddressing) +
                     regionWeight(*dead);
            visit(*live);
            continue;
          }
        } else if (op.getNumResults() == 1) {
          if (auto c = foldUnderKnown(&op, known)) {
            known[op.getResult(0)] = *c;
            saved += opWeight(&op, llvmCallAccounting, freeAddressing);
            continue;
          }
        }
        for (mlir::Region &nested : op.getRegions())
          visit(nested);
      }
  };
  visit(callee.getBody());
  unsigned nestedReturns = 0;
  mlir::Operation *terminator = entry.getTerminator();
  callee.getBody().walk([&](cir::ReturnOp ret) {
    if (ret.getOperation() != terminator)
      ++nestedReturns;
  });
  sizing.saved = saved;
  sizing.nestedReturnsDead = nestedReturns && deadReturns == nestedReturns;
  return sizing;
}

void inlineSite(Site &site, cir::FuncOp caller, cir::FuncOp callee,
                const CalleeSummary &s, Counts &counts,
                llvm::SetVector<cir::TryOp> &tries,
                llvm::SmallVectorImpl<cir::CallOp> *brought = nullptr) {
  cir::CallOp call = site.call;
  mlir::Location callLoc = call.getLoc();
  mlir::Block &entry = callee.getBody().front();
  mlir::IRMapping mapping;
  llvm::SmallPtrSet<mlir::Operation *, 4> skip;
  llvm::SmallVector<mlir::Value, 2> forwarded;
  for (auto [i, arg, operand] :
       llvm::enumerate(entry.getArguments(), call.getArgOperands())) {
    cir::AllocaOp temporary = site.argTemporaries[i];
    if (!temporary) {
      mlir::Value value = operand;
      if (value.getType() != arg.getType()) {
        mlir::OpBuilder builder(call);
        value = cir::CastOp::create(builder, callLoc, arg.getType(),
                                    cir::CastKind::bitcast, operand);
      }
      mapping.map(arg, value);
      continue;
    }
    cir::AllocaOp slot = s.paramSlots[i];
    mapping.map(slot.getResult(), temporary.getResult());
    // Besides the store into the slot, only debug values use the argument.
    mapping.map(arg, operand);
    skip.insert(slot);
    skip.insert(*nonDebugUsers(arg).begin());
    if (slot.getAlignment() &&
        (!temporary.getAlignment() ||
         *temporary.getAlignment() < *slot.getAlignment()))
      temporary.setAlignmentAttr(slot.getAlignmentAttr());
    forwarded.push_back(temporary.getResult());
    ++counts.recordArgsForwarded;
  }
  cir::AllocaOp returnSlot = s.returnSlot;
  bool inPlace = static_cast<bool>(site.resultStore);
  if (inPlace) {
    mapping.map(returnSlot.getResult(), site.resultStore.getAddr());
    skip.insert(returnSlot);
    forwarded.push_back(site.resultStore.getAddr());
    ++counts.resultsInPlace;
  }
  mlir::Type resultType =
      call.getNumResults() && !inPlace ? call.getResult().getType() : nullptr;

  mlir::OpBuilder builder(call);
  auto cloneBody = [&](mlir::OpBuilder &b) {
    for (mlir::Operation &op : entry)
      if (!skip.contains(&op))
        b.clone(op, mapping);
  };
  cir::ScopeOp scope;
  if (resultType)
    scope = cir::ScopeOp::create(
        builder, callLoc,
        [&](mlir::OpBuilder &b, mlir::Type &yieldType, mlir::Location) {
          cloneBody(b);
          yieldType = resultType;
        });
  else
    scope = cir::ScopeOp::create(
        builder, callLoc,
        [&](mlir::OpBuilder &b, mlir::Location) { cloneBody(b); });
  mlir::Block &body = scope.getScopeRegion().front();
  tagInlinedLocations(body, callLoc, callee);
  body.walk([](cir::AllocaOp alloca) { alloca.setReturnSlot(false); });
  // The temporary and the destination are the caller's: their lifetime is
  // the caller's to mark.
  body.walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op) &&
        llvm::is_contained(forwarded, op->getOperand(0)))
      op->erase();
  });
  for (auto [i, operand] : llvm::enumerate(call.getArgOperands()))
    if (!site.argTemporaries[i])
      copyArgumentIntoSlot(scope, operand, call);

  mlir::Value slotValue =
      returnSlot ? mapping.lookupOrNull(returnSlot.getResult()) : nullptr;
  // Nested returns, and the synthetic `cir.try` under a call-site cleanup,
  // read the returned value after the body. A callee whose return slot
  // mem2reg promoted returns the value itself: store it in a slot of the
  // inlined body.
  if (resultType && !slotValue && (s.nestedReturns || site.cleanup)) {
    mlir::OpBuilder atStart = mlir::OpBuilder::atBlockBegin(&body);
    cir::CIRBaseBuilderTy cb(atStart);
    uint64_t align =
        mlir::DataLayout::closest(caller).getTypeABIAlignment(resultType);
    slotValue =
        cb.createAlloca(callLoc, cir::PointerType::get(resultType), resultType,
                        "__inline_retval", cb.getI64IntegerAttr(align));
    llvm::SmallVector<cir::ReturnOp> returns;
    body.walk([&](cir::ReturnOp ret) { returns.push_back(ret); });
    for (cir::ReturnOp ret : returns) {
      mlir::OpBuilder before(ret);
      cir::CIRBaseBuilderTy rb(before);
      rb.createStore(ret.getLoc(), ret.getOperand(0), slotValue);
    }
  }
  if (s.nestedReturns) {
    ++counts.nestedReturnBodies;
    rewriteNestedReturns(body, scope, callLoc);
  } else {
    mlir::Operation *terminator = body.getTerminator();
    mlir::Operation *valueOp = terminator->getNumOperands()
                                   ? terminator->getOperand(0).getDefiningOp()
                                   : nullptr;
    terminator->erase();
    if (valueOp && hasNoNonDebugUses(valueOp) && slotValue)
      eraseWithDebugUses(valueOp);
  }
  mlir::OpBuilder end = mlir::OpBuilder::atBlockEnd(&body);
  if (resultType) {
    // Without nested returns and without a return slot, the returned value
    // is the one the cloned return gave.
    mlir::Value value;
    if (slotValue) {
      cir::CIRBaseBuilderTy cb(end);
      value = cb.createLoad(callLoc, slotValue);
    } else {
      auto ret = mlir::cast<cir::ReturnOp>(entry.getTerminator());
      value = mapping.lookupOrDefault(ret.getOperand(0));
    }
    cir::YieldOp::create(end, callLoc, mlir::ValueRange{value});
  } else {
    cir::YieldOp::create(end, callLoc);
  }

  // A call of the inlined body that may throw unwinds where the call did:
  // to the caller's handler, through the call's cleanup. A body that cannot
  // unwind needs neither.
  if (site.invoke && (s.mayThrow || s.hasTry || s.hasTopLevelThrow)) {
    ++counts.invokeSites;
    body.walk<mlir::WalkOrder::PreOrder>(
        [&](mlir::Operation *op) -> mlir::WalkResult {
          if (mlir::isa<cir::TryOp, cir::CleanupScopeOp>(op))
            return mlir::WalkResult::skip();
          auto inner = mlir::dyn_cast<cir::CallOp>(op);
          if (!inner)
            return mlir::WalkResult::advance();
          if (!inner.getNothrow() && !callsLoweringStub(inner))
            inner.setException(true);
          return mlir::WalkResult::skip();
        });
    // A `cir.try` of the callee now sits under the caller's handlers and
    // cleanups. An exception that none of its handlers takes has to stop in
    // this frame to reach them, so its landing pads need `cleanup`, as
    // CIRGen marks a try that cleanups enclose.
    body.walk([](cir::TryOp tryOp) { tryOp.setCleanup(true); });
    if (site.cleanup)
      wrapInCleanupTry(scope, site, callLoc);
  }
  if ((s.hasTry || s.hasCleanupScope) && !caller.getPersonalityAttr() &&
      callee.getPersonalityAttr())
    caller.setPersonalityAttr(callee.getPersonalityAttr());
  // Erasing the blocks a nested return left dead can take the only call of
  // a callee `cir.try` that could throw.
  scope.walk([&](cir::TryOp tryOp) { tries.insert(tryOp); });

  llvm::SmallVector<mlir::Operation *, 2> feeding;
  for (auto [i, operand] : llvm::enumerate(call.getArgOperands()))
    if (site.argTemporaries[i])
      feeding.push_back(operand.getDefiningOp());
  if (inPlace) {
    site.resultStore.erase();
  } else if (resultType) {
    call.getResult().replaceAllUsesWith(scope.getResult(0));
  }
  llvm::SetVector<mlir::Operation *> loads;
  for (auto [i, operand] : llvm::enumerate(call.getArgOperands()))
    if (auto load = operand.getDefiningOp<cir::LoadOp>();
        load && !site.argTemporaries[i] && isAggregateValue(operand.getType()))
      loads.insert(load);
  eraseWithDebugUses(call);
  for (mlir::Operation *load : feeding)
    if (hasNoNonDebugUses(load))
      eraseWithDebugUses(load);
  for (mlir::Operation *load : loads) {
    if (!hasNoNonDebugUses(load))
      continue;
    mlir::Value address = load->getOperand(0);
    eraseWithDebugUses(load);
    if (auto temporary = address.getDefiningOp<cir::AllocaOp>();
        temporary && hasNoNonDebugUses(temporary.getOperation()))
      eraseWithDebugUses(temporary);
  }
  if (resultType && isAggregateValue(resultType))
    scope = copyResultIntoDestination(scope);
  forwardSingleStoreLocals(body);
  foldConstantSelects(scope.getScopeRegion());
  // The calls of the inlined body that take a constant from the call site,
  // which their callee could not see when it was sized alone.
  if (brought) {
    llvm::DenseMap<mlir::Value, KnownConstant> memo;
    scope.walk([&](cir::CallOp inner) {
      if (!inner.getCallee())
        return;
      for (mlir::Value operand : inner.getArgOperands())
        if (foldsFromOutside(operand, scope) &&
            evaluateConstant(operand, memo)) {
          brought->push_back(inner);
          return;
        }
    });
  }
  mergeScopeWithoutLocals(scope);
}

/// The symbol references in ops' own attributes, found once per composite
/// attribute (see CIRInliner.cpp, which counts the same way).
class SymbolRefFinder {
public:
  void forEach(mlir::Operation *op,
               llvm::function_ref<void(mlir::StringAttr)> fn) {
    std::optional<mlir::RegisteredOperationName> info = op->getRegisteredInfo();
    if (!info || !op->getPropertiesStorageSize()) {
      visit(op->getAttrDictionary(), fn);
      return;
    }
    for (mlir::StringAttr name : info->getAttributeNames())
      if (std::optional<mlir::Attribute> attr = op->getInherentAttr(name))
        if (*attr)
          visit(*attr, fn);
    for (mlir::NamedAttribute attr : op->getDiscardableAttrs())
      visit(attr.getValue(), fn);
  }

private:
  llvm::DenseMap<mlir::Attribute, llvm::SmallVector<mlir::StringAttr, 1>>
      refsByAttr;

  void visit(mlir::Attribute attr,
             llvm::function_ref<void(mlir::StringAttr)> fn) {
    if (auto ref = mlir::dyn_cast<mlir::FlatSymbolRefAttr>(attr)) {
      fn(ref.getAttr());
      return;
    }
    if (mlir::isa<mlir::StringAttr, mlir::IntegerAttr, mlir::TypeAttr,
                  mlir::UnitAttr>(attr))
      return;
    auto it = refsByAttr.find(attr);
    if (it == refsByAttr.end()) {
      llvm::SmallVector<mlir::StringAttr, 1> refs;
      attr.walk([&](mlir::SymbolRefAttr ref) {
        refs.push_back(ref.getRootReference());
      });
      it = refsByAttr.try_emplace(attr, std::move(refs)).first;
    }
    for (mlir::StringAttr name : it->second)
      fn(name);
  }
};

/// How many times each symbol is referenced from an op attribute in `module`,
/// counting every string in the module's own attributes (the constructor and
/// destructor lists, the used lists, the annotations) as a use of the function
/// of that name.
llvm::DenseMap<mlir::StringAttr, unsigned>
countSymbolRefs(mlir::ModuleOp module, SymbolRefFinder &finder) {
  llvm::DenseMap<mlir::StringAttr, unsigned> counts;
  for (mlir::Operation &top : *module.getBody())
    top.walk([&](mlir::Operation *op) {
      finder.forEach(op, [&](mlir::StringAttr name) { ++counts[name]; });
    });
  finder.forEach(module, [&](mlir::StringAttr name) { ++counts[name]; });
  // The debug information names functions too, as the linkage names of
  // their subprograms; those names are not uses.
  for (mlir::NamedAttribute attr : module->getAttrs()) {
    llvm::StringRef attrName = attr.getName().getValue();
    if (attrName.starts_with("cir.debug") || attrName.starts_with("llvm.di_"))
      continue;
    ++counts[attr.getName()];
    attr.getValue().walk( // debug-uses: debug attributes are skipped above
        [&](mlir::StringAttr name) { ++counts[name]; });
  }
  return counts;
}

/// Erases the discardable functions nothing references any more, and then
/// the ones only those referenced.
unsigned dropUnusedFunctions(mlir::ModuleOp module) {
  SymbolRefFinder finder;
  llvm::DenseMap<mlir::StringAttr, unsigned> refs =
      countSymbolRefs(module, finder);
  llvm::DenseMap<mlir::StringAttr, cir::FuncOp> discardable;
  llvm::SmallVector<cir::FuncOp> dead;
  for (auto func : module.getOps<cir::FuncOp>()) {
    if (!isDiscardable(func))
      continue;
    discardable[func.getSymNameAttr()] = func;
    if (refs.lookup(func.getSymNameAttr()) == 0)
      dead.push_back(func);
  }
  unsigned dropped = 0;
  while (!dead.empty()) {
    cir::FuncOp func = dead.pop_back_val();
    discardable.erase(func.getSymNameAttr());
    func->walk([&](mlir::Operation *op) {
      finder.forEach(op, [&](mlir::StringAttr name) {
        unsigned &count = refs[name];
        if (count && --count == 0)
          if (cir::FuncOp callee = discardable.lookup(name))
            dead.push_back(callee);
      });
    });
    func.erase();
    ++dropped;
  }
  return dropped;
}

/// The weighted size of `func`, as the callee size counts it.
unsigned weightedSize(cir::FuncOp func, unsigned limit, bool freeAddressing,
                      bool llvmCallAccounting) {
  unsigned size = 0;
  func.getBody().walk([&](mlir::Operation *op) -> mlir::WalkResult {
    if (auto call = mlir::dyn_cast<cir::CallOp>(op))
      size += callWeight(call, llvmCallAccounting);
    else if (!mlir::isa<cir::ConstantOp, cir::AllocaOp, cir::LifetimeStartOp,
                        cir::LifetimeEndOp, cir::ReturnOp, cir::YieldOp,
                        cir::ScopeOp>(op) &&
             !isLocalSlotAccess(op) &&
             !(freeAddressing && isFreeAddressing(op)) && !isDebugOp(op))
      ++size;
    return size > limit ? mlir::WalkResult::interrupt()
                        : mlir::WalkResult::advance();
  });
  return size;
}

bool mayUnwindFrom(mlir::Region &body);

/// Whether an exception can leave `tryOp`: from a body that no catch-all
/// covers, or from a handler.
bool mayPropagate(cir::TryOp tryOp) {
  mlir::ArrayAttr types = tryOp.getCatchTypesAttr();
  bool catchAll = types && llvm::any_of(types, [](mlir::Attribute attr) {
                    return mlir::isa<cir::CatchAllAttr>(attr);
                  });
  if (!catchAll && mayUnwindFrom(tryOp.getTryRegion()))
    return true;
  return llvm::any_of(tryOp.getCatchRegions(), [](mlir::Region &handler) {
    return mayUnwindFrom(handler);
  });
}

/// Whether an exception can unwind from `body` to an enclosing `cir.try`,
/// now or once lowered, as FlattenCFG connects it: a call with `exception`,
/// a throw, a `cir.dyn_cast` (a reference cast throws), a resume, a nested
/// `cir.try` it can leave, a cleanup scope, or any op with regions that is
/// not structured control flow.
bool mayUnwindFrom(mlir::Region &body) {
  return body
      .walk<mlir::WalkOrder::PreOrder>(
          [](mlir::Operation *op) -> mlir::WalkResult {
            if (auto call = mlir::dyn_cast<cir::CallOp>(op))
              return call.getException() ? mlir::WalkResult::interrupt()
                                         : mlir::WalkResult::advance();
            if (auto inner = mlir::dyn_cast<cir::TryOp>(op))
              return mayPropagate(inner) ? mlir::WalkResult::interrupt()
                                         : mlir::WalkResult::skip();
            if (mlir::isa<cir::ThrowOp, cir::DynamicCastOp, cir::CleanupScopeOp,
                          cir::ResumeOp>(op))
              return mlir::WalkResult::interrupt();
            if (op->getNumRegions() &&
                !mlir::isa<cir::ScopeOp, cir::IfOp, cir::SwitchOp, cir::CaseOp,
                           cir::TernaryOp, cir::LoopOpInterface>(op))
              return mlir::WalkResult::interrupt();
            return mlir::WalkResult::advance();
          })
      .wasInterrupted();
}

/// Replaces each `cir.try` in `touched`, the ones that held a call this
/// pass inlined and the ones it inlined, by a `cir.scope` holding its body
/// when no exception can reach its handlers any more. Inlining a body that
/// cannot throw in place of the only call that could leaves such a
/// `cir.try`, which CIRGen never emits and FlattenCFG does not lower.
void dissolveTriesThatCannotThrow(llvm::ArrayRef<cir::TryOp> touched) {
  // Inner tries first: a dissolved inner try lets its outer try go too.
  auto depth = [](cir::TryOp tryOp) {
    unsigned n = 0;
    for (mlir::Operation *op = tryOp->getParentOp(); op; op = op->getParentOp())
      n += mlir::isa<cir::TryOp>(op);
    return n;
  };
  llvm::SmallVector<std::pair<unsigned, cir::TryOp>> tries;
  for (cir::TryOp tryOp : touched)
    tries.push_back({depth(tryOp), tryOp});
  llvm::stable_sort(
      tries, [](const auto &a, const auto &b) { return a.first > b.first; });
  for (cir::TryOp tryOp : llvm::make_second_range(tries)) {
    mlir::Region &body = tryOp.getTryRegion();
    if (mayUnwindFrom(body))
      continue;
    mlir::OpBuilder builder(tryOp);
    auto scope = cir::ScopeOp::create(builder, tryOp.getLoc(),
                                      [](mlir::OpBuilder &, mlir::Location) {});
    scope.getScopeRegion().takeBody(body);
    tryOp.erase();
  }
}

/// The largest callee the size rule inlines into `caller`. A caller built
/// for size takes only callees about as small as the call they replace, as
/// LLVM's inliner lowers its threshold for `optsize` and `minsize`.
unsigned sizeThreshold(cir::FuncOp caller, const Config &config) {
  if (hasExtraAttr(caller, "minsize"))
    return std::min(config.threshold, config.llvmCallAccounting
                                          ? kLlvmMinSizeThreshold
                                          : config.minSizeThreshold);
  if (hasExtraAttr(caller, "optsize"))
    return std::min(config.threshold, config.optSizeThreshold);
  return config.threshold;
}

void run(mlir::ModuleOp module, const Config &config, Counts &counts) {
  mlir::SymbolTable symbols(module);
  llvm::DenseMap<mlir::StringAttr, unsigned> uses;
  {
    SymbolRefFinder finder;
    uses = countSymbolRefs(module, finder);
  }
  // The direct calls to each function, for the dead-callee rule.
  llvm::DenseMap<mlir::StringAttr, unsigned> directCalls;
  if (config.deadCallee)
    module.walk([&](cir::CallOp call) {
      if (auto callee = call.getCalleeAttr())
        ++directCalls[callee.getAttr()];
    });
  mlir::CallGraph callGraph(module);
  llvm::DenseMap<mlir::Operation *, unsigned> sccOf;
  llvm::SmallVector<llvm::SmallVector<cir::FuncOp, 1>> order;
  for (auto it =
           llvm::scc_begin(static_cast<const mlir::CallGraph *>(&callGraph));
       !it.isAtEnd(); ++it) {
    llvm::SmallVector<cir::FuncOp, 1> scc;
    for (const mlir::CallGraphNode *node : *it) {
      if (node->isExternal())
        continue;
      auto func = mlir::dyn_cast_or_null<cir::FuncOp>(
          node->getCallableRegion()->getParentOp());
      if (!func)
        continue;
      sccOf[func] = order.size();
      scc.push_back(func);
    }
    order.push_back(std::move(scc));
  }

  llvm::DenseMap<mlir::Operation *, CalleeSummary> summaries;
  llvm::DenseMap<mlir::Operation *, unsigned> callerSize;
  for (auto &scc : order) {
    for (cir::FuncOp caller : scc) {
      if (caller.isDeclaration())
        continue;
      llvm::SmallVector<cir::CallOp> calls;
      caller.walk([&](cir::CallOp call) {
        if (call.getCallee())
          calls.push_back(call);
      });
      bool changed = false;
      llvm::DenseMap<mlir::Operation *, bool> sharedTries;
      llvm::SetVector<cir::TryOp> touchedTries;
      // For a call an inlined body brought (`const-args`), the callees it
      // was inlined through; the original calls have none.
      llvm::SmallVector<llvm::SmallVector<mlir::StringAttr, 4>> broughtFrom(
          calls.size());
      size_t originalCalls = calls.size();
      for (size_t index = 0; index < calls.size(); ++index) {
        cir::CallOp call = calls[index];
        bool isBrought = index >= originalCalls;
        auto callee = symbols.lookup<cir::FuncOp>(*call.getCallee());
        if (!callee || callee.isDeclaration())
          continue;
        if (isBrought &&
            (broughtFrom[index].size() > 4 ||
             llvm::is_contained(broughtFrom[index], callee.getSymNameAttr())))
          continue;
        ++counts.callsSeen;
        bool always = callee.getInlineKind() == cir::InlineKind::AlwaysInline ||
                      hasExtraAttr(call, "alwaysinline");
        auto keep = [&](const char *why) {
          if (!always)
            return;
          ++counts.alwaysInlineKept;
          if (config.remarks)
            mlir::emitRemark(call.getLoc())
                << "[CIR-PASS-MISSED:cir-structured-inline] kept "
                << callee.getSymName() << ": " << why;
        };
        auto calleeScc = sccOf.find(callee);
        bool sameScc =
            calleeScc != sccOf.end() && calleeScc->second == sccOf[caller];
        if (sameScc && (!config.sccCalls || callee == caller)) {
          keep("recursive");
          continue;
        }
        // A summary is cached only for a callee of an SCC already done,
        // which nothing changes again. MLIR's call graph has no edge for a
        // call in a call's cleanup region, so a callee called only there can
        // come in a later SCC than its caller and change after the caller
        // saw it: such a callee is summarized from its body as it is now.
        CalleeSummary freshSummary;
        const CalleeSummary *summary = &freshSummary;
        if (calleeScc != sccOf.end() && calleeScc->second < sccOf[caller]) {
          auto [summaryIt, inserted] = summaries.try_emplace(callee);
          if (inserted)
            summaryIt->second =
                summarize(callee, config.inlineClassOps, config.freeAddressing,
                          config.llvmCallAccounting, symbols);
          summary = &summaryIt->second;
        } else {
          freshSummary =
              summarize(callee, config.inlineClassOps, config.freeAddressing,
                        config.llvmCallAccounting, symbols);
        }
        const CalleeSummary &s = *summary;
        Site site;
        site.call = call;
        if (const char *why = checkSite(site, caller, callee, s, module,
                                        symbols, config, sharedTries)) {
          keep(why);
          continue;
        }
        auto [sizeIt, firstAsked] = callerSize.try_emplace(caller, 0);
        if (firstAsked)
          sizeIt->second =
              weightedSize(caller, config.maxCallerSize, config.freeAddressing,
                           config.llvmCallAccounting &&
                               !config.llvmCallAccountingMinSizeOnly);
        if (sizeIt->second >= config.maxCallerSize) {
          // Inlining a callee that weighs no more than its call, in the
          // weight the caller is measured in, does not grow the caller.
          bool callerWeight = config.llvmCallAccounting &&
                              !config.llvmCallAccountingMinSizeOnly;
          bool noGrowth =
              config.noGrowthPastCap && (callerWeight ? s.size : s.flatSize) <=
                                            callWeight(call, callerWeight);
          if (!noGrowth) {
            keep("caller too large");
            continue;
          }
        }
        const char *rule = nullptr;
        bool discardable = takesSingleUse(callee, config.singleUse);
        unsigned calleeUses = uses.lookup(callee.getSymNameAttr());
        bool llvmHere = config.llvmCallAccounting &&
                        (!config.llvmCallAccountingMinSizeOnly ||
                         hasExtraAttr(caller, "minsize"));
        unsigned sizeHere = llvmHere ? s.size : s.flatSize;
        unsigned sizeLimit =
            sizeThreshold(caller, config) +
            (llvmHere ? callWeight(call, /*llvmCallAccounting=*/true) : 0);
        // Only the constant arguments' rule considers a call an inlined body
        // brought: its callee was sized alone by every other rule.
        ConstantArgSizing sizing;
        auto underConstantArgs = [&] {
          if (!config.constArgs)
            return false;
          sizing = weightUnderConstantArgs(
              callee, call, llvmHere && config.llvmCallAccounting,
              config.freeAddressing);
          return sizing.saved &&
                 sizeHere - std::min(sizeHere, sizing.saved) <= sizeLimit;
        };
        if (isBrought) {
          if (underConstantArgs())
            rule = "size, constant arguments";
        } else if (always)
          rule = "always_inline";
        else if (discardable && calleeUses == 1)
          rule = "only use";
        else if (sizeHere <= sizeLimit)
          rule = "size";
        else if (underConstantArgs())
          rule = "size, constant arguments";
        else if (config.deadCallee && discardable &&
                 directCalls.lookup(callee.getSymNameAttr()) == calleeUses &&
                 calleeUses * (s.size - std::min(s.size, kCallWeight)) <=
                     s.size)
          rule = "dead callee";
        if (!rule)
          continue;
        // A rewrite of nested returns adds a flag and guards; the
        // `nested-returns` rule says which callees take it.
        // Under the constant arguments' rule, nested returns that are all
        // in dead arms cost nothing once the arms fold away; the rewrite
        // still makes the inlined body correct until then.
        bool constantArgRule = rule[0] == 's' && rule[4] == ',';
        if (s.nestedReturns && !always &&
            !(constantArgRule && sizing.nestedReturnsDead) &&
            !(config.nestedReturns == "all" ||
              (config.nestedReturns == "only-use" && rule[0] == 'o'))) {
          keep("nested returns");
          continue;
        }
        if (config.remarks)
          mlir::emitRemark(call.getLoc())
              << "[CIR-PASS:cir-structured-inline] inlined "
              << callee.getSymName() << " (" << rule << ")";
        if (always && !isBrought)
          ++counts.alwaysInline;
        else if (rule[0] == 'o')
          ++counts.onlyUse;
        else if (rule[0] == 'd')
          ++counts.deadCallee;
        else
          ++counts.trivial;
        if (constantArgRule)
          ++(isBrought ? counts.constArgBrought : counts.constArgSized);
        if (sameScc) {
          // The callee is still to be processed, or was changed by its own
          // calls: its body now has a second copy in the caller, which the
          // single-use and dead-callee rules count from here on.
          SymbolRefFinder finder;
          callee.walk([&](mlir::Operation *op) {
            if (op == callee.getOperation())
              return;
            finder.forEach(op, [&](mlir::StringAttr name) { ++uses[name]; });
            if (auto inner = mlir::dyn_cast<cir::CallOp>(op))
              if (auto target = inner.getCalleeAttr())
                ++directCalls[target.getAttr()];
          });
          --uses[callee.getSymNameAttr()];
          --directCalls[callee.getSymNameAttr()];
        }
        llvm::SmallVector<cir::CallOp> brought;
        inlineSite(site, caller, callee, s, counts, touchedTries,
                   config.constArgs ? &brought : nullptr);
        for (cir::CallOp inner : brought) {
          calls.push_back(inner);
          broughtFrom.emplace_back(broughtFrom[index]);
          broughtFrom.back().push_back(callee.getSymNameAttr());
        }
        touchedTries.insert(site.enclosingTries.begin(),
                            site.enclosingTries.end());
        // The caller's size grows in the weight it was measured in.
        sizeIt->second +=
            config.llvmCallAccounting && !config.llvmCallAccountingMinSizeOnly
                ? s.size
                : s.flatSize;
        changed = true;
      }
      // Summaries of the caller's old body no longer hold.
      if (changed) {
        caller->removeAttr("cir.modref");
        caller->removeAttr("cir.f14_alt");
        dissolveTriesThatCannotThrow(touchedTries.getArrayRef());
      }
    }
    // Every call in this SCC that will be inlined is inlined: simplify its
    // functions before a caller computes their size, as LLVM's CGSCC
    // pipeline does.
    if (config.simplify)
      for (cir::FuncOp func : scc)
        if (!func.isDeclaration())
          config.simplify(func);
  }
}

} // namespace slota

namespace {

/// A `cir.debug.value` does not keep its value alive, as a debug record does
/// not in LLVM IR. After the simplification a value that only debug values
/// use, and that is dead otherwise, takes poison in them and goes, with the
/// ops only it used, so that a function sizes the same with and without -g
/// (as ReleaseDebugOnlyValuesPass does before lowering).
void releaseDebugOnlyValues(cir::FuncOp func) {
  bool changed = true;
  while (changed) {
    changed = false;
    func.walk([&](cir::DebugValueOp debugValue) {
      mlir::Value value = debugValue.getValue();
      mlir::Operation *def = value.getDefiningOp();
      if (!def || mlir::isa<cir::ConstantOp>(def) ||
          !mlir::wouldOpBeTriviallyDead(def) ||
          !llvm::all_of(value.getUsers(), // debug-uses: all debug values
                        [](mlir::Operation *user) {
                          return mlir::isa<cir::DebugValueOp>(user);
                        }))
        return;
      // At the start of the function, out of the code that region-shape
      // checks look at.
      debugValue.getValueMutable().assign(
          poisonAtEntry(debugValue, value.getType()));
      changed = true;
    });
    func.walk<mlir::WalkOrder::PostOrder, mlir::ReverseIterator>(
        [&](mlir::Operation *op) {
          if (op != func.getOperation() && !mlir::isa<cir::ConstantOp>(op) &&
              mlir::isOpTriviallyDead(op)) {
            op->erase();
            changed = true;
          }
        });
  }
}

} // namespace

struct StructuredInlinerPass
    : public impl::StructuredInlinerBase<StructuredInlinerPass> {
  using StructuredInlinerBase::StructuredInlinerBase;

  void setFromCommandLine() {
    threshold = clStructuredInlineThreshold;
    loopsOnly = clStructuredInlinePolicy != cir::StructuredInlinePolicy::All;
    if (clStructuredInlinePolicy == cir::StructuredInlinePolicy::SlotA)
      policy = "slot-a";
    remarks = clStructuredInlineRemarks;
  }

  void runOnOperation() override;
  void runSlotA();

  void getDependentDialects(mlir::DialectRegistry &registry) const override {
    StructuredInlinerBase::getDependentDialects(registry);
    mlir::OpPassManager pipeline(cir::FuncOp::getOperationName());
    if (!simplifyPipeline.empty() &&
        mlir::succeeded(mlir::parsePassPipeline(simplifyPipeline, pipeline)))
      pipeline.getDependentDialects(registry);
  }
};

void StructuredInlinerPass::runSlotA() {
  auto countDefinitions = [&] {
    unsigned definitions = 0;
    for (auto func : getOperation().getOps<cir::FuncOp>())
      definitions += !func.isDeclaration();
    return definitions;
  };
  numDefinitionsBefore += countDefinitions();
  slota::Config config;
  config.threshold = threshold;
  config.optSizeThreshold = optSizeThreshold;
  config.minSizeThreshold = minSizeThreshold;
  config.maxCallerSize = maxCallerSize;
  config.noGrowthPastCap = noGrowthPastCap;
  config.keepStdCalls = keepStdCalls;
  config.keepStdCallsByName = keepStdCallsByName;
  config.inlineClassOps = inlineClassOps;
  config.freeAddressing = freeAddressing;
  config.remarks = remarks;
  config.singleUse = singleUse;
  config.nestedReturns = nestedReturns;
  config.deadCallee = deadCallee;
  config.castPointerArgs = castPointerArgs;
  if (callAccounting != "flat" && callAccounting != "llvm" &&
      callAccounting != "llvm-minsize") {
    getOperation().emitError() << "cir-structured-inline: call-accounting "
                                  "must be flat, llvm or llvm-minsize";
    return signalPassFailure();
  }
  config.llvmCallAccounting = callAccounting != "flat";
  config.llvmCallAccountingMinSizeOnly = callAccounting == "llvm-minsize";
  config.alwaysInlineCleanups = alwaysInlineCleanups;
  config.cleanupCalls = cleanupCalls;
  config.sccCalls = sccCalls;
  config.constArgs = constArgs;
  if (nestedReturns != "always-inline" && nestedReturns != "only-use" &&
      nestedReturns != "all") {
    getOperation().emitError()
        << "cir-structured-inline: unknown nested-returns rule '"
        << nestedReturns << "'";
    return signalPassFailure();
  }
  if (singleUse != "none" && singleUse != "local" && singleUse != "hidden" &&
      singleUse != "discardable") {
    getOperation().emitError()
        << "cir-structured-inline: unknown single-use rule '" << singleUse
        << "'";
    return signalPassFailure();
  }
  // The nested pipeline runs on one function at a time, from inside the
  // walk.
  mlir::OpPassManager simplifier(cir::FuncOp::getOperationName());
  if (!simplifyPipeline.empty()) {
    if (mlir::failed(mlir::parsePassPipeline(simplifyPipeline, simplifier))) {
      getOperation().emitError()
          << "cir-structured-inline: cannot parse simplify-pipeline '"
          << simplifyPipeline << "'";
      return signalPassFailure();
    }
    config.simplify = [&](cir::FuncOp func) {
      if (mlir::failed(runPipeline(simplifier, func)))
        signalPassFailure();
      releaseDebugOnlyValues(func);
    };
  }
  slota::Counts counts;
  slota::run(getOperation(), config, counts);
  // Lowering scopes the inlined frames (#cir.inlined_function) of a module
  // that says it has them.
  if (counts.alwaysInline || counts.trivial || counts.onlyUse ||
      counts.deadCallee)
    getOperation()->setAttr("cir.inlined_frames",
                            mlir::UnitAttr::get(&getContext()));
  if (dropUnused)
    counts.dropped = slota::dropUnusedFunctions(getOperation());
  numCallsSeen += counts.callsSeen;
  numAlwaysInline += counts.alwaysInline;
  numTrivial += counts.trivial;
  numOnlyUse += counts.onlyUse;
  numDeadCallee += counts.deadCallee;
  numAlwaysInlineKept += counts.alwaysInlineKept;
  numRecordArgsForwarded += counts.recordArgsForwarded;
  numResultsInPlace += counts.resultsInPlace;
  numNestedReturnBodies += counts.nestedReturnBodies;
  numInvokeSites += counts.invokeSites;
  numDropped += counts.dropped;
  numConstArgSized += counts.constArgSized;
  numConstArgBrought += counts.constArgBrought;
  numDefinitionsAfter += countDefinitions();
}

void StructuredInlinerPass::runOnOperation() {
  if (policy == "slot-a")
    return runSlotA();
  if (policy == "loops")
    loopsOnly = true;
  else if (policy == "all")
    loopsOnly = false;
  else if (!policy.empty()) {
    getOperation().emitError()
        << "cir-structured-inline: unknown policy '" << policy << "'";
    return signalPassFailure();
  }
  mlir::ModuleOp module = getOperation();
  mlir::SymbolTable symbols(module);
  for (unsigned round = 0; round < rounds; ++round) {
    llvm::DenseMap<mlir::Operation *, CalleeInfo> infos;
    bool changed = false;
    for (cir::FuncOp caller : module.getOps<cir::FuncOp>()) {
      if (caller.isDeclaration())
        continue;
      llvm::SmallVector<cir::CallOp> calls;
      // Inlining exists to show the loop pass what a call in a loop does;
      // elsewhere it only copies the callee, which LLVM's inliner weighs
      // for size better.
      caller.walk([&](cir::CallOp call) {
        if (call.getCallee() &&
            (!loopsOnly || call->getParentOfType<cir::LoopOpInterface>()))
          calls.push_back(call);
      });
      bool callerChanged = false;
      for (cir::CallOp call : calls) {
        auto callee = symbols.lookup<cir::FuncOp>(*call.getCallee());
        if (!callee)
          continue;
        auto [it, inserted] = infos.try_emplace(callee.getOperation());
        if (inserted)
          it->second = analyzeCallee(callee, threshold);
        if (!inlinableAt(call, caller, callee, it->second))
          continue;
        if (remarks)
          mlir::emitRemark(call.getLoc())
              << "[CIR-PASS:cir-structured-inline] inlined "
              << callee.getSymName();
        inlineCall(call, callee);
        callerChanged = changed = true;
      }
      // Summaries of the caller's old body no longer hold.
      if (callerChanged) {
        caller->removeAttr("cir.modref");
        caller->removeAttr("cir.f14_alt");
      }
    }
    if (!changed)
      break;
  }
}

} // namespace

cir::StructuredInlinePolicy cir::structuredInlinePolicyFromCommandLine() {
  return clStructuredInline ? clStructuredInlinePolicy.getValue()
                            : StructuredInlinePolicy::Off;
}

unsigned cir::structuredInlineThresholdFromCommandLine() {
  return clStructuredInlineThreshold;
}

unsigned cir::inlineLoopCalls(cir::FuncOp caller, mlir::SymbolTable &symbols,
                              unsigned threshold, unsigned rounds,
                              mlir::Operation *within) {
  unsigned inlined = 0;
  for (unsigned round = 0; round < rounds; ++round) {
    llvm::SmallVector<cir::CallOp> calls;
    caller.walk([&](cir::CallOp call) {
      if (call.getCallee() && call->getParentOfType<cir::LoopOpInterface>() &&
          (!within || within->isAncestor(call)))
        calls.push_back(call);
    });
    unsigned before = inlined;
    for (cir::CallOp call : calls) {
      auto callee = symbols.lookup<cir::FuncOp>(*call.getCallee());
      if (!callee ||
          !inlinableAt(call, caller, callee, analyzeCallee(callee, threshold)))
        continue;
      inlineCall(call, callee);
      ++inlined;
    }
    if (inlined == before)
      break;
  }
  if (inlined) {
    caller->removeAttr("cir.modref");
    caller->removeAttr("cir.f14_alt");
  }
  return inlined;
}

std::unique_ptr<Pass> mlir::createStructuredInlinerPass() {
  return std::make_unique<StructuredInlinerPass>();
}

std::unique_ptr<Pass> mlir::createStructuredInlinerPassFromCommandLine() {
  // With the `fires` policy the loop pass inlines (see cir-loop-opt's
  // `inline`).
  if (!clStructuredInline ||
      clStructuredInlinePolicy == cir::StructuredInlinePolicy::Fires)
    return nullptr;
  auto pass = std::make_unique<StructuredInlinerPass>();
  pass->setFromCommandLine();
  return pass;
}
