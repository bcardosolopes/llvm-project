//===- DeadArgElim.cpp - Dead argument & return elimination in CIR --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Interprocedurally removes dead parameters and dead return values from
// non-address-taken internal/private CIR functions (skipping declarations,
// `optnone`, varargs, comdat, non-C calling conventions such as GPU kernels,
// and functions with any non-direct-call symbol use).
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_DEADARGELIM
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

bool isLocalLinkage(cir::FuncOp fn) {
  auto link = fn.getLinkage();
  return link == cir::GlobalLinkageKind::InternalLinkage ||
         link == cir::GlobalLinkageKind::PrivateLinkage;
}

bool hasProtectedArgAttr(cir::FuncOp fn, unsigned idx) {
  ArrayAttr attrs = fn.getArgAttrsAttr();
  if (!attrs || idx >= attrs.size())
    return false;
  auto dict = dyn_cast<DictionaryAttr>(attrs[idx]);
  if (!dict)
    return false;
  for (NamedAttribute na : dict) {
    llvm::StringRef k = na.getName().getValue();
    if (k.contains("sret") || k.contains("byval") || k.contains("inalloca") ||
        k.contains("preallocated") || k.contains("swift") ||
        k.contains("nest") || k == "returned" || k == "cir.returned")
      return true;
  }
  return false;
}

bool hasSpecialMergeOrReturnArgAttr(cir::FuncOp fn, unsigned idx,
                                    bool checkNoAlias) {
  DictionaryAttr dict = fn.getArgAttrDict(idx);
  if (!dict)
    return false;
  for (NamedAttribute na : dict) {
    llvm::StringRef name = na.getName().getValue();
    if (name == "byval" || name == "cir.byval" || name == "sret" ||
        name == "cir.sret" || name == "inalloca" || name == "cir.inalloca" ||
        name == "nest" || name == "cir.nest" || name == "swiftself" ||
        name == "swifterror")
      return true;
    if (checkNoAlias &&
        (name == "noalias" || name == "cir.noalias" || name == "returned" ||
         name == "cir.returned" || name == "readonly" || name == "writeonly"))
      return true;
  }
  return false;
}

/// If `v` is provably equal to entry-block parameter `%arg_i` of `fn` (either
/// directly or loaded from an unescaped entry-block local slot stored once from
/// `%arg_i` dominating the load), returns `i`.
std::optional<unsigned> traceReturnedParamIdx(Value v, cir::FuncOp fn) {
  if (!v || fn.getBody().empty()) // debug-ops: empty function body check
    return std::nullopt;
  Block &entry = fn.getBody().front();
  if (auto ba = dyn_cast<BlockArgument>(v)) {
    if (ba.getOwner() == &entry)
      return ba.getArgNumber();
    return std::nullopt;
  }
  auto ld = v.getDefiningOp<cir::LoadOp>();
  if (!ld || ld.getIsVolatile() || ld.getMemOrder())
    return std::nullopt;
  auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot || slot->getBlock() != &entry)
    return std::nullopt;
  cir::StoreOp onlyStore;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    if (auto l = dyn_cast<cir::LoadOp>(u)) {
      if (l.getAddr() != slot.getResult() || l.getIsVolatile() ||
          l.getMemOrder())
        return std::nullopt;
      continue;
    }
    if (auto st = dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() ||
          st.getValue() == slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder() || onlyStore)
        return std::nullopt;
      onlyStore = st;
      continue;
    }
    return std::nullopt;
  }
  if (!onlyStore || onlyStore->getBlock() != &entry)
    return std::nullopt;
  // Verify `onlyStore` strictly precedes the op in `entry` containing `ld`.
  Operation *ldInEntry = ld.getOperation();
  while (ldInEntry && ldInEntry->getBlock() != &entry)
    ldInEntry = ldInEntry->getParentOp();
  if (!ldInEntry || !onlyStore->isBeforeInBlock(ldInEntry))
    return std::nullopt;
  if (auto ba = dyn_cast<BlockArgument>(onlyStore.getValue());
      ba && ba.getOwner() == &entry)
    return ba.getArgNumber();
  return std::nullopt;
}

/// Extracts a safe re-materializable scalar or null-pointer constant attribute
/// from `v`. Excludes aggregate/global/poison/undef constants.
bool extractScalarOrNullConst(Value v, mlir::TypedAttr &attrOut, Type &tyOut) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return false;
  mlir::TypedAttr attr = cst.getValueAttr();
  if (isa<cir::IntAttr, cir::BoolAttr, cir::FPAttr>(attr)) {
    attrOut = attr;
    tyOut = cst.getType();
    return true;
  }
  if (auto ptr = dyn_cast<cir::ConstPtrAttr>(attr); ptr && ptr.isNullValue()) {
    attrOut = attr;
    tyOut = cst.getType();
    return true;
  }
  return false;
}

bool isNakedFunc(cir::FuncOp fn) {
  if (fn->hasAttr("naked"))
    return true;
  if (auto extra = fn.getExtraAttrs())
    if (extra->getElements().contains("naked"))
      return true;
  return false;
}

void collectAttrSymbolRefs(Attribute attr,
                           llvm::DenseSet<llvm::StringRef> &out) {
  if (!attr || isa<IntegerAttr, FloatAttr, UnitAttr, TypeAttr, DenseArrayAttr,
                   DenseElementsAttr, LocationAttr>(attr))
    return;
  if (auto ref = dyn_cast<SymbolRefAttr>(attr)) {
    out.insert(ref.getRootReference().getValue());
    return;
  }
  if (auto view = dyn_cast<cir::GlobalViewAttr>(attr)) {
    out.insert(view.getSymbol().getValue());
    return;
  }
  if (auto method = dyn_cast<cir::MethodAttr>(attr)) {
    if (std::optional<FlatSymbolRefAttr> sym = method.getSymbol())
      out.insert(sym->getValue());
    return;
  }
  if (auto ctor = dyn_cast<cir::GlobalCtorAttr>(attr)) {
    out.insert(ctor.getName().getValue());
    return;
  }
  if (auto dtor = dyn_cast<cir::GlobalDtorAttr>(attr)) {
    out.insert(dtor.getName().getValue());
    return;
  }
  if (auto arr = dyn_cast<ArrayAttr>(attr)) {
    for (Attribute elem : arr)
      collectAttrSymbolRefs(elem, out);
    return;
  }
  if (auto dict = dyn_cast<DictionaryAttr>(attr)) {
    for (NamedAttribute na : dict)
      collectAttrSymbolRefs(na.getValue(), out);
    return;
  }
  attr.walkImmediateSubElements(
      [&](Attribute nested) { collectAttrSymbolRefs(nested, out); },
      [](Type) {});
}

/// Collects every symbol pinned by module attributes (`llvm.used`,
/// `llvm.compiler.used`, `cir.global_ctors`, `cir.global_dtors`, etc.) or
/// referenced anywhere in the module outside a direct `cir.call`'s callee
/// attribute (`cir.get_global`, `cir.global` initializers/vtables/tables/
/// `#cir.global_view`/`#cir.method`, `cir.alias`, `cir.func` `aliasee`, etc.).
llvm::DenseSet<llvm::StringRef> collectPinnedAndEscapedSyms(ModuleOp mod) {
  llvm::DenseSet<llvm::StringRef> pinned;
  for (NamedAttribute na : mod->getAttrs())
    collectAttrSymbolRefs(na.getValue(), pinned);

  StringRef symNameAttr = SymbolTable::getSymbolAttrName();
  StringRef calleeAttrName = cir::CIRDialect::getCalleeAttrName();
  mod.getBodyRegion().walk([&](Operation *op) {
    if (cir::isDebugOp(op))
      return;
    bool isDirectCall = false;
    if (auto call = dyn_cast<cir::CallOp>(op); call && !call.isIndirect())
      isDirectCall = true;
    for (NamedAttribute na : op->getAttrs()) {
      StringRef name = na.getName().getValue();
      if (name == symNameAttr)
        continue;
      if (isDirectCall && name == calleeAttrName)
        continue;
      collectAttrSymbolRefs(na.getValue(), pinned);
    }
  });
  return pinned;
}

bool hasMustTailCall(cir::FuncOp fn) {
  return fn.getBody()
      .walk([&](Operation *op) {
        if (auto call = dyn_cast<cir::CallOp>(op); call && call.getMustTail())
          return WalkResult::interrupt();
        if (auto tc = dyn_cast<cir::TryCallOp>(op);
            tc && tc->hasAttr("must_tail"))
          return WalkResult::interrupt();
        return WalkResult::advance();
      })
      .wasInterrupted();
}

bool isEligibleCallee(cir::FuncOp fn,
                      const llvm::DenseSet<llvm::StringRef> &pinnedSyms) {
  if (fn.isDeclaration() || fn.getBody().empty() ||
      fn.getOptNone() || // debug-ops: empty function body check
      fn.getAliaseeAttr())
    return false;
  if (!isLocalLinkage(fn) || fn.getComdat() || fn.getCoroutine() ||
      isNakedFunc(fn) || pinnedSyms.contains(fn.getSymName()))
    return false;
  if (fn.getCallingConv() != cir::CallingConv::C)
    return false;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.isVarArg())
    return false;
  if (fn.getBody().front().getNumArguments() !=
      fty.getNumInputs()) // debug-ops: entry block argument count
    return false;
  if (hasMustTailCall(fn))
    return false;
  return true;
}

ArrayAttr stripReturnedFromArgAttrs(ArrayAttr argAttrs, MLIRContext *ctx) {
  if (!argAttrs)
    return nullptr;
  bool anyChanged = false;
  SmallVector<Attribute> out;
  out.reserve(argAttrs.size());
  for (Attribute a : argAttrs) {
    auto dict = dyn_cast<DictionaryAttr>(a);
    if (!dict) {
      out.push_back(a);
      continue;
    }
    SmallVector<NamedAttribute> kept;
    bool changedHere = false;
    for (NamedAttribute na : dict) {
      llvm::StringRef k = na.getName().getValue();
      if (k == "returned" || k == "cir.returned") {
        changedHere = true;
        anyChanged = true;
        continue;
      }
      kept.push_back(na);
    }
    out.push_back(changedHere ? DictionaryAttr::get(ctx, kept) : a);
  }
  return anyChanged ? ArrayAttr::get(ctx, out) : argAttrs;
}

bool collectDirectCalls(
    cir::FuncOp fn,
    const llvm::DenseMap<llvm::StringRef, SmallVector<Operation *, 4>>
        &symUsers,
    SmallVectorImpl<cir::CallOp> &calls) {
  calls.clear();
  auto it = symUsers.find(fn.getSymName());
  if (it == symUsers.end())
    return false;
  cir::FuncType fty = fn.getFunctionType();
  bool hasVoidRet = isa<cir::VoidType>(fty.getReturnType());
  for (Operation *user : it->second) {
    if (cir::isDebugOp(user))
      continue;
    auto call = dyn_cast<cir::CallOp>(user);
    if (!call || call.isIndirect() || call.getMustTail() ||
        call.getCallingConv() != cir::CallingConv::C)
      return false;
    auto symAttr = call.getCalleeAttr();
    if (!symAttr || symAttr.getValue() != fn.getSymName())
      return false;
    if (call.getArgOperands().size() != fty.getNumInputs())
      return false;
    if (!llvm::equal(call.getArgOperands().getTypes(), fty.getInputs()))
      return false;
    if (hasVoidRet) {
      if (call->getNumResults() != 0)
        return false;
    } else {
      if (call->getNumResults() != 1 ||
          call->getResult(0).getType() != fty.getReturnType())
        return false;
    }
    calls.push_back(call);
  }
  return !calls.empty();
}

void releaseDebugUsesOfValue(Value v) {
  for (OpOperand &use : llvm::make_early_inc_range(
           v.getUses())) { // debug-uses: releasing debug uses before erasing
                           // dead block argument
    Operation *user = use.getOwner();
    if (isa<cir::DebugDeclareOp>(user)) {
      user->erase();
    } else if (auto dv = dyn_cast<cir::DebugValueOp>(user)) {
      dv.getValueMutable().assign(cir::poisonAtEntry(dv, v.getType()));
    }
  }
}

struct DeadArgElimPass : public impl::DeadArgElimBase<DeadArgElimPass> {
  void runOnOperation() override {
    ModuleOp mod = getOperation();
    OpBuilder builder(mod.getContext());
    llvm::DenseSet<llvm::StringRef> pinnedSyms =
        collectPinnedAndEscapedSyms(mod);

    constexpr unsigned kMaxRounds = 4;
    for (unsigned round = 0; round < kMaxRounds; ++round) {
      bool changed = false;

      llvm::DenseMap<llvm::StringRef, SmallVector<Operation *, 4>> symUsers;
      if (auto allUses = SymbolTable::getSymbolUses(
              &mod.getBodyRegion())) { // debug-uses: skipping debug ops when
                                       // building per-round map
        for (const SymbolTable::SymbolUse &u : *allUses) {
          if (cir::isDebugOp(u.getUser()))
            continue;
          symUsers[u.getSymbolRef().getRootReference().getValue()].push_back(
              u.getUser());
        }
      }

      SmallVector<cir::FuncOp> funcs;
      for (cir::FuncOp fn : mod.getOps<cir::FuncOp>())
        if (isEligibleCallee(fn, pinnedSyms))
          funcs.push_back(fn);

      for (cir::FuncOp fn : funcs) {
        SmallVector<cir::CallOp> calls;
        if (!collectDirectCalls(fn, symUsers, calls))
          continue;

        bool anyOptNoneCaller = llvm::any_of(calls, [](cir::CallOp c) {
          auto parent = c->getParentOfType<cir::FuncOp>();
          return parent && parent.getOptNone();
        });

        cir::FuncType fty = fn.getFunctionType();

        // Step 0a: Uniform constant return propagation — when every
        // `cir.return` in `fn` returns the exact same scalar/null constant and
        // every call site is non-exception/non-cleanup in a non-`optnone`
        // caller, replace caller uses with that constant so Step 1 drops the
        // return value cleanly while preserving all side effects of `fn`.
        if (!isa<cir::VoidType>(fty.getReturnType()) && !anyOptNoneCaller) {
          bool allSimpleCalls = llvm::all_of(calls, [](cir::CallOp c) {
            return !c.getException() && c.getCleanup().empty();
          });
          bool anyLiveRetUse = llvm::any_of(calls, [](cir::CallOp c) {
            return !cir::hasNoNonDebugUses(c.getOperation());
          });
          if (allSimpleCalls && anyLiveRetUse) {
            SmallVector<cir::ReturnOp> rets;
            fn.getBody().walk([&](cir::ReturnOp ret) { rets.push_back(ret); });
            mlir::TypedAttr uniAttr;
            Type uniTy;
            bool uniform = !rets.empty();
            for (cir::ReturnOp ret : rets) {
              if (ret.getNumOperands() != 1) {
                uniform = false;
                break;
              }
              mlir::TypedAttr a;
              Type t;
              if (!extractScalarOrNullConst(ret.getOperand(0), a, t)) {
                uniform = false;
                break;
              }
              if (!uniAttr) {
                uniAttr = a;
                uniTy = t;
              } else if (a != uniAttr || t != uniTy) {
                uniform = false;
                break;
              }
            }
            if (uniform && uniTy == fty.getReturnType()) {
              for (cir::CallOp call : calls) {
                if (cir::hasNoNonDebugUses(call.getOperation()))
                  continue;
                builder.setInsertionPointAfter(call);
                auto cst =
                    cir::ConstantOp::create(builder, call.getLoc(), uniAttr);
                call.getResult().replaceAllUsesWith(cst.getResult());
                changed = true;
              }
            }
          }
        }

        // Step 0b: Returned-parameter propagation — when every `cir.return` in
        // `fn` returns the exact same entry-block parameter `%arg_i` (directly
        // or through an unescaped single-store entry slot, e.g. C++ `return
        // this;`), replace every caller use of the call result with
        // `call.getArgOperand(i)` so Step 1 converts `fn` to `void` cleanly.
        if (!isa<cir::VoidType>(fty.getReturnType()) && !anyOptNoneCaller) {
          bool allSimpleCalls = llvm::all_of(calls, [](cir::CallOp c) {
            return !c.getException() && c.getCleanup().empty();
          });
          bool anyLiveRetUse = llvm::any_of(calls, [](cir::CallOp c) {
            return !cir::hasNoNonDebugUses(c.getOperation());
          });
          if (allSimpleCalls && anyLiveRetUse) {
            SmallVector<cir::ReturnOp> rets;
            fn.getBody().walk([&](cir::ReturnOp ret) { rets.push_back(ret); });
            std::optional<unsigned> retParamIdx;
            bool allSameParam = !rets.empty();
            for (cir::ReturnOp ret : rets) {
              if (ret.getNumOperands() != 1) {
                allSameParam = false;
                break;
              }
              auto idx = traceReturnedParamIdx(ret.getOperand(0), fn);
              if (!idx) {
                allSameParam = false;
                break;
              }
              if (!retParamIdx)
                retParamIdx = *idx;
              else if (*retParamIdx != *idx) {
                allSameParam = false;
                break;
              }
            }
            if (allSameParam && retParamIdx &&
                *retParamIdx < fty.getNumInputs() &&
                fty.getInput(*retParamIdx) == fty.getReturnType() &&
                !hasSpecialMergeOrReturnArgAttr(fn, *retParamIdx,
                                                /*checkNoAlias=*/false)) {
              for (cir::CallOp call : calls) {
                if (cir::hasNoNonDebugUses(call.getOperation()))
                  continue;
                call.getResult().replaceAllUsesWith(
                    call.getArgOperand(*retParamIdx));
                changed = true;
              }
            }
          }
        }

        // Step 0c: Identical-argument merging — when every call site passes
        // the exact same SSA value for parameters `i` and `j` (`i < j`,
        // allowing self-recursive pass-through with at least one equal-value
        // call site), replace uses of `%arg_j` with `%arg_i` so Step 2 drops
        // parameter `j`.
        if (!anyOptNoneCaller && fty.getNumInputs() >= 2) {
          Block &entry = fn.getBody().front();
          unsigned numInputs = fty.getNumInputs();
          for (unsigned j = 1; j < numInputs; ++j) {
            BlockArgument argJ = entry.getArgument(j);
            if (cir::hasNoNonDebugUses(argJ) ||
                hasSpecialMergeOrReturnArgAttr(fn, j, /*checkNoAlias=*/true))
              continue;
            for (unsigned i = 0; i < j; ++i) {
              if (fty.getInput(i) != fty.getInput(j) ||
                  hasSpecialMergeOrReturnArgAttr(fn, i,
                                                 /*checkNoAlias=*/true) ||
                  fn.getArgAttrDict(i) != fn.getArgAttrDict(j))
                continue;
              BlockArgument argI = entry.getArgument(i);
              bool allEqual = true;
              bool sawDirectEqual = false;
              for (cir::CallOp call : calls) {
                Value vi = call.getArgOperand(i);
                Value vj = call.getArgOperand(j);
                if (vi == vj) {
                  sawDirectEqual = true;
                  continue;
                }
                if (call->getParentOfType<cir::FuncOp>() == fn && vi == argI &&
                    vj == argJ)
                  continue;
                allEqual = false;
                break;
              }
              if (allEqual && sawDirectEqual) {
                argJ.replaceAllUsesWith(argI);
                changed = true;
                break;
              }
            }
          }
        }

        bool dropReturn = false;
        if (!isa<cir::VoidType>(fty.getReturnType())) {
          bool allUnusedAndSimple = true;
          for (cir::CallOp call : calls) {
            if (!cir::hasNoNonDebugUses(call.getOperation()) ||
                call.getException() || !call.getCleanup().empty()) {
              allUnusedAndSimple = false;
              break;
            }
          }
          dropReturn = allUnusedAndSimple;
        }

        // First drop dead return values (which may make parameters dead on the
        // same or next round).
        if (dropReturn) {
          SmallVector<cir::ReturnOp> rets;
          fn.getBody().walk([&](cir::ReturnOp ret) { rets.push_back(ret); });
          for (cir::ReturnOp ret : rets)
            ret->setOperands({});
          fn.setFunctionTypeAttr(TypeAttr::get(cir::FuncType::get(
              fty.getInputs(), cir::VoidType::get(mod.getContext()),
              /*isVarArg=*/false)));
          fn.setResAttrsAttr(nullptr);
          if (ArrayAttr fnArgAttrs = fn.getArgAttrsAttr())
            fn.setArgAttrsAttr(
                stripReturnedFromArgAttrs(fnArgAttrs, mod.getContext()));
          fn.removeAstAttr();

          SmallVector<cir::CallOp> updatedCalls;
          updatedCalls.reserve(calls.size());
          for (cir::CallOp call : calls) {
            builder.setInsertionPoint(call);
            auto newCall = cir::CallOp::create(builder, call.getLoc(),
                                               call.getCalleeAttr(), Type{},
                                               call.getArgOperands());
            if (auto se = call.getSideEffectAttr())
              newCall.setSideEffectAttr(se);
            if (auto nt = call.getNothrowAttr())
              newCall.setNothrowAttr(nt);
            if (auto ea = call.getExtraAttrsAttr())
              newCall.setExtraAttrsAttr(ea);
            if (auto aa = call->getAttrOfType<ArrayAttr>("arg_attrs"))
              newCall->setAttr("arg_attrs",
                               stripReturnedFromArgAttrs(aa, mod.getContext()));
            cir::eraseWithDebugUses(call);
            updatedCalls.push_back(newCall);
          }
          calls = std::move(updatedCalls);
          fty = fn.getFunctionType();
          ++numDeadReturnsRemoved;
          changed = true;
        }

        // Step 0b: Uniform constant parameter propagation — when every direct
        // call passes the exact same scalar/null constant (or self-passes the
        // parameter recursively) for parameter `i`, materialize that constant
        // in `fn`'s entry block so parameter `i` becomes dead and is erased
        // below on the same round.
        Block &entry =
            fn.getBody().front(); // debug-ops: entry block parameters only
        unsigned numInputs = fty.getNumInputs();
        if (!anyOptNoneCaller) {
          for (unsigned i = 0; i < numInputs; ++i) {
            BlockArgument barg = entry.getArgument(i);
            if (hasProtectedArgAttr(fn, i) || cir::hasNoNonDebugUses(barg))
              continue;
            mlir::TypedAttr uniAttr;
            Type uniTy;
            bool uniform = true;
            for (cir::CallOp call : calls) {
              Value argVal = call.getArgOperand(i);
              if (call->getParentOfType<cir::FuncOp>() == fn && argVal == barg)
                continue;
              mlir::TypedAttr a;
              Type t;
              if (!extractScalarOrNullConst(argVal, a, t)) {
                uniform = false;
                break;
              }
              if (!uniAttr) {
                uniAttr = a;
                uniTy = t;
              } else if (a != uniAttr || t != uniTy) {
                uniform = false;
                break;
              }
            }
            if (!uniform || !uniAttr || uniTy != fty.getInput(i))
              continue;
            builder.setInsertionPointToStart(&entry);
            auto cst = cir::ConstantOp::create(builder, fn.getLoc(), uniAttr);
            barg.replaceAllUsesWith(cst.getResult());
            changed = true;
          }
        }

        // Next identify dead parameters (zero non-debug uses and no protected
        // ABI parameter attribute).
        llvm::BitVector deadParams(numInputs, false);
        unsigned numDead = 0;
        for (unsigned i = 0; i < numInputs; ++i) {
          if (!hasProtectedArgAttr(fn, i) &&
              cir::hasNoNonDebugUses(entry.getArgument(i))) {
            deadParams.set(i);
            ++numDead;
          }
        }
        if (numDead == 0)
          continue;

        SmallVector<Type> newInputTypes;
        SmallVector<Attribute> newFnArgAttrs;
        ArrayAttr oldFnArgAttrs = fn.getArgAttrsAttr();
        for (unsigned i = 0; i < numInputs; ++i) {
          if (deadParams.test(i))
            continue;
          newInputTypes.push_back(fty.getInput(i));
          if (oldFnArgAttrs && i < oldFnArgAttrs.size())
            newFnArgAttrs.push_back(oldFnArgAttrs[i]);
        }

        for (unsigned i = numInputs; i-- > 0;) {
          if (!deadParams.test(i))
            continue;
          releaseDebugUsesOfValue(entry.getArgument(i));
          entry.eraseArgument(i);
        }

        fn.setFunctionTypeAttr(TypeAttr::get(cir::FuncType::get(
            newInputTypes, fty.getReturnType(), /*isVarArg=*/false)));
        if (oldFnArgAttrs)
          fn.setArgAttrsAttr(newFnArgAttrs.empty()
                                 ? nullptr
                                 : builder.getArrayAttr(newFnArgAttrs));
        fn.removeAstAttr();

        for (cir::CallOp call : calls) {
          SmallVector<Value> newArgs;
          SmallVector<Attribute> newCallArgAttrs;
          auto oldCallArgAttrs = call->getAttrOfType<ArrayAttr>("arg_attrs");
          for (unsigned i = 0; i < numInputs; ++i) {
            if (deadParams.test(i))
              continue;
            newArgs.push_back(call.getArgOperand(i));
            if (oldCallArgAttrs && i < oldCallArgAttrs.size())
              newCallArgAttrs.push_back(oldCallArgAttrs[i]);
          }
          call->setOperands(newArgs);
          if (oldCallArgAttrs) {
            if (newCallArgAttrs.empty())
              call->removeAttr("arg_attrs");
            else
              call->setAttr("arg_attrs", builder.getArrayAttr(newCallArgAttrs));
          }
        }

        numDeadParamsRemoved += numDead;
        changed = true;
      }

      if (!changed)
        break;
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createDeadArgElimPass() {
  return std::make_unique<DeadArgElimPass>();
}
