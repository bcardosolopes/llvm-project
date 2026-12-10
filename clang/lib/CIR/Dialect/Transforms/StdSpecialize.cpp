//===- StdSpecialize.cpp - Clones of callees under facts about parameters -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "StdSpecialize.h"
#include "ContainerStateAnalysis.h"
#include "StdLibraryModel.h"

#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Builders.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Transforms/GreedyPatternRewriteDriver.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"

#define DEBUG_TYPE "cir-std-specialize"

using namespace mlir;

namespace cir::stdlib {

//===----------------------------------------------------------------------===//
// FactSpecializer
//===----------------------------------------------------------------------===//

void FactSpecializer::registerKind(FactKind kind) {
  kinds.push_back(std::move(kind));
}

const FactKind *FactSpecializer::lookupKind(mlir::StringAttr name) const {
  for (const FactKind &k : kinds)
    if (k.name == name.getValue())
      return &k;
  return nullptr;
}

/// A clone must not keep its original's debug information: LLVM attaches a
/// DISubprogram to one function only, and code or variables scoped to one
/// function's subprogram fail verification inside another. Objects built with
/// -fclangir-fat-objects-debug-info record the compile's subprogram on each
/// function (`cir.debug_subprogram`) and its local variables on allocas
/// (`cir.debug_local*`), and a module merged by cir-link carries scopes in its
/// locations. All of it is dropped; the lowering gives the clone a subprogram
/// of its own, as it does any function that has none.
static void dropDebugInfo(cir::FuncOp clone) {
  clone->removeAttr("cir.debug_subprogram");
  clone.walk([](mlir::Operation *op) {
    llvm::SmallVector<mlir::StringAttr> names;
    for (mlir::NamedAttribute attr : op->getDiscardableAttrs())
      if (attr.getName().getValue().starts_with("cir.debug_local"))
        names.push_back(attr.getName());
    for (mlir::StringAttr name : names)
      op->removeDiscardableAttr(name);
  });
  mlir::AttrTypeReplacer replacer;
  replacer.addReplacement(
      [](mlir::FusedLoc loc) -> std::optional<mlir::LocationAttr> {
        mlir::Attribute metadata = loc.getMetadata();
        if (!metadata || metadata.getDialect().getNamespace() != "llvm")
          return std::nullopt;
        return mlir::LocationAttr(
            mlir::FusedLoc::get(loc.getContext(), loc.getLocations()));
      });
  replacer.recursivelyReplaceElementsIn(clone, /*replaceAttrs=*/false,
                                        /*replaceLocs=*/true,
                                        /*replaceTypes=*/false);
}

static std::string memoKey(cir::FuncOp callee,
                           llvm::SmallVectorImpl<ParamFact> &facts,
                           bool escaped) {
  llvm::sort(facts, [](const ParamFact &a, const ParamFact &b) {
    if (a.param != b.param)
      return a.param < b.param;
    return a.kind.getValue() < b.kind.getValue();
  });
  std::string key;
  llvm::raw_string_ostream os(key);
  os << callee.getSymName() << (escaped ? "|e" : "|n");
  for (const ParamFact &f : facts) {
    os << "|" << f.param << ":" << f.kind.getValue() << ":";
    if (f.payload)
      f.payload.print(os);
  }
  return key;
}

static void dropComdat(cir::FuncOp fn) {
  fn.setComdat(false);
  fn->removeAttr("comdat_name");
}

static bool isLocalStackSlot(mlir::Value addr, cir::FuncOp fn) {
  addr = stripPointerCasts(addr);
  auto alloca = addr.getDefiningOp<cir::AllocaOp>();
  return alloca && alloca->getParentOfType<cir::FuncOp>() == fn;
}

/// Strictly total, non-trapping, non-throwing, effect-free void function:
/// safe to erase calls to even when the call site was wrapped in a synthetic
/// exception region (such as libstdc++ `~basic_string()` calling non-`noexcept`
/// `_M_dispose()` inside `cir.try synthetic { ... } catch all { terminate }`).
static bool isNoopVoidFunction(cir::FuncOp fn,
                               mlir::SymbolTableCollection &symbols,
                               unsigned depth = 8) {
  if (!fn || !isExactDefinition(fn))
    return false;
  fn = resolveAlias(fn, symbols);
  if (!fn || fn.isDeclaration() || !isExactDefinition(fn))
    return false;
  if (!fn.getFunctionType().hasVoidReturn() || depth == 0)
    return false;
  bool ok = true;
  fn.walk([&](mlir::Operation *op) {
    if (!ok)
      return mlir::WalkResult::interrupt();
    if (op == fn.getOperation())
      return mlir::WalkResult::advance();
    if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op)) {
      if (alloca.getDynAllocSize())
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op);
        g && mayRunThreadLocalInit(g)) {
      ok = false;
      return mlir::WalkResult::interrupt();
    }
    if (mlir::isa<cir::ReturnOp, cir::YieldOp, cir::ScopeOp,
                  cir::LifetimeStartOp, cir::LifetimeEndOp, cir::ConstantOp,
                  cir::GetMemberOp, cir::BaseClassAddrOp, cir::GetGlobalOp>(op))
      return mlir::WalkResult::advance();
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (!isLocalStackSlot(store.getAddr(), fn) || store.getIsVolatile() ||
          store.getMemOrder())
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (!isLocalStackSlot(load.getAddr(), fn) || load.getIsVolatile() ||
          load.getMemOrder())
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty()) {
        ok = false;
        return mlir::WalkResult::advance();
      }
      auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
          call, call.getCalleeAttr());
      if (!isNoopVoidFunction(callee, symbols, depth - 1))
        ok = false;
      return mlir::WalkResult::advance();
    }
    ok = false;
    return mlir::WalkResult::interrupt();
  });
  return ok;
}

static bool isDirectParamProjection(mlir::Value addr, cir::FuncOp fn) {
  for (unsigned hops = 0; addr && hops < 16; ++hops) {
    addr = stripPointerCasts(addr);
    if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(addr))
      return arg.getOwner()->isEntryBlock() &&
             arg.getOwner()->getParentOp() == fn.getOperation() &&
             arg.getArgNumber() == 0;
    if (auto ld = addr.getDefiningOp<cir::LoadOp>()) {
      // One hop through the entry parameter spill alloca (`%0 = alloca ptr;
      // store %arg0, %0; %1 = load %0`).
      auto slot =
          stripPointerCasts(ld.getAddr()).getDefiningOp<cir::AllocaOp>();
      if (!slot || slot->getParentOfType<cir::FuncOp>() != fn)
        return false;
      mlir::Value stored;
      for (mlir::Operation *u : slot.getResult().getUsers()) {
        if (auto st = mlir::dyn_cast<cir::StoreOp>(u);
            st && st.getAddr() == slot.getResult()) {
          if (stored)
            return false;
          stored = st.getValue();
        } else if (!mlir::isa<cir::LoadOp, cir::LifetimeStartOp,
                              cir::LifetimeEndOp>(u)) {
          return false;
        }
      }
      if (!stored)
        return false;
      addr = stored;
      continue;
    }
    if (auto m = addr.getDefiningOp<cir::GetMemberOp>()) {
      addr = m.getAddr();
      continue;
    }
    if (auto b = addr.getDefiningOp<cir::BaseClassAddrOp>()) {
      addr = b.getDerivedAddr();
      continue;
    }
    return false;
  }
  return false;
}

/// True when `tryOp` is a synthetic noexcept-enforcement try
/// (`cir.try synthetic { ... } catch all { terminate(); unreachable }`).
static bool isSyntheticTerminateTryOp(cir::TryOp tryOp) {
  if (!tryOp.getSynthetic() || tryOp.getCleanup() ||
      tryOp.getHandlerRegions().size() != 1)
    return false;
  auto handlerTypes = tryOp.getHandlerTypesAttr();
  if (!handlerTypes || handlerTypes.size() != 1 ||
      !mlir::isa<cir::CatchAllAttr>(handlerTypes[0]))
    return false;
  mlir::Region &handler = tryOp.getHandlerRegions().front();
  if (!llvm::hasSingleElement(handler))
    return false;
  bool sawTerminate = false, sawUnreachable = false;
  for (mlir::Operation &op : handler.front()) {
    if (mlir::isa<cir::CatchParamOp>(op))
      continue;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call.getCalleeAttr().getValue() != "_ZSt9terminatev")
        return false;
      sawTerminate = true;
      continue;
    }
    if (mlir::isa<cir::UnreachableOp>(op)) {
      sawUnreachable = true;
      continue;
    }
    return false;
  }
  return sawTerminate && sawUnreachable;
}

static bool isYieldOnlyRegionOp(mlir::Region &r) {
  if (r.empty())
    return true;
  if (!llvm::hasSingleElement(r))
    return false;
  mlir::Block &b = r.front();
  return llvm::hasSingleElement(b) && mlir::isa<cir::YieldOp>(b.front());
}

/// Strictly total, non-trapping, non-throwing, write-free single-parameter
/// observer (e.g., `small_vector::begin()` / `end()` reading only local slots
/// and direct members of `arg0`, never dereferencing a loaded pointer). Safe
/// to erase when its result is dead and `arg0` is a live `this` object.
static bool isTotalThisObserver(cir::FuncOp fn,
                                mlir::SymbolTableCollection &symbols,
                                unsigned depth = 8) {
  if (!fn || !isExactDefinition(fn))
    return false;
  fn = resolveAlias(fn, symbols);
  if (!fn || fn.isDeclaration() || !isExactDefinition(fn) || depth == 0)
    return false;
  if (fn.getFunctionBody().empty() ||
      fn.getFunctionBody().front().getNumArguments() != 1)
    return false;
  bool ok = true;
  std::function<void(mlir::Region &, bool)> walkRegion =
      [&](mlir::Region &region, bool inSynthTermTry) {
        for (mlir::Block &block : region) {
          for (mlir::Operation &opRef : block) {
            if (!ok)
              return;
            mlir::Operation *op = &opRef;
            if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
              if (!isSyntheticTerminateTryOp(tryOp)) {
                ok = false;
                return;
              }
              walkRegion(tryOp.getTryRegion(), /*inSynthTermTry=*/true);
              continue;
            }
            if (mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(op)) {
              for (mlir::Region &nested : op->getRegions()) {
                walkRegion(nested, inSynthTermTry);
                if (!ok)
                  return;
              }
              continue;
            }
            if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op)) {
              if (alloca.getDynAllocSize())
                ok = false;
              continue;
            }
            if (auto bin = mlir::dyn_cast<cir::BinOp>(op)) {
              if (bin.getKind() == cir::BinOpKind::Div ||
                  bin.getKind() == cir::BinOpKind::Rem)
                ok = false;
              continue;
            }
            if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
              switch (cast.getKind()) {
              case cir::CastKind::bitcast:
              case cir::CastKind::integral:
              case cir::CastKind::int_to_bool:
              case cir::CastKind::bool_to_int:
              case cir::CastKind::ptr_to_bool:
              case cir::CastKind::array_to_ptrdecay:
                continue;
              default:
                ok = false;
                return;
              }
            }
            if (mlir::isa<cir::ReturnOp, cir::YieldOp, cir::LifetimeStartOp,
                          cir::LifetimeEndOp, cir::ConstantOp, cir::GetMemberOp,
                          cir::BaseClassAddrOp, cir::UnaryOp, cir::CmpOp,
                          cir::SelectOp, cir::PtrStrideOp, cir::ShiftOp>(op))
              continue;
            if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
              if (!isLocalStackSlot(store.getAddr(), fn) ||
                  store.getIsVolatile() || store.getMemOrder())
                ok = false;
              continue;
            }
            if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
              if (load.getIsVolatile() || load.getMemOrder() ||
                  (!isLocalStackSlot(load.getAddr(), fn) &&
                   !isDirectParamProjection(load.getAddr(), fn)))
                ok = false;
              continue;
            }
            if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
              bool excOk =
                  (!call.getException() && call.getCleanup().empty()) ||
                  (inSynthTermTry && isYieldOnlyRegionOp(call.getCleanup()));
              if (call.isIndirect() || !excOk ||
                  call.getArgOperands().size() != 1 ||
                  !isDirectParamProjection(call.getArgOperands()[0], fn)) {
                ok = false;
                return;
              }
              auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
                  call, call.getCalleeAttr());
              if (!isTotalThisObserver(callee, symbols, depth - 1))
                ok = false;
              continue;
            }
            ok = false;
            return;
          }
        }
      };
  walkRegion(fn.getFunctionBody(), /*inSynthTermTry=*/false);
  return ok;
}

static bool canEraseInnerCall(cir::CallOp call) {
  if (call.getNumResults() && !call.getResult().use_empty())
    return false;
  if (call.getCleanup().empty())
    return true;
  if (auto tryOp = call->getParentOfType<cir::TryOp>()) {
    bool shared = false;
    tryOp.getTryRegion().walk([&](cir::CallOp other) {
      if (other != call && other->hasAttr("cir.share_synthetic_cleanup"))
        shared = true;
    });
    if (shared)
      return false;
  }
  return true;
}

static void eraseInnerCall(cir::CallOp call,
                           llvm::SmallDenseSet<mlir::Operation *> &erased) {
  mlir::Operation *parent = call->getParentOp();
  mlir::Block *block = call->getBlock();
  call->walk([&](cir::CallOp c) { erased.insert(c.getOperation()); });
  call.erase();
  if (auto tryOp = mlir::dyn_cast_if_present<cir::TryOp>(parent))
    if (tryOp.getSynthetic() && tryOp.getTryRegion().hasOneBlock() &&
        block == &tryOp.getTryRegion().front() &&
        block->getOperations().size() == 1 &&
        mlir::isa<cir::YieldOp>(block->front())) {
      tryOp->walk([&](cir::CallOp c) { erased.insert(c.getOperation()); });
      tryOp.erase();
    }
}

cir::FuncOp FactSpecializer::getOrCreate(cir::FuncOp callee,
                                         llvm::ArrayRef<ParamFact> factsIn,
                                         bool objectsEscaped, unsigned depth) {
  // An alias has no body of its own; specialize what it stands for.
  callee = callee ? resolveAlias(callee, symbols) : callee;
  // Only a body that is the code the call runs: a weak or other
  // interposable definition may be replaced at the link.
  if (!callee || callee.isDeclaration() || !isExactDefinition(callee) ||
      factsIn.empty() || depth > budget.depth)
    return nullptr;
  // The facts are applied in program order (noWriterBefore). A break or a
  // switch's break jumps forward and a continue stays in its loop, which
  // noWriterBefore already treats as running in any order, also out of a
  // cleanup scope body, whose cleanup region runs only on unwinding; other
  // control flow is not modeled. The facts would land in a copy of a body
  // whose block order is not its execution order (UnmodeledControlFlow.h).
  if (hasUnmodeledControlFlowForContainers(callee) ||
      cir::findUnmodeledControlFlowOrReturnsTwice(callee))
    return nullptr;
  llvm::SmallVector<ParamFact> facts(factsIn.begin(), factsIn.end());
  std::string key = memoKey(callee, facts, objectsEscaped);
  if (auto it = memo.find(key); it != memo.end())
    return it->second;
  memo[key] = nullptr; // Break recursion.
  if (numClones >= budget.perModule ||
      clonesPerCallee[callee] >= budget.perCallee)
    return nullptr;

  cir::FuncOp clone = callee.clone();
  dropDebugInfo(clone);
  std::string name =
      (callee.getSymName() + ".spec." +
       llvm::utohexstr(llvm::xxh3_64bits(llvm::StringRef(key)) & 0xffffffff))
          .str();
  clone->setAttr(mlir::SymbolTable::getSymbolAttrName(),
                 mlir::StringAttr::get(callee.getContext(), name));
  clone.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
  clone.setSymVisibility("private");
  dropComdat(clone);
  mlir::SymbolTable &table = symbols.getSymbolTable(module);
  // After the callee; it may be the last operation of the module.
  table.insert(clone, std::next(mlir::Block::iterator(callee)));

  SpecializeContext ctx(*this, clone, depth, objectsEscaped);
  bool changed = false;
  // Group facts by kind.
  llvm::SmallVector<mlir::StringAttr> kindNames;
  for (const ParamFact &f : facts)
    if (!llvm::is_contained(kindNames, f.kind))
      kindNames.push_back(f.kind);
  for (mlir::StringAttr kindName : kindNames) {
    const FactKind *kind = lookupKind(kindName);
    if (!kind)
      continue;
    llvm::SmallVector<ParamFact> mine;
    for (const ParamFact &f : facts)
      if (f.kind == kindName)
        mine.push_back(f);
    if (kind->apply && kind->apply(clone, mine, ctx)) {
      ctx.invalidateCaches();
      changed = true;
    }
  }

  // Forward facts into inner calls.
  llvm::SmallVector<cir::CallOp> inner;
  llvm::SmallDenseSet<mlir::Operation *> erased;
  clone.walk([&](cir::CallOp call) { inner.push_back(call); });
  for (cir::CallOp call : inner) {
    if (erased.contains(call.getOperation()) || !call->getBlock() ||
        call.isIndirect())
      continue;
    llvm::SmallVector<ParamFact> forwarded;
    for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
      std::optional<unsigned> p = ctx.traceToParam(operand);
      if (!p)
        continue;
      for (const ParamFact &f : facts) {
        if (f.param != *p)
          continue;
        const FactKind *kind = lookupKind(f.kind);
        if (kind && kind->forward && kind->forward(call, i, f, ctx))
          forwarded.push_back({unsigned(i), f.kind, f.payload});
      }
    }
    if (forwarded.empty()) {
      auto innerCallee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
          call, call.getCalleeAttr());
      if (isNoopVoidFunction(innerCallee, symbols) && canEraseInnerCall(call)) {
        eraseInnerCall(call, erased);
        ctx.invalidateCaches();
        changed = true;
      }
      continue;
    }
    auto innerCallee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
        call, call.getCalleeAttr());
    if (cir::FuncOp nested =
            getOrCreate(innerCallee, forwarded, objectsEscaped, depth + 1)) {
      if (isNoopVoidFunction(nested, symbols) && canEraseInnerCall(call)) {
        eraseInnerCall(call, erased);
        ctx.invalidateCaches();
      } else {
        call.setCalleeAttr(
            mlir::FlatSymbolRefAttr::get(nested.getSymNameAttr()));
      }
      changed = true;
    }
  }
  // Drop now-unused single-arg total observers on a tracked `this` parameter
  // (e.g., `begin()`/`end()` left dead after erasing trivial `std::destroy`).
  if (changed) {
    bool dropped = true;
    while (dropped) {
      dropped = false;
      llvm::SmallVector<cir::CallOp> deadObs;
      clone.walk([&](cir::CallOp call) {
        if (call.isIndirect() || !call.use_empty() || call.getException() ||
            !call.getCleanup().empty() || call.getArgOperands().size() != 1)
          return;
        std::optional<unsigned> p = ctx.traceToParam(call.getArgOperands()[0]);
        if (!p || !llvm::any_of(
                      facts, [&](const ParamFact &f) { return f.param == *p; }))
          return;
        auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
            call, call.getCalleeAttr());
        if (isTotalThisObserver(callee, symbols))
          deadObs.push_back(call);
      });
      for (cir::CallOp call : deadObs) {
        call.erase();
        dropped = true;
      }
    }
  }

  LLVM_DEBUG(llvm::dbgs() << "specialize " << callee.getSymName() << " depth "
                          << depth << (changed ? " changed" : " unchanged")
                          << "\n");
  if (changed)
    simplifyConstantBranches(clone);
  if (!changed) {
    table.erase(clone);
    return nullptr;
  }
  ++numClones;
  ++clonesPerCallee[callee];
  clones.push_back(clone);
  memo[key] = clone;
  return clone;
}

bool FactSpecializer::specializeCall(cir::CallOp call,
                                     llvm::ArrayRef<ParamFact> facts,
                                     bool objectsEscaped) {
  if (call.isIndirect())
    return false;
  auto callee =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  cir::FuncOp clone = getOrCreate(callee, facts, objectsEscaped);
  if (!clone)
    return false;
  call.setCalleeAttr(mlir::FlatSymbolRefAttr::get(clone.getSymNameAttr()));
  return true;
}

void FactSpecializer::eraseUnusedClones() {
  // Repeat: erasing a clone can leave its own nested clones unused.
  bool erased = true;
  while (erased) {
    erased = false;
    for (cir::FuncOp &clone : clones) {
      if (!clone)
        continue;
      if (mlir::SymbolTable::symbolKnownUseEmpty(clone, module)) {
        symbols.getSymbolTable(module).erase(clone);
        clone = nullptr;
        erased = true;
      }
    }
  }
}

//===----------------------------------------------------------------------===//
// Simplification
//===----------------------------------------------------------------------===//

static std::optional<bool> constantBool(mlir::Value v) {
  if (auto c = v.getDefiningOp<cir::ConstantOp>()) {
    if (auto b = mlir::dyn_cast<cir::BoolAttr>(c.getValue()))
      return b.getValue();
    return std::nullopt;
  }
  if (auto cast = v.getDefiningOp<cir::CastOp>();
      cast && cast.getKind() == cir::CastKind::int_to_bool) {
    if (auto c = cast.getSrc().getDefiningOp<cir::ConstantOp>())
      if (auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue()))
        return !i.getValue().isZero();
    return std::nullopt;
  }
  if (auto un = v.getDefiningOp<cir::UnaryOp>();
      un && un.getKind() == cir::UnaryOpKind::Not) {
    if (auto b = constantBool(un.getInput()))
      return !*b;
    return std::nullopt;
  }
  return std::nullopt;
}

/// Move the single block of `region` before `op`, dropping its terminator.
/// Returns false (and changes nothing) unless the region is one block ending
/// in a plain cir.yield.
static bool inlineRegionBefore(mlir::Region &region, mlir::Operation *op,
                               llvm::SmallVectorImpl<mlir::Value> &yielded) {
  if (region.empty()) {
    return true;
  }
  if (!region.hasOneBlock())
    return false;
  mlir::Block &block = region.front();
  auto yield = mlir::dyn_cast<cir::YieldOp>(block.getTerminator());
  if (!yield)
    return false;
  // Regions with their own allocas are scopes; leave them.
  for (mlir::Operation &inner : block)
    if (mlir::isa<cir::AllocaOp>(inner))
      return false;
  yielded.assign(yield.getOperands().begin(), yield.getOperands().end());
  yield.erase();
  op->getBlock()->getOperations().splice(op->getIterator(),
                                         block.getOperations());
  return true;
}

bool simplifyConstantBranches(cir::FuncOp fn) {
  bool changed = false;
  bool again = true;
  while (again) {
    again = false;
    // Fold constants (no patterns: only op folders and dead-op removal).
    {
      mlir::RewritePatternSet none(fn.getContext());
      mlir::GreedyRewriteConfig config;
      config.setRegionSimplificationLevel(
          mlir::GreedySimplifyRegionLevel::Disabled);
      bool folded = false;
      (void)mlir::applyPatternsGreedily(fn.getOperation(), std::move(none),
                                        config, &folded);
      changed |= folded;
    }
    // Forward single-store constant local slots (e.g., `tmp.try.call.res` left
    // after folding a synthetic-try predicate call to 0).
    if (fn.getFunctionBody().hasOneBlock()) {
      mlir::Block &body = fn.getFunctionBody().front();
      llvm::SmallVector<cir::AllocaOp> allocas;
      for (mlir::Operation &op : body)
        if (auto a = mlir::dyn_cast<cir::AllocaOp>(op))
          allocas.push_back(a);
      for (cir::AllocaOp a : allocas) {
        cir::StoreOp singleStore;
        llvm::SmallVector<cir::LoadOp> loads;
        llvm::SmallVector<cir::LifetimeEndOp> lifetimeEnds;
        bool ok = true;
        for (mlir::Operation *u : a.getResult().getUsers()) {
          if (auto st = mlir::dyn_cast<cir::StoreOp>(u);
              st && st.getAddr() == a.getResult() && !st.getIsVolatile() &&
              !st.getMemOrder() && st->getBlock() == &body) {
            if (singleStore) {
              ok = false;
              break;
            }
            singleStore = st;
          } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(u);
                     ld && ld.getAddr() == a.getResult() &&
                     !ld.getIsVolatile() && !ld.getMemOrder() &&
                     ld->getBlock() == &body) {
            loads.push_back(ld);
          } else if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u);
                     le && le->getBlock() == &body) {
            lifetimeEnds.push_back(le);
          } else if (!mlir::isa<cir::LifetimeStartOp>(u)) {
            ok = false;
            break;
          }
        }
        if (!ok || !singleStore || loads.empty())
          continue;
        auto cst = singleStore.getValue().getDefiningOp<cir::ConstantOp>();
        if (!cst || cst->getBlock() != &body)
          continue;
        if (llvm::any_of(loads, [&](cir::LoadOp ld) {
              return !singleStore->isBeforeInBlock(ld) ||
                     llvm::any_of(lifetimeEnds, [&](cir::LifetimeEndOp le) {
                       return !ld->isBeforeInBlock(le);
                     });
            }))
          continue;
        for (cir::LoadOp ld : loads) {
          ld.getResult().replaceAllUsesWith(cst.getResult());
          ld.erase();
        }
        singleStore.erase();
        changed = again = true;
      }
    }
    llvm::SmallVector<mlir::Operation *> branches;
    fn.walk([&](mlir::Operation *op) {
      if (mlir::isa<cir::IfOp, cir::TernaryOp>(op))
        branches.push_back(op);
    });
    for (mlir::Operation *op : branches) {
      if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
        auto c = constantBool(ifOp.getCondition());
        if (!c)
          continue;
        mlir::Region &taken = *c ? ifOp.getThenRegion() : ifOp.getElseRegion();
        llvm::SmallVector<mlir::Value> yielded;
        if (inlineRegionBefore(taken, op, yielded)) {
          // The verifier makes an if with results yield them in both regions.
          assert(yielded.size() == op->getNumResults() &&
                 "a cir.if yields one value per result");
          op->replaceAllUsesWith(yielded);
          op->erase();
          changed = again = true;
          continue;
        }
        // Top-level early return (`if (true) return ...; <dead tail>`): splice
        // the returning block and drop the unreachable tail of this single-
        // block function.
        if (op->getNumResults() == 0 &&
            op->getParentOp() == fn.getOperation() &&
            fn.getFunctionBody().hasOneBlock() && taken.hasOneBlock() &&
            mlir::isa<cir::ReturnOp>(taken.front().getTerminator()) &&
            llvm::none_of(taken.front(), [](mlir::Operation &inner) {
              return mlir::isa<cir::AllocaOp>(inner);
            })) {
          mlir::Block &body = fn.getFunctionBody().front();
          llvm::SmallVector<mlir::Operation *> tail;
          for (mlir::Operation *cur = op->getNextNode(); cur;
               cur = cur->getNextNode())
            tail.push_back(cur);
          for (mlir::Operation *deadOp : llvm::reverse(tail))
            deadOp->erase();
          body.getOperations().splice(op->getIterator(),
                                      taken.front().getOperations());
          op->erase();
          changed = again = true;
          break;
        }
      } else if (auto ternary = mlir::dyn_cast<cir::TernaryOp>(op)) {
        auto c = constantBool(ternary.getCond());
        if (!c)
          continue;
        mlir::Region &taken =
            *c ? ternary.getTrueRegion() : ternary.getFalseRegion();
        llvm::SmallVector<mlir::Value> yielded;
        if (taken.empty() || !inlineRegionBefore(taken, op, yielded))
          continue;
        if (yielded.size() != op->getNumResults())
          continue;
        op->replaceAllUsesWith(yielded);
        op->erase();
        changed = again = true;
      }
    }
  }
  // Erase what became dead, innermost uses first.
  bool erased = true;
  while (erased) {
    erased = false;
    llvm::SmallVector<mlir::Operation *> dead;
    fn.walk([&](mlir::Operation *op) {
      if (op != fn.getOperation() && mlir::isOpTriviallyDead(op))
        dead.push_back(op);
    });
    for (mlir::Operation *op : llvm::reverse(dead)) {
      if (!op->use_empty())
        continue;
      op->erase();
      erased = changed = true;
    }
  }
  return changed;
}

bool isEffectFreeVoidFunction(cir::FuncOp fn,
                              mlir::SymbolTableCollection &symbols,
                              WriteFreeCache &cache) {
  if (!fn || fn.isDeclaration())
    return false;
  if (!fn.getFunctionType().hasVoidReturn())
    return false;
  return isWriteFreeFunction(fn, symbols, cache);
}

bool isEffectFreeDestructor(cir::FuncOp fn,
                            mlir::SymbolTableCollection &symbols) {
  if (!fn || fn.isDeclaration())
    return false;
  if (!fn.getFunctionType().hasVoidReturn())
    return false;
  return touchesOnlyLocalsAndObject(fn, symbols);
}

//===----------------------------------------------------------------------===//
// Fact kinds of this layer
//===----------------------------------------------------------------------===//

static std::optional<StdFnTag> calleeTag(cir::CallOp call,
                                         mlir::SymbolTableCollection &symbols) {
  if (call.isIndirect())
    return std::nullopt;
  auto callee =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  if (!callee)
    return std::nullopt;
  std::optional<StdFnTag> tag = classifyFunction(callee);
  // The audit rule: no fact of a family whose model is not audited.
  if (tag && !isAudited(tag->family))
    return std::nullopt;
  return tag;
}

/// A direct call to a function defined in the module (not a library
/// member), receiving the fact's object before any writer of it: the fact
/// holds on the callee's entry.
static bool forwardsToUserCallee(cir::CallOp inner, const ParamFact &fact,
                                 SpecializeContext &ctx) {
  if (!ctx.getSpecializer().getBudget().forwardIntoUserCallees ||
      inner.isIndirect() || isIdentityCall(inner, ctx.getSymbols()))
    return false;
  auto callee = ctx.getSymbols().lookupNearestSymbolFrom<cir::FuncOp>(
      inner, inner.getCalleeAttr());
  callee = callee ? resolveAlias(callee, ctx.getSymbols()) : callee;
  if (!callee || callee.isDeclaration() || classifyFunction(callee))
    return false;
  // The object in two arguments lets the callee write it through one
  // parameter and read it through the other.
  const llvm::DenseSet<mlir::Value> &derived = ctx.getDerived(fact.param);
  unsigned reaching =
      llvm::count_if(inner.getArgOperands(), [&](mlir::Value v) {
        return ctx.traceToParam(v) == fact.param || derived.count(v);
      });
  if (reaching > 1)
    return false;
  return ctx.noWriterBefore(fact.param, inner);
}

/// What a member that tests the representation returns on an object whose
/// elements are inline (libc++'s __is_long on a short string), from the model
/// of its family.
static std::optional<bool> inlineValue(StdFnTag tag) {
  const LibraryModel *model = getModel(tag.family);
  return model ? model->valueWhenInline(tag.family, tag.member) : std::nullopt;
}

FactKind makeShortStringKind() {
  FactKind kind;
  kind.name = "short";
  kind.apply = [](cir::FuncOp clone, llvm::ArrayRef<ParamFact> facts,
                  SpecializeContext &ctx) {
    bool changed = false;
    llvm::SmallVector<std::pair<cir::CallOp, bool>> predicates;
    clone.walk([&](cir::CallOp call) {
      auto tag = calleeTag(call, ctx.getSymbols());
      std::optional<bool> value = tag ? inlineValue(*tag) : std::nullopt;
      if (value && call.getArgOperands().size() == 1 &&
          call.getNumResults() == 1)
        predicates.push_back({call, *value});
    });
    for (auto [call, value] : predicates) {
      mlir::Value receiver = call.getArgOperands()[0];
      while (auto base = receiver.getDefiningOp<cir::BaseClassAddrOp>())
        receiver = base.getDerivedAddr();
      std::optional<unsigned> p = ctx.traceToParam(receiver);
      if (!p)
        continue;
      if (!llvm::any_of(facts,
                        [&](const ParamFact &f) { return f.param == *p; }))
        continue;
      auto callee = ctx.getSymbols().lookupNearestSymbolFrom<cir::FuncOp>(
          call, call.getCalleeAttr());
      if (!isWriteFreeFunction(callee, ctx.getSymbols(),
                               ctx.getWriteFreeCache()))
        continue;
      cir::TryOp synthTry;
      if (call.getException() || !call.getCleanup().empty()) {
        auto parentTry =
            mlir::dyn_cast_if_present<cir::TryOp>(call->getParentOp());
        if (!parentTry || !isSyntheticTerminateTryOp(parentTry) ||
            !isYieldOnlyRegionOp(call.getCleanup()) ||
            !isTotalThisObserver(callee, ctx.getSymbols()))
          continue;
        synthTry = parentTry;
      }
      if (!ctx.noWriterBefore(*p, call)) {
        LLVM_DEBUG({
          llvm::dbgs() << "  writer before predicate in " << clone.getSymName()
                       << ":\n";
          for (mlir::Operation *w : ctx.getWriters(*p))
            llvm::dbgs() << "    " << *w << "\n";
        });
        continue;
      }
      cir::CIRBaseBuilderTy builder(*call.getContext());
      builder.setInsertionPoint(call);
      mlir::Type resTy = call.getResult().getType();
      mlir::Value replacement;
      if (mlir::isa<cir::BoolType>(resTy)) {
        replacement = builder.getBool(value, call.getLoc());
      } else if (!value) {
        if (auto intTy = mlir::dyn_cast<cir::IntType>(resTy))
          replacement = builder.create<cir::ConstantOp>(
              call.getLoc(), cir::IntAttr::get(intTy, 0));
      }
      if (!replacement)
        continue;
      call.getResult().replaceAllUsesWith(replacement);
      call.erase();
      // If erasing the sole throwing call left a synthetic terminate try with
      // no remaining calls or throws, inline its try region and drop the dead
      // terminate handler.
      if (synthTry) {
        bool hasThrow = false;
        synthTry.getTryRegion().walk([&](mlir::Operation *inner) {
          if (mlir::isa<cir::CallOp, cir::ThrowOp, cir::TryOp>(inner))
            hasThrow = true;
        });
        llvm::SmallVector<mlir::Value> yielded;
        if (!hasThrow && synthTry->getNumResults() == 0 &&
            inlineRegionBefore(synthTry.getTryRegion(), synthTry, yielded))
          synthTry.erase();
      }
      ctx.invalidateCaches();
      changed = true;
    }
    return changed;
  };
  kind.forward = [](cir::CallOp inner, unsigned operand, const ParamFact &fact,
                    SpecializeContext &ctx) {
    auto info = classifyStdCall(inner, ctx.getSymbols());
    if (!info)
      return forwardsToUserCallee(inner, fact, ctx);
    StdKind k = getKind(info->family);
    if (k != StdKind::String) {
      const LibraryModel *model = getModel(info->family);
      if (k != StdKind::Sequence || !model ||
          model->tierRule(info->family) != TierRule::SizeThreshold)
        return false;
    }
    if (inlineValue({info->family, info->member}))
      return false; // apply() folds it in place.
    bool objectRole =
        operand == info->objectOperand ||
        (info->otherObjectOperand && operand == *info->otherObjectOperand);
    if (!objectRole)
      return false;
    return ctx.noWriterBefore(fact.param, inner);
  };
  return kind;
}

struct StrongOrderingValues {
  int64_t less;
  int64_t equal;
  int64_t greater;
};

static std::optional<StrongOrderingValues>
extractStrongOrderingValues(const clang::FunctionDecl *fd, mlir::Type resTy) {
  auto recTy = mlir::dyn_cast<cir::RecordType>(resTy);
  if (!fd || !recTy || recTy.getMembers().size() != 1)
    return std::nullopt;
  auto fieldTy = mlir::dyn_cast<cir::IntType>(recTy.getMembers()[0]);
  if (!fieldTy || fieldTy.getWidth() != 8 || !fieldTy.isSigned())
    return std::nullopt;
  const auto *ordRD =
      fd->getReturnType().getCanonicalType()->getAsCXXRecordDecl();
  if (!ordRD || !ordRD->isInStdNamespace() || !ordRD->getIdentifier() ||
      ordRD->getName() != "strong_ordering")
    return std::nullopt;
  clang::ASTContext &astCtx = fd->getASTContext();
  auto evalMember = [&](llvm::StringRef name) -> std::optional<int64_t> {
    auto res = ordRD->lookup(&astCtx.Idents.get(name));
    if (!res.isSingleResult())
      return std::nullopt;
    const auto *vd = llvm::dyn_cast<clang::VarDecl>(res.front());
    if (!vd || !vd->isStaticDataMember())
      return std::nullopt;
    const clang::VarDecl *def = vd->getDefinition();
    const clang::APValue *ap = def ? def->evaluateValue() : vd->evaluateValue();
    if (!ap || !ap->isStruct() || ap->getStructNumFields() != 1)
      return std::nullopt;
    const clang::APValue &f0 = ap->getStructField(0);
    if (!f0.isInt())
      return std::nullopt;
    int64_t v = f0.getInt().getSExtValue();
    if (v < -128 || v > 127)
      return std::nullopt;
    return v;
  };
  auto l = evalMember("less");
  auto e = evalMember("equal");
  auto g = evalMember("greater");
  if (!l || !e || !g || *l == *e || *e == *g || *l == *g)
    return std::nullopt;
  return StrongOrderingValues{*l, *e, *g};
}

FactKind makeLiteralStringKind() {
  FactKind kind;
  kind.name = "literal";
  kind.apply = [](cir::FuncOp clone, llvm::ArrayRef<ParamFact> facts,
                  SpecializeContext &ctx) {
    enum class FoldKind : uint8_t {
      Bool,
      UInt,
      SInt,
      SearchNpos,
      StrongOrdering
    };
    struct Fold {
      cir::CallOp call;
      FoldKind kind;
      uint64_t value;
    };
    auto isConstZero = [](mlir::Value v) {
      auto c = v.getDefiningOp<cir::ConstantOp>();
      if (!c)
        return false;
      auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
      return ia && ia.getValue().isZero();
    };
    auto onlySignTested = [&](mlir::Value res) {
      for (mlir::Operation *u : cir::nonDebugUsers(res)) {
        if (auto cast = mlir::dyn_cast<cir::CastOp>(u)) {
          if (cast.getKind() == cir::CastKind::int_to_bool)
            continue;
          return false;
        }
        if (auto cmpOp = mlir::dyn_cast<cir::CmpOp>(u)) {
          if ((cmpOp.getLhs() == res && isConstZero(cmpOp.getRhs())) ||
              (cmpOp.getRhs() == res && isConstZero(cmpOp.getLhs())))
            continue;
          return false;
        }
        return false;
      }
      return true;
    };
    auto isConstCharPtr = [](clang::QualType t) {
      auto *pt = t.getCanonicalType()->getAs<clang::PointerType>();
      return pt && pt->getPointeeType()->isCharType() &&
             pt->getPointeeType().isConstQualified();
    };
    auto constByte = [](mlir::Value v) -> std::optional<char> {
      auto c = v.getDefiningOp<cir::ConstantOp>();
      if (!c)
        return std::nullopt;
      auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
      auto ty = mlir::dyn_cast<cir::IntType>(c.getType());
      if (!ia || !ty || ty.getWidth() != 8)
        return std::nullopt;
      return static_cast<char>(ia.getValue().getZExtValue());
    };
    struct LoadFold {
      cir::CallOp call;
      cir::LoadOp load;
      cir::PtrStrideOp stride;
      uint8_t byte;
    };
    bool changed = false;
    for (unsigned round = 0; round < 16; ++round) {
      llvm::SmallVector<Fold> folds;
      llvm::SmallVector<LoadFold> loadFolds;
      clone.walk([&](cir::CallOp call) {
        if (call.getNumResults() != 1 || call.getException() ||
            !call.getCleanup().empty())
          return;
        auto info = classifyStdCall(call, ctx.getSymbols());
        if (!info || !isAudited(info->family))
          return;
        StdKind famKind = getKind(info->family);
        if (famKind != StdKind::String && famKind != StdKind::View)
          return;
        auto isStdCharTraits = [](clang::QualType ty) {
          const auto *tspec =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  ty.getCanonicalType()->getAsCXXRecordDecl());
          if (!tspec || !tspec->getIdentifier() ||
              tspec->getName() != "char_traits" ||
              tspec->getTemplateArgs().size() != 1 ||
              tspec->getTemplateArgs()[0].getKind() !=
                  clang::TemplateArgument::Type ||
              !tspec->getTemplateArgs()[0].getAsType()->isCharType())
            return false;
          const clang::DeclContext *dc = tspec->getDeclContext();
          while (dc && dc->isInlineNamespace())
            dc = dc->getParent();
          const auto *ns = llvm::dyn_cast_or_null<clang::NamespaceDecl>(dc);
          return ns && ns->getName() == "std" &&
                 ns->getParent()->isTranslationUnit();
        };
        auto isCharViewRD = [&](const clang::CXXRecordDecl *rd) {
          const auto *spec =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  rd);
          if (!spec || !spec->getIdentifier())
            return false;
          if (spec->getName() == "basic_string_view" &&
              spec->getTemplateArgs().size() == 2 &&
              spec->getTemplateArgs()[0].getKind() ==
                  clang::TemplateArgument::Type &&
              spec->getTemplateArgs()[0].getAsType()->isCharType() &&
              spec->getTemplateArgs()[1].getKind() ==
                  clang::TemplateArgument::Type &&
              isStdCharTraits(spec->getTemplateArgs()[1].getAsType()))
            return true;
          if (spec->getName() == "Range" &&
              spec->getTemplateArgs().size() == 1 &&
              spec->getTemplateArgs()[0].getKind() ==
                  clang::TemplateArgument::Type) {
            auto *pt = spec->getTemplateArgs()[0]
                           .getAsType()
                           .getCanonicalType()
                           ->getAs<clang::PointerType>();
            return pt && pt->getPointeeType().isConstQualified() &&
                   pt->getPointeeType()->isCharType();
          }
          return false;
        };
        if (famKind == StdKind::View) {
          const clang::FunctionDecl *cfd = getFunctionDecl(info->callee);
          if (!cfd)
            return;
          if (const auto *cmd = llvm::dyn_cast<clang::CXXMethodDecl>(cfd)) {
            if (!isCharViewRD(cmd->getParent()))
              return;
          } else {
            if (cfd->getNumParams() != 2)
              return;
            auto paramIsCharView = [&](unsigned idx) {
              clang::QualType pt = cfd->getParamDecl(idx)->getType();
              if (auto *rt = pt.getCanonicalType()
                                 ->getAs<clang::LValueReferenceType>())
                pt = rt->getPointeeType();
              return isCharViewRD(pt->getAsCXXRecordDecl());
            };
            if (info->cstrOperand) {
              unsigned viewIdx = *info->cstrOperand == 0 ? 1u : 0u;
              if (!paramIsCharView(viewIdx))
                return;
            } else if (!paramIsCharView(0) || !paramIsCharView(1)) {
              return;
            }
          }
        }
        auto literalFor =
            [&](mlir::Value obj) -> std::optional<llvm::StringRef> {
          std::optional<unsigned> p = ctx.traceToParam(obj);
          if (!p)
            return std::nullopt;
          for (const ParamFact &f : facts)
            if (f.param == *p)
              if (auto text =
                      mlir::dyn_cast_if_present<mlir::StringAttr>(f.payload))
                if (ctx.noWriterBefore(*p, call))
                  return text.getValue();
          return std::nullopt;
        };
        auto stripCasts = [](mlir::Value v) {
          while (auto c = v.getDefiningOp<cir::CastOp>())
            v = c.getSrc();
          return v;
        };
        auto isNonInterposableConstGlobal = [](cir::GlobalOp g) {
          if (!g || !g.getConstant() || g.getTlsModel() ||
              !g.getCtorRegion().empty() || !g.getDtorRegion().empty())
            return false;
          auto lnk = g.getLinkage();
          return lnk == cir::GlobalLinkageKind::InternalLinkage ||
                 lnk == cir::GlobalLinkageKind::PrivateLinkage ||
                 (g.getDsoLocal() &&
                  (lnk == cir::GlobalLinkageKind::ExternalLinkage ||
                   lnk == cir::GlobalLinkageKind::LinkOnceODRLinkage ||
                   lnk == cir::GlobalLinkageKind::WeakODRLinkage));
        };
        auto extractConstCharGlobal =
            [&](cir::GlobalViewAttr gv, mlir::FlatSymbolRefAttr &outSym,
                uint64_t &outOff) -> std::optional<std::string> {
          if (!gv)
            return std::nullopt;
          uint64_t off = 0;
          if (mlir::ArrayAttr indices = gv.getIndices()) {
            if (indices.size() > 1)
              return std::nullopt;
            if (indices.size() == 1) {
              auto ia = mlir::dyn_cast<mlir::IntegerAttr>(indices[0]);
              if (!ia || ia.getValue().isNegative() ||
                  ia.getValue().getActiveBits() > 64)
                return std::nullopt;
              off = ia.getValue().getZExtValue();
            }
          }
          auto target = ctx.getSymbols().lookupNearestSymbolFrom<cir::GlobalOp>(
              call, gv.getSymbol());
          if (!isNonInterposableConstGlobal(target))
            return std::nullopt;
          auto arrTy = mlir::dyn_cast<cir::ArrayType>(target.getSymType());
          auto eltTy =
              arrTy ? mlir::dyn_cast<cir::IntType>(arrTy.getElementType())
                    : cir::IntType();
          if (!eltTy || eltTy.getWidth() != 8)
            return std::nullopt;
          mlir::Attribute init = target.getInitialValueAttr();
          if (!init)
            return std::nullopt;
          std::string bytes;
          if (auto ca = mlir::dyn_cast<cir::ConstArrayAttr>(init)) {
            if (auto sa = mlir::dyn_cast<mlir::StringAttr>(ca.getElts())) {
              bytes = sa.getValue().str();
            } else if (auto arr =
                           mlir::dyn_cast<mlir::ArrayAttr>(ca.getElts())) {
              bytes.reserve(arr.size());
              for (mlir::Attribute elem : arr) {
                auto ie = mlir::dyn_cast<cir::IntAttr>(elem);
                if (!ie || ie.getBitWidth() != 8)
                  return std::nullopt;
                bytes.push_back(
                    static_cast<char>(ie.getValue().getZExtValue() & 0xff));
              }
            } else {
              return std::nullopt;
            }
          } else if (mlir::isa<cir::ZeroAttr>(init)) {
            if (arrTy.getSize() > (1u << 20))
              return std::nullopt;
            bytes.assign(arrTy.getSize(), '\0');
          } else {
            return std::nullopt;
          }
          if (bytes.size() != arrTy.getSize() || off > bytes.size())
            return std::nullopt;
          outSym = gv.getSymbol();
          outOff = off;
          return bytes;
        };
        auto resolveConstGlobalViewRD =
            [&](mlir::Value arg, const clang::CXXRecordDecl *rd,
                bool byRef) -> std::optional<std::string> {
          if (!rd || !isCharViewRD(rd) || !rd->hasDefinition() ||
              rd->getNumBases() != 0)
            return std::nullopt;
          cir::GetGlobalOp gg;
          if (byRef) {
            gg = stripCasts(arg).getDefiningOp<cir::GetGlobalOp>();
          } else if (auto ld = arg.getDefiningOp<cir::LoadOp>();
                     ld && !ld.getIsVolatile() && !ld.getMemOrder()) {
            mlir::Value ldBase = stripCasts(ld.getAddr());
            if (auto directGG = ldBase.getDefiningOp<cir::GetGlobalOp>()) {
              gg = directGG;
            } else if (auto tmp = ldBase.getDefiningOp<cir::AllocaOp>()) {
              cir::CopyOp singleCopy;
              llvm::SmallVector<cir::LifetimeEndOp, 2> tmpEnds;
              bool okTmp = true;
              for (mlir::Operation *u : cir::nonDebugUsers(tmp.getResult())) {
                if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
                  tmpEnds.push_back(le);
                  continue;
                }
                if (mlir::isa<cir::LoadOp, cir::LifetimeStartOp>(u))
                  continue;
                if (auto c = mlir::dyn_cast<cir::CopyOp>(u);
                    c && c.getDst() == tmp.getResult() && !singleCopy) {
                  singleCopy = c;
                  continue;
                }
                okTmp = false;
                break;
              }
              if (okTmp && singleCopy &&
                  singleCopy->getBlock() == ld->getBlock() &&
                  singleCopy->isBeforeInBlock(ld)) {
                bool ended = false;
                for (cir::LifetimeEndOp le : tmpEnds)
                  if (le->getBlock() == ld->getBlock() &&
                      singleCopy->isBeforeInBlock(le) &&
                      le->isBeforeInBlock(ld))
                    ended = true;
                if (!ended)
                  gg = stripCasts(singleCopy.getSrc())
                           .getDefiningOp<cir::GetGlobalOp>();
              }
            }
          }
          if (!gg)
            return std::nullopt;
          auto g = ctx.getSymbols().lookupNearestSymbolFrom<cir::GlobalOp>(
              call, gg.getNameAttr());
          if (!isNonInterposableConstGlobal(g) ||
              !mlir::isa<cir::RecordType>(g.getSymType()))
            return std::nullopt;
          mlir::Attribute init = g.getInitialValueAttr();
          if (!init)
            return std::nullopt;
          if (mlir::isa<cir::ZeroAttr>(init))
            return std::string("");
          auto cr = mlir::dyn_cast<cir::ConstRecordAttr>(init);
          if (!cr || cr.getMembers().size() != 2)
            return std::nullopt;
          llvm::SmallVector<const clang::FieldDecl *, 2> fields;
          for (const clang::FieldDecl *f : rd->fields())
            fields.push_back(f);
          if (fields.size() != 2)
            return std::nullopt;
          auto isCharPtrField = [](const clang::FieldDecl *f) {
            clang::QualType t = f->getType().getCanonicalType();
            return t->isPointerType() &&
                   t->getPointeeType().getUnqualifiedType()->isCharType();
          };
          auto isUIntField = [](const clang::FieldDecl *f) {
            return f->getType().getCanonicalType()->isUnsignedIntegerType();
          };
          auto isNullPtrAttr = [](mlir::Attribute a) {
            auto cp = mlir::dyn_cast<cir::ConstPtrAttr>(a);
            return cp && cp.isNullValue();
          };
          mlir::Attribute m0 = cr.getMembers()[0];
          mlir::Attribute m1 = cr.getMembers()[1];
          bool isPtrLen = isCharPtrField(fields[0]) && isUIntField(fields[1]);
          bool isLenPtr = isUIntField(fields[0]) && isCharPtrField(fields[1]);
          bool isPtrPtr =
              isCharPtrField(fields[0]) && isCharPtrField(fields[1]);
          if (isPtrLen || isLenPtr) {
            auto lenAttr = mlir::dyn_cast<cir::IntAttr>(isPtrLen ? m1 : m0);
            mlir::Attribute ptrAttr = isPtrLen ? m0 : m1;
            if (!lenAttr || lenAttr.isSigned())
              return std::nullopt;
            uint64_t len = lenAttr.getUInt();
            if (len == 0) {
              if (isNullPtrAttr(ptrAttr) ||
                  mlir::isa<cir::GlobalViewAttr>(ptrAttr))
                return std::string("");
              return std::nullopt;
            }
            mlir::FlatSymbolRefAttr sym;
            uint64_t off = 0;
            auto bytes = extractConstCharGlobal(
                mlir::dyn_cast<cir::GlobalViewAttr>(ptrAttr), sym, off);
            if (!bytes || len > bytes->size() - off)
              return std::nullopt;
            return bytes->substr(off, len);
          }
          if (isPtrPtr) {
            if (isNullPtrAttr(m0) && isNullPtrAttr(m1))
              return std::string("");
            mlir::FlatSymbolRefAttr sym0, sym1;
            uint64_t off0 = 0, off1 = 0;
            auto b0 = extractConstCharGlobal(
                mlir::dyn_cast<cir::GlobalViewAttr>(m0), sym0, off0);
            auto b1 = extractConstCharGlobal(
                mlir::dyn_cast<cir::GlobalViewAttr>(m1), sym1, off1);
            if (!b0 || !b1 || sym0 != sym1 || off0 > off1)
              return std::nullopt;
            return b0->substr(off0, off1 - off0);
          }
          return std::nullopt;
        };
        auto resolveConstGlobalViewArg =
            [&](mlir::Value arg,
                clang::QualType paramTy) -> std::optional<std::string> {
          clang::QualType canon = paramTy.getCanonicalType();
          if (auto *rt = canon->getAs<clang::LValueReferenceType>()) {
            if (!rt->getPointeeType().isConstQualified())
              return std::nullopt;
            return resolveConstGlobalViewRD(
                arg, rt->getPointeeType()->getAsCXXRecordDecl(),
                /*byRef=*/true);
          }
          return resolveConstGlobalViewRD(arg, canon->getAsCXXRecordDecl(),
                                          /*byRef=*/false);
        };
        auto resolveUnsignedConst =
            [](mlir::Value v) -> std::optional<uint64_t> {
          if (auto n = resolveConstantInt(v))
            return n;
          auto c = v.getDefiningOp<cir::ConstantOp>();
          auto ia =
              c ? mlir::dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
          auto it =
              ia ? mlir::dyn_cast<cir::IntType>(ia.getType()) : cir::IntType();
          if (!ia || !it || it.isSigned() || ia.getValue().getBitWidth() > 64)
            return std::nullopt;
          return ia.getValue().getZExtValue();
        };
        auto isCharStringRD = [](const clang::CXXRecordDecl *rd) {
          const auto *spec =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  rd);
          return spec && spec->getTemplateArgs().size() >= 2 &&
                 spec->getTemplateArgs()[0].getKind() ==
                     clang::TemplateArgument::Type &&
                 spec->getTemplateArgs()[0].getAsType()->isCharType();
        };
        auto isScalarNonPtrRet = [](mlir::Type t) {
          return mlir::isa<cir::BoolType, cir::IntType>(t);
        };
        struct ResolvedCharView {
          std::string text;
          std::optional<unsigned> rootParam;
        };
        // Resolves a literal-specialized `std::basic_string<char>` /
        // `folly::basic_fbstring<char>` parameter when neither the string
        // parameter nor the view exposes a buffer pointer (blocking
        // well-defined `const_cast<char *>(p)[i] = ...` writes on non-const
        // caller storage) and no writer modifies the parameter before
        // `finalAtOp`.
        auto literalFromUnexposedStringParam =
            [&](mlir::Value strObj, mlir::Operation *borrowCall,
                mlir::Operation *finalAtOp) -> std::optional<ResolvedCharView> {
          std::optional<unsigned> p = ctx.traceToParam(strObj);
          if (!p)
            return std::nullopt;
          // `SpecializeContext::getWriters` conservatively includes
          // `borrowCall` itself and any downstream calls on the borrowed view
          // (since `ToView` / `Range(s)` propagates `s` into `mine`/`slots`);
          // allow only `borrowCall`, scalar/compare `StdKind::View` calls, view
          // ctors/dtors, and pointer-pair view trims, rejecting any
          // buffer-exposing call or store/mutation anywhere in `clone`.
          if (!llvm::all_of(ctx.getWriters(*p), [&](mlir::Operation *w) {
                if (w == borrowCall)
                  return true;
                auto wc = mlir::dyn_cast<cir::CallOp>(w);
                auto winfo =
                    wc ? classifyStdCall(wc, ctx.getSymbols()) : std::nullopt;
                if (!winfo || !isAudited(winfo->family) ||
                    getKind(winfo->family) != StdKind::View)
                  return false;
                switch (winfo->member) {
                case StdMember::Size:
                case StdMember::Empty:
                case StdMember::CompareCStr:
                case StdMember::CompareStr:
                case StdMember::CompareView:
                case StdMember::CompareSub:
                case StdMember::EqualViewView:
                case StdMember::LessViewView:
                case StdMember::LessEqViewView:
                case StdMember::GreaterViewView:
                case StdMember::GreaterEqViewView:
                case StdMember::ThreeWayViewView:
                case StdMember::EqualStrCStr:
                case StdMember::LessStrCStr:
                case StdMember::LessEqStrCStr:
                case StdMember::GreaterStrCStr:
                case StdMember::GreaterEqStrCStr:
                case StdMember::ThreeWayStrCStr:
                case StdMember::EqualCStrStr:
                case StdMember::LessCStrStr:
                case StdMember::LessEqCStrStr:
                case StdMember::GreaterCStrStr:
                case StdMember::GreaterEqCStrStr:
                case StdMember::ThreeWayCStrStr:
                case StdMember::CtorDefault:
                case StdMember::CtorCopy:
                case StdMember::CtorCStr:
                case StdMember::CtorCStrLen:
                case StdMember::Dtor:
                  return true;
                case StdMember::ObserveOther:
                  return wc->getNumResults() == 1 &&
                         isScalarNonPtrRet(wc->getResult(0).getType());
                case StdMember::MutateOther:
                  if (winfo->object) {
                    if (const auto *wmd =
                            llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                                getFunctionDecl(winfo->callee));
                        wmd && !wmd->isStatic() && !wmd->isConst() &&
                        wmd->getIdentifier() &&
                        isCharViewRD(wmd->getParent())) {
                      llvm::StringRef wnm = wmd->getName();
                      if (wnm == "remove_prefix" || wnm == "remove_suffix" ||
                          wnm == "advance" || wnm == "subtract" ||
                          wnm == "uncheckedAdvance" ||
                          wnm == "uncheckedSubtract" || wnm == "pop_front" ||
                          wnm == "pop_back" || wnm == "clear")
                        return true;
                    }
                  }
                  return false;
                default:
                  return false;
                }
              }))
            return std::nullopt;
          llvm::StringRef text;
          bool found = false;
          for (const ParamFact &f : facts) {
            if (f.param == *p) {
              if (auto sa =
                      mlir::dyn_cast_if_present<mlir::StringAttr>(f.payload)) {
                text = sa.getValue();
                found = true;
                break;
              }
            }
          }
          if (!found)
            return std::nullopt;
          bool safe = true;
          clone.walk([&](mlir::Operation *op) {
            if (!safe)
              return mlir::WalkResult::interrupt();
            if (op == borrowCall)
              return mlir::WalkResult::advance();
            auto uc = mlir::dyn_cast<cir::CallOp>(op);
            if (!uc)
              return mlir::WalkResult::advance();
            bool touchesParam = false;
            for (mlir::Value a : uc.getArgOperands())
              if (ctx.traceToParam(a) == p) {
                touchesParam = true;
                break;
              }
            if (!touchesParam)
              return mlir::WalkResult::advance();
            auto uinfo = classifyStdCall(uc, ctx.getSymbols());
            if (!uinfo || !isAudited(uinfo->family)) {
              safe = false;
              return mlir::WalkResult::interrupt();
            }
            if (uinfo->member == StdMember::Size ||
                uinfo->member == StdMember::Empty ||
                uinfo->member == StdMember::Capacity ||
                uinfo->member == StdMember::MaxSize ||
                uinfo->member == StdMember::CompareCStr ||
                uinfo->member == StdMember::CompareStr ||
                uinfo->member == StdMember::CompareView ||
                uinfo->member == StdMember::CompareSub ||
                uinfo->member == StdMember::EqualStrCStr ||
                uinfo->member == StdMember::EqualStrStr ||
                (uinfo->member == StdMember::ObserveOther &&
                 uc->getNumResults() == 1 &&
                 isScalarNonPtrRet(uc->getResult(0).getType())))
              return mlir::WalkResult::advance();
            safe = false;
            return mlir::WalkResult::interrupt();
          });
          if (!safe)
            return std::nullopt;
          return ResolvedCharView{text.str(), *p};
        };
        std::function<std::optional<ResolvedCharView>(
            mlir::Value, mlir::Operation *, const clang::CXXRecordDecl *, bool,
            unsigned, mlir::Operation *, bool)>
            resolveCharViewInCloneImpl;
        auto resolveCharViewInClone =
            [&](mlir::Value v, mlir::Operation *atOp,
                const clang::CXXRecordDecl *expectedRD, bool byRef,
                unsigned depth) -> std::optional<ResolvedCharView> {
          return resolveCharViewInCloneImpl(v, atOp, expectedRD, byRef, depth,
                                            atOp, /*allowMutableStr=*/true);
        };
        auto resolveSliceInClone =
            [&](cir::CallOp subCall, const clang::CXXRecordDecl *expectedRD,
                unsigned depth, mlir::Operation *finalAtOp,
                bool allowMutableStr) -> std::optional<ResolvedCharView> {
          if (!subCall || depth > 8 || subCall.isIndirect() ||
              subCall.getException() || !subCall.getCleanup().empty())
            return std::nullopt;
          auto subInfo = classifyStdCall(subCall, ctx.getSymbols());
          if (!subInfo || !isAudited(subInfo->family) ||
              getKind(subInfo->family) != StdKind::View)
            return std::nullopt;
          const auto *subMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(subInfo->callee));
          if (!subMd || subMd->isStatic() || !subMd->isConst() ||
              !subMd->getIdentifier() || !isCharViewRD(subMd->getParent()))
            return std::nullopt;
          if (expectedRD && subMd->getParent()->getCanonicalDecl() !=
                                expectedRD->getCanonicalDecl())
            return std::nullopt;
          llvm::StringRef nm = subMd->getName();
          if (nm != "substr" && nm != "subpiece" && nm != "uncheckedSubpiece")
            return std::nullopt;
          unsigned np = subMd->getNumParams();
          if ((np != 1 && np != 2) ||
              subCall.getArgOperands().size() != np + 1 ||
              !subMd->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
              (np == 2 &&
               !subMd->getParamDecl(1)->getType()->isUnsignedIntegerType()))
            return std::nullopt;
          auto pos = resolveUnsignedConst(subCall.getArgOperands()[1]);
          if (!pos)
            return std::nullopt;
          uint64_t len = std::numeric_limits<uint64_t>::max();
          if (np == 2) {
            auto lenOpt = resolveUnsignedConst(subCall.getArgOperands()[2]);
            if (!lenOpt)
              return std::nullopt;
            len = *lenOpt;
          }
          auto parent = resolveCharViewInCloneImpl(
              subCall.getArgOperands()[0], subCall, subMd->getParent(),
              /*byRef=*/true, depth + 1, finalAtOp, allowMutableStr);
          if (!parent || *pos > parent->text.size())
            return std::nullopt;
          uint64_t outLen = std::min<uint64_t>(len, parent->text.size() - *pos);
          return ResolvedCharView{parent->text.substr(*pos, outLen),
                                  parent->rootParam};
        };
        resolveCharViewInCloneImpl =
            [&](mlir::Value arg, mlir::Operation *atOp,
                const clang::CXXRecordDecl *expectedRD, bool byRef,
                unsigned depth, mlir::Operation *finalAtOp,
                bool allowMutableStr) -> std::optional<ResolvedCharView> {
          if (!arg || !atOp || depth > 8)
            return std::nullopt;
          if (!finalAtOp)
            finalAtOp = atOp;
          if (std::optional<unsigned> p = ctx.traceToParam(arg)) {
            for (const ParamFact &f : facts)
              if (f.param == *p)
                if (auto text =
                        mlir::dyn_cast_if_present<mlir::StringAttr>(f.payload))
                  if (ctx.noWriterBefore(*p, finalAtOp))
                    return ResolvedCharView{text.getValue().str(), *p};
          }
          if (!byRef) {
            if (auto subCall = arg.getDefiningOp<cir::CallOp>()) {
              if (allowMutableStr) {
                if (auto subInfo = classifyStdCall(subCall, ctx.getSymbols());
                    subInfo && isAudited(subInfo->family) &&
                    getKind(subInfo->family) == StdKind::String &&
                    subInfo->member == StdMember::ToView &&
                    !subCall.getException() && subCall.getCleanup().empty())
                  return literalFromUnexposedStringParam(subInfo->object,
                                                         subCall, finalAtOp);
              }
              return resolveSliceInClone(subCall, expectedRD, depth, finalAtOp,
                                         allowMutableStr);
            }
            auto ld = arg.getDefiningOp<cir::LoadOp>();
            if (!ld || ld.getIsVolatile() || ld.getMemOrder())
              return std::nullopt;
            return resolveCharViewInCloneImpl(ld.getAddr(), ld, expectedRD,
                                              /*byRef=*/true, depth, finalAtOp,
                                              allowMutableStr);
          }
          mlir::Value base = stripCasts(arg);
          if (auto gg = base.getDefiningOp<cir::GetGlobalOp>()) {
            if (auto gStr =
                    resolveConstGlobalViewRD(base, expectedRD, /*byRef=*/true))
              return ResolvedCharView{std::move(*gStr), std::nullopt};
            return std::nullopt;
          }
          auto slot = base.getDefiningOp<cir::AllocaOp>();
          if (!slot)
            return std::nullopt;
          cir::CallOp ctorCall;
          std::optional<StdCallInfo> ctorInfo;
          cir::CopyOp copyInit;
          cir::StoreOp storeInit;
          struct ViewTrimOp {
            enum class Kind { Prefix, Suffix, Clear };
            cir::CallOp call;
            Kind kind;
            uint64_t amount;
          };
          llvm::SmallVector<ViewTrimOp, 4> trimOps;
          llvm::SmallVector<cir::LifetimeEndOp, 2> slotEnds;
          for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
            if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
              slotEnds.push_back(le);
              continue;
            }
            if (mlir::isa<cir::LifetimeStartOp>(u))
              continue;
            if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
              if (ld.getIsVolatile() || ld.getMemOrder())
                return std::nullopt;
              continue;
            }
            if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
              if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
                  st.getMemOrder() || ctorCall || copyInit || storeInit)
                return std::nullopt;
              storeInit = st;
              continue;
            }
            if (auto c = mlir::dyn_cast<cir::CopyOp>(u)) {
              if (c.getSrc() == slot.getResult() &&
                  c.getDst() != slot.getResult())
                continue;
              if (c.getDst() == slot.getResult() &&
                  c.getSrc() != slot.getResult() && !c.getIsVolatile() &&
                  !ctorCall && !copyInit && !storeInit) {
                copyInit = c;
                continue;
              }
              return std::nullopt;
            }
            if (auto ucall = mlir::dyn_cast<cir::CallOp>(u)) {
              auto uinfo = classifyStdCall(ucall, ctx.getSymbols());
              if (!uinfo || !isAudited(uinfo->family))
                return std::nullopt;
              if (getKind(uinfo->family) == StdKind::String ||
                  (getKind(uinfo->family) == StdKind::View &&
                   uinfo->object != slot.getResult())) {
                const StdMemberTraits &tr =
                    getTraits(uinfo->family, uinfo->member);
                const clang::FunctionDecl *cfd = getFunctionDecl(uinfo->callee);
                const auto *cmd =
                    llvm::dyn_cast_if_present<clang::CXXMethodDecl>(cfd);
                unsigned argOffset = (cmd && !cmd->isStatic()) ? 1u : 0u;
                bool okConstRef = false;
                if (cfd && uinfo->object != slot.getResult() &&
                    !tr.mutatesHeader && !tr.constructs && !tr.destroys &&
                    uinfo->member != StdMember::MutateOther &&
                    ucall.getArgOperands().size() ==
                        cfd->getNumParams() + argOffset) {
                  okConstRef = true;
                  for (unsigned i = 0; i < cfd->getNumParams(); ++i) {
                    if (stripCasts(ucall.getArgOperands()[i + argOffset]) !=
                        slot.getResult())
                      continue;
                    auto *rt = cfd->getParamDecl(i)
                                   ->getType()
                                   .getCanonicalType()
                                   ->getAs<clang::LValueReferenceType>();
                    if (!rt || !rt->getPointeeType().isConstQualified() ||
                        !isCharViewRD(
                            rt->getPointeeType()->getAsCXXRecordDecl())) {
                      okConstRef = false;
                      break;
                    }
                  }
                }
                if (okConstRef)
                  continue;
                return std::nullopt;
              }
              if (getKind(uinfo->family) != StdKind::View ||
                  uinfo->object != slot.getResult())
                return std::nullopt;
              if (uinfo->member == StdMember::CtorDefault ||
                  uinfo->member == StdMember::CtorCStr ||
                  uinfo->member == StdMember::CtorCStrLen ||
                  uinfo->member == StdMember::CtorOther) {
                if (ctorCall || copyInit || storeInit || ucall.getException() ||
                    !ucall.getCleanup().empty())
                  return std::nullopt;
                ctorCall = ucall;
                ctorInfo = *uinfo;
                continue;
              }
              if (uinfo->member == StdMember::Dtor)
                continue;
              const StdMemberTraits &tr =
                  getTraits(uinfo->family, uinfo->member);
              if (!tr.mutatesHeader && !tr.constructs && !tr.destroys &&
                  uinfo->member != StdMember::MutateOther)
                continue;
              if (const auto *umd =
                      llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                          getFunctionDecl(uinfo->callee));
                  umd && !umd->isStatic() && umd->getIdentifier() &&
                  isCharViewRD(umd->getParent())) {
                llvm::StringRef nm = umd->getName();
                if (umd->isConst() && (nm == "substr" || nm == "subpiece" ||
                                       nm == "uncheckedSubpiece"))
                  continue;
                if (!umd->isConst() && !ucall.getException() &&
                    ucall.getCleanup().empty()) {
                  unsigned np = umd->getNumParams();
                  if (np == 0 && ucall.getArgOperands().size() == 1) {
                    if (nm == "clear") {
                      trimOps.push_back({ucall, ViewTrimOp::Kind::Clear, 0});
                      continue;
                    }
                    if (nm == "pop_front") {
                      trimOps.push_back({ucall, ViewTrimOp::Kind::Prefix, 1});
                      continue;
                    }
                    if (nm == "pop_back") {
                      trimOps.push_back({ucall, ViewTrimOp::Kind::Suffix, 1});
                      continue;
                    }
                  } else if (np == 1 && ucall.getArgOperands().size() == 2 &&
                             umd->getParamDecl(0)
                                 ->getType()
                                 ->isUnsignedIntegerType()) {
                    if (auto amt =
                            resolveUnsignedConst(ucall.getArgOperands()[1])) {
                      if (nm == "remove_prefix" || nm == "advance" ||
                          nm == "uncheckedAdvance") {
                        trimOps.push_back(
                            {ucall, ViewTrimOp::Kind::Prefix, *amt});
                        continue;
                      }
                      if (nm == "remove_suffix" || nm == "subtract" ||
                          nm == "uncheckedSubtract") {
                        trimOps.push_back(
                            {ucall, ViewTrimOp::Kind::Suffix, *amt});
                        continue;
                      }
                    }
                  }
                }
              }
              return std::nullopt;
            }
            return std::nullopt;
          }
          mlir::Operation *initOp = ctorCall
                                        ? ctorCall.getOperation()
                                        : (copyInit ? copyInit.getOperation()
                                                    : storeInit.getOperation());
          if (!initOp)
            return std::nullopt;
          mlir::Block *initBlock = initOp->getBlock();
          mlir::Operation *atInInitBlock =
              initBlock->findAncestorOpInBlock(*atOp);
          if (!atInInitBlock || !initOp->isBeforeInBlock(atInInitBlock))
            return std::nullopt;
          for (cir::LifetimeEndOp le : slotEnds) {
            mlir::Operation *leInInitBlock =
                initBlock->findAncestorOpInBlock(*le);
            if (!leInInitBlock)
              return std::nullopt;
            if (leInInitBlock == atInInitBlock) {
              if (le->getBlock() != atOp->getBlock() ||
                  !atOp->isBeforeInBlock(le))
                return std::nullopt;
            } else if (initOp->isBeforeInBlock(leInInitBlock) &&
                       leInInitBlock->isBeforeInBlock(atInInitBlock)) {
              return std::nullopt;
            }
          }
          if (!trimOps.empty()) {
            bool hasLabelOrGoto = false;
            clone.walk([&](mlir::Operation *o) {
              if (mlir::isa<cir::LabelOp, cir::GotoOp>(o)) {
                hasLabelOrGoto = true;
                return mlir::WalkResult::interrupt();
              }
              return mlir::WalkResult::advance();
            });
            if (hasLabelOrGoto)
              return std::nullopt;
            for (mlir::Operation *p = atOp; p && p != atInInitBlock;
                 p = p->getParentOp())
              if (mlir::isa<cir::LoopOpInterface>(p))
                return std::nullopt;
            if (mlir::isa<cir::LoopOpInterface>(atInInitBlock))
              return std::nullopt;
            for (const ViewTrimOp &t : trimOps)
              if (t.call->getBlock() != initBlock ||
                  !initOp->isBeforeInBlock(t.call))
                return std::nullopt;
            llvm::sort(trimOps, [](const ViewTrimOp &a, const ViewTrimOp &b) {
              return a.call->isBeforeInBlock(b.call);
            });
          }
          auto applyTrims = [&](std::optional<ResolvedCharView> rv)
              -> std::optional<ResolvedCharView> {
            if (!rv || trimOps.empty())
              return rv;
            for (const ViewTrimOp &t : trimOps) {
              if (!t.call->isBeforeInBlock(atInInitBlock))
                break;
              if (t.kind == ViewTrimOp::Kind::Clear) {
                rv->text.clear();
                continue;
              }
              if (t.amount > rv->text.size())
                return std::nullopt;
              if (t.kind == ViewTrimOp::Kind::Prefix)
                rv->text = rv->text.substr(t.amount);
              else
                rv->text.resize(rv->text.size() - t.amount);
            }
            return rv;
          };
          bool viewExposesBuffer = !allowMutableStr;
          for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
            if (viewExposesBuffer)
              break;
            if (u == atOp || u == ctorCall.getOperation() ||
                u == copyInit.getOperation() || u == storeInit.getOperation() ||
                mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
              continue;
            auto isSafeByValLoad = [&](cir::LoadOp ld) {
              for (mlir::Operation *lu : cir::nonDebugUsers(ld.getResult())) {
                if (lu == atOp)
                  continue;
                auto lc = mlir::dyn_cast<cir::CallOp>(lu);
                auto linfo =
                    lc ? classifyStdCall(lc, ctx.getSymbols()) : std::nullopt;
                bool safeCall = linfo && isAudited(linfo->family) &&
                                lc->getNumResults() == 1 &&
                                isScalarNonPtrRet(lc->getResult(0).getType());
                if (!safeCall)
                  return false;
              }
              return true;
            };
            if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
              if (!isSafeByValLoad(ld))
                viewExposesBuffer = true;
              continue;
            }
            if (auto cp = mlir::dyn_cast<cir::CopyOp>(u);
                cp && cp.getSrc() == slot.getResult()) {
              auto dstSlot =
                  stripCasts(cp.getDst()).getDefiningOp<cir::AllocaOp>();
              bool safeCopy = dstSlot != nullptr;
              if (safeCopy) {
                for (mlir::Operation *du :
                     cir::nonDebugUsers(dstSlot.getResult())) {
                  if (du == cp.getOperation() ||
                      mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(du))
                    continue;
                  auto dld = mlir::dyn_cast<cir::LoadOp>(du);
                  if (!dld || !isSafeByValLoad(dld)) {
                    safeCopy = false;
                    break;
                  }
                }
              }
              if (!safeCopy)
                viewExposesBuffer = true;
              continue;
            }
            if (auto ucall = mlir::dyn_cast<cir::CallOp>(u)) {
              auto uinfo = classifyStdCall(ucall, ctx.getSymbols());
              if (uinfo && isAudited(uinfo->family)) {
                if (uinfo->member == StdMember::Size ||
                    uinfo->member == StdMember::Empty ||
                    uinfo->member == StdMember::CompareCStr ||
                    uinfo->member == StdMember::CompareStr ||
                    uinfo->member == StdMember::CompareView ||
                    uinfo->member == StdMember::CompareSub ||
                    uinfo->member == StdMember::EqualStrCStr ||
                    uinfo->member == StdMember::EqualStrStr ||
                    (uinfo->member == StdMember::MutateOther &&
                     uinfo->object == slot.getResult()))
                  continue;
                if (uinfo->member == StdMember::ObserveOther &&
                    ucall->getNumResults() == 1 &&
                    isScalarNonPtrRet(ucall->getResult(0).getType()))
                  continue;
              }
            }
            viewExposesBuffer = true;
          }
          bool nextAllowMutableStr = !viewExposesBuffer;
          if (copyInit)
            return applyTrims(resolveCharViewInCloneImpl(
                copyInit.getSrc(), copyInit, expectedRD, /*byRef=*/true,
                depth + 1, finalAtOp, nextAllowMutableStr));
          if (storeInit) {
            mlir::Value val = storeInit.getValue();
            if (auto ba = mlir::dyn_cast<mlir::BlockArgument>(val);
                ba && ba.getOwner() == &clone.getBody().front()) {
              for (const ParamFact &f : facts)
                if (f.param == ba.getArgNumber())
                  if (auto text = mlir::dyn_cast_if_present<mlir::StringAttr>(
                          f.payload))
                    return applyTrims(
                        ResolvedCharView{text.getValue().str(), f.param});
              return std::nullopt;
            }
            if (auto subCall = val.getDefiningOp<cir::CallOp>()) {
              if (subCall->getBlock() != initBlock ||
                  !subCall->isBeforeInBlock(initOp))
                return std::nullopt;
              if (nextAllowMutableStr) {
                if (auto subInfo = classifyStdCall(subCall, ctx.getSymbols());
                    subInfo && isAudited(subInfo->family) &&
                    getKind(subInfo->family) == StdKind::String &&
                    subInfo->member == StdMember::ToView &&
                    !subCall.getException() && subCall.getCleanup().empty())
                  return applyTrims(literalFromUnexposedStringParam(
                      subInfo->object, subCall, finalAtOp));
              }
              return applyTrims(resolveSliceInClone(
                  subCall, expectedRD, depth, finalAtOp, nextAllowMutableStr));
            }
            if (auto ld = val.getDefiningOp<cir::LoadOp>();
                ld && !ld.getIsVolatile() && !ld.getMemOrder() &&
                ld->getBlock() == initBlock && ld->isBeforeInBlock(initOp))
              return applyTrims(resolveCharViewInCloneImpl(
                  ld.getAddr(), ld, expectedRD, /*byRef=*/true, depth + 1,
                  finalAtOp, nextAllowMutableStr));
            return std::nullopt;
          }
          if (!ctorInfo)
            return std::nullopt;
          const auto *ctorMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(ctorInfo->callee));
          if (!ctorMd || !isCharViewRD(ctorMd->getParent()))
            return std::nullopt;
          if (expectedRD && ctorMd->getParent()->getCanonicalDecl() !=
                                expectedRD->getCanonicalDecl())
            return std::nullopt;
          auto cargs = ctorCall.getArgOperands();
          if (ctorInfo->member == StdMember::CtorDefault)
            return applyTrims(ResolvedCharView{"", std::nullopt});
          if (ctorInfo->member == StdMember::CtorCStr &&
              ctorInfo->cstrOperand && *ctorInfo->cstrOperand < cargs.size()) {
            if (auto s = resolveCStringLiteral(cargs[*ctorInfo->cstrOperand]))
              return applyTrims(ResolvedCharView{std::move(*s), std::nullopt});
            return std::nullopt;
          }
          if (ctorInfo->member == StdMember::CtorCStrLen &&
              ctorInfo->lengthOperand &&
              *ctorInfo->lengthOperand < cargs.size() &&
              ctorInfo->cstrOperand && *ctorInfo->cstrOperand < cargs.size()) {
            auto n = resolveConstantInt(cargs[*ctorInfo->lengthOperand]);
            auto s = resolveCStringLiteral(cargs[*ctorInfo->cstrOperand]);
            if (n && s && *n <= s->size())
              return applyTrims(
                  ResolvedCharView{s->substr(0, *n), std::nullopt});
          }
          if (nextAllowMutableStr && ctorInfo->member == StdMember::CtorOther &&
              ctorMd->getNumParams() == 1 && cargs.size() == 2) {
            auto *rt = ctorMd->getParamDecl(0)
                           ->getType()
                           .getCanonicalType()
                           ->getAs<clang::LValueReferenceType>();
            if (rt && rt->getPointeeType().isConstQualified() &&
                isCharStringRD(rt->getPointeeType()->getAsCXXRecordDecl()))
              return applyTrims(literalFromUnexposedStringParam(
                  cargs[1], ctorCall, finalAtOp));
          }
          return std::nullopt;
        };
        auto resolveCharViewArgInClone = [&](mlir::Value arg,
                                             clang::QualType paramTy,
                                             std::optional<std::string> &owned,
                                             std::optional<unsigned> &rootParam)
            -> std::optional<llvm::StringRef> {
          clang::QualType canon = paramTy.getCanonicalType();
          const clang::CXXRecordDecl *rd = nullptr;
          bool byRef = false;
          if (auto *rt = canon->getAs<clang::LValueReferenceType>()) {
            if (!rt->getPointeeType().isConstQualified())
              return std::nullopt;
            rd = rt->getPointeeType()->getAsCXXRecordDecl();
            byRef = true;
          } else {
            rd = canon->getAsCXXRecordDecl();
          }
          if (auto rv =
                  resolveCharViewInClone(arg, call, rd, byRef, /*depth=*/0)) {
            rootParam = rv->rootParam;
            owned = std::move(rv->text);
            return llvm::StringRef(*owned);
          }
          return std::nullopt;
        };
        auto literalOrGlobalView =
            [&](mlir::Value arg, clang::QualType paramTy,
                std::optional<std::string> &owned,
                std::optional<unsigned> *outRootParam =
                    nullptr) -> std::optional<llvm::StringRef> {
          if (auto lit = literalFor(arg)) {
            if (outRootParam)
              *outRootParam = ctx.traceToParam(arg);
            return lit;
          }
          std::optional<unsigned> rp;
          if (auto cv = resolveCharViewArgInClone(arg, paramTy, owned, rp)) {
            if (outRootParam)
              *outRootParam = rp;
            return cv;
          }
          owned = resolveConstGlobalViewArg(arg, paramTy);
          if (owned)
            return llvm::StringRef(*owned);
          return std::nullopt;
        };
        mlir::Value lhsObj = info->object;
        if (!lhsObj && famKind == StdKind::View &&
            call.getArgOperands().size() == 2)
          lhsObj = call.getArgOperands()[0];
        std::optional<std::string> ownedLhs;
        std::optional<llvm::StringRef> lhsOpt = literalFor(lhsObj);
        std::optional<unsigned> lhsRootParam =
            lhsOpt ? ctx.traceToParam(lhsObj) : std::nullopt;
        bool lhsFromParam = lhsOpt.has_value();
        bool isBinaryViewCompare =
            famKind == StdKind::View &&
            (info->member == StdMember::EqualViewView ||
             info->member == StdMember::LessViewView ||
             info->member == StdMember::LessEqViewView ||
             info->member == StdMember::GreaterViewView ||
             info->member == StdMember::GreaterEqViewView ||
             info->member == StdMember::ThreeWayViewView ||
             info->member == StdMember::CompareView);
        if (!lhsOpt && famKind == StdKind::View) {
          const clang::FunctionDecl *cfd = getFunctionDecl(info->callee);
          if (cfd) {
            std::optional<ResolvedCharView> rv;
            if (const auto *cmd = llvm::dyn_cast<clang::CXXMethodDecl>(cfd);
                cmd && !cmd->isStatic() && info->object) {
              rv = resolveCharViewInClone(lhsObj, call, cmd->getParent(),
                                          /*byRef=*/true, /*depth=*/0);
            } else if (cfd->getNumParams() == 2) {
              unsigned viewIdx =
                  (info->cstrOperand && *info->cstrOperand == 0) ? 1u : 0u;
              std::optional<unsigned> rp;
              if (auto sv = literalOrGlobalView(
                      lhsObj, cfd->getParamDecl(viewIdx)->getType(), ownedLhs,
                      &rp))
                rv = ResolvedCharView{sv->str(), rp};
            }
            if (rv && (rv->rootParam.has_value() || isBinaryViewCompare)) {
              lhsRootParam = rv->rootParam;
              lhsFromParam = rv->rootParam.has_value();
              ownedLhs = std::move(rv->text);
              lhsOpt = llvm::StringRef(*ownedLhs);
            }
          }
        }
        if (!lhsOpt)
          return;
        llvm::StringRef contents = *lhsOpt;
        switch (info->member) {
        case StdMember::Size:
          folds.push_back({call, FoldKind::UInt, contents.size()});
          break;
        case StdMember::Empty:
          folds.push_back({call, FoldKind::Bool, contents.empty()});
          break;
        case StdMember::Front:
        case StdMember::Back:
        case StdMember::Index:
        case StdMember::At: {
          const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(info->callee));
          if (!md || (!md->isConst() && famKind != StdKind::View))
            break;
          std::optional<uint8_t> byteVal;
          if (info->member == StdMember::Front) {
            if (!contents.empty())
              byteVal = static_cast<uint8_t>(contents.front());
          } else if (info->member == StdMember::Back) {
            if (!contents.empty())
              byteVal = static_cast<uint8_t>(contents.back());
          } else if (info->indexOperand &&
                     *info->indexOperand < call.getArgOperands().size()) {
            if (auto idx = resolveConstantInt(
                    call.getArgOperands()[*info->indexOperand])) {
              if (info->member == StdMember::Index) {
                if (*idx < contents.size())
                  byteVal = static_cast<uint8_t>(contents[*idx]);
                else if (famKind == StdKind::String && *idx == contents.size())
                  byteVal = uint8_t(0);
              } else if (*idx < contents.size()) {
                byteVal = static_cast<uint8_t>(contents[*idx]);
              }
            }
          }
          if (!byteVal)
            break;
          std::optional<unsigned> objParam =
              ctx.traceToParam(info->object) ? ctx.traceToParam(info->object)
                                             : lhsRootParam;
          if (!objParam)
            break;
          bool blockHasLabel =
              llvm::any_of(*call->getBlock(), [](mlir::Operation &o) {
                return mlir::isa<cir::LabelOp>(o);
              });
          for (mlir::Operation *u : cir::nonDebugUsers(call.getResult())) {
            auto ld = mlir::dyn_cast<cir::LoadOp>(u);
            if (!ld || ld.getAddr() != call.getResult() || ld.getIsVolatile() ||
                ld.getMemOrder())
              continue;
            auto intTy = mlir::dyn_cast<cir::IntType>(ld.getType());
            if (!intTy || intTy.getWidth() != 8)
              continue;
            bool safe = ctx.noWriterBefore(*objParam, ld);
            if (!safe && !blockHasLabel && ld->getBlock() == call->getBlock() &&
                call->isBeforeInBlock(ld)) {
              safe = llvm::none_of(
                  ctx.getWriters(*objParam), [&](mlir::Operation *w) {
                    if (w == call.getOperation())
                      return false;
                    if (w->getBlock() == call->getBlock() &&
                        (w->isBeforeInBlock(call) || ld->isBeforeInBlock(w)))
                      return false;
                    return true;
                  });
            }
            if (!safe)
              continue;
            loadFolds.push_back({call, ld, {}, *byteVal});
          }
          break;
        }
        case StdMember::Data: {
          const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(info->callee));
          if (!md || !md->isConst())
            break;
          auto ptrTy =
              mlir::dyn_cast<cir::PointerType>(call.getResult().getType());
          auto elemTy = ptrTy ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                              : cir::IntType();
          if (!elemTy || elemTy.getWidth() != 8)
            break;
          std::optional<unsigned> objParam =
              ctx.traceToParam(info->object) ? ctx.traceToParam(info->object)
                                             : lhsRootParam;
          if (!objParam)
            break;
          bool blockHasLabel =
              llvm::any_of(*call->getBlock(), [](mlir::Operation &o) {
                return mlir::isa<cir::LabelOp>(o);
              });
          auto recordByteLoads = [&](mlir::Value ptr, uint64_t idx,
                                     cir::PtrStrideOp strideOp) {
            if (famKind == StdKind::String ? idx > contents.size()
                                           : idx >= contents.size())
              return;
            uint8_t byteVal = idx < contents.size()
                                  ? static_cast<uint8_t>(contents[idx])
                                  : uint8_t(0);
            for (mlir::Operation *u : cir::nonDebugUsers(ptr)) {
              auto ld = mlir::dyn_cast<cir::LoadOp>(u);
              if (!ld || ld.getAddr() != ptr || ld.getIsVolatile() ||
                  ld.getMemOrder())
                continue;
              auto intTy = mlir::dyn_cast<cir::IntType>(ld.getType());
              if (!intTy || intTy.getWidth() != 8)
                continue;
              bool safe = ctx.noWriterBefore(*objParam, ld);
              if (!safe && !blockHasLabel &&
                  ld->getBlock() == call->getBlock() &&
                  call->isBeforeInBlock(ld)) {
                safe = llvm::none_of(
                    ctx.getWriters(*objParam), [&](mlir::Operation *w) {
                      if (w == call.getOperation())
                        return false;
                      if (w->getBlock() == call->getBlock() &&
                          (w->isBeforeInBlock(call) || ld->isBeforeInBlock(w)))
                        return false;
                      return true;
                    });
              }
              if (!safe)
                continue;
              loadFolds.push_back({call, ld, strideOp, byteVal});
            }
          };
          recordByteLoads(call.getResult(), 0, {});
          for (mlir::Operation *u : cir::nonDebugUsers(call.getResult())) {
            auto ps = mlir::dyn_cast<cir::PtrStrideOp>(u);
            if (!ps || ps.getBase() != call.getResult() ||
                ps.getResult().getType() != call.getResult().getType())
              continue;
            if (std::optional<uint64_t> idx =
                    resolveConstantInt(ps.getStride()))
              recordByteLoads(ps.getResult(), *idx, ps);
          }
          break;
        }
        case StdMember::EqualStrStr:
        case StdMember::EqualViewView:
        case StdMember::EqualStrCStr:
        case StdMember::EqualCStrStr:
        case StdMember::LessStrStr:
        case StdMember::LessViewView:
        case StdMember::LessStrCStr:
        case StdMember::LessCStrStr:
        case StdMember::LessEqStrStr:
        case StdMember::LessEqViewView:
        case StdMember::LessEqStrCStr:
        case StdMember::LessEqCStrStr:
        case StdMember::GreaterStrStr:
        case StdMember::GreaterViewView:
        case StdMember::GreaterStrCStr:
        case StdMember::GreaterCStrStr:
        case StdMember::GreaterEqStrStr:
        case StdMember::GreaterEqViewView:
        case StdMember::GreaterEqStrCStr:
        case StdMember::GreaterEqCStrStr:
        case StdMember::ThreeWayStrStr:
        case StdMember::ThreeWayViewView:
        case StdMember::ThreeWayStrCStr:
        case StdMember::ThreeWayCStrStr: {
          bool isThreeWay = info->member == StdMember::ThreeWayStrStr ||
                            info->member == StdMember::ThreeWayViewView ||
                            info->member == StdMember::ThreeWayStrCStr ||
                            info->member == StdMember::ThreeWayCStrStr;
          bool isStrStr = info->member == StdMember::EqualStrStr ||
                          info->member == StdMember::EqualViewView ||
                          info->member == StdMember::LessStrStr ||
                          info->member == StdMember::LessViewView ||
                          info->member == StdMember::LessEqStrStr ||
                          info->member == StdMember::LessEqViewView ||
                          info->member == StdMember::GreaterStrStr ||
                          info->member == StdMember::GreaterViewView ||
                          info->member == StdMember::GreaterEqStrStr ||
                          info->member == StdMember::GreaterEqViewView ||
                          info->member == StdMember::ThreeWayStrStr ||
                          info->member == StdMember::ThreeWayViewView;
          bool isCStrLhs = info->member == StdMember::EqualCStrStr ||
                           info->member == StdMember::LessCStrStr ||
                           info->member == StdMember::LessEqCStrStr ||
                           info->member == StdMember::GreaterCStrStr ||
                           info->member == StdMember::GreaterEqCStrStr ||
                           info->member == StdMember::ThreeWayCStrStr;
          std::optional<StrongOrderingValues> ordVals;
          if (isThreeWay) {
            ordVals = extractStrongOrderingValues(getFunctionDecl(info->callee),
                                                  call.getResult().getType());
            if (!ordVals)
              break;
          }
          std::optional<std::string> ownedOther;
          std::optional<llvm::StringRef> other;
          bool rhsFromParam = false;
          if (isStrStr) {
            mlir::Value rhsObj = info->otherObject;
            if (!rhsObj && famKind == StdKind::View &&
                call.getArgOperands().size() == 2)
              rhsObj = call.getArgOperands()[1];
            other = literalFor(rhsObj);
            rhsFromParam = other.has_value();
            if (!other && famKind == StdKind::View) {
              if (const clang::FunctionDecl *cfd =
                      getFunctionDecl(info->callee);
                  cfd && cfd->getNumParams() == 2) {
                std::optional<unsigned> rp;
                other = literalOrGlobalView(
                    rhsObj, cfd->getParamDecl(1)->getType(), ownedOther, &rp);
                rhsFromParam = rp.has_value();
              }
            }
          } else if (info->cstrOperand) {
            ownedOther = resolveCStringLiteral(
                call.getArgOperands()[*info->cstrOperand]);
            if (ownedOther)
              other = llvm::StringRef(*ownedOther);
          }
          if (!other || (!lhsFromParam && !rhsFromParam))
            break;
          llvm::StringRef a = isCStrLhs ? *other : contents;
          llvm::StringRef b = isCStrLhs ? contents : *other;
          int cmp = a.compare(b);
          if (isThreeWay) {
            int64_t enc = cmp < 0
                              ? ordVals->less
                              : (cmp > 0 ? ordVals->greater : ordVals->equal);
            folds.push_back(
                {call, FoldKind::StrongOrdering, static_cast<uint64_t>(enc)});
            break;
          }
          bool res = false;
          switch (info->member) {
          case StdMember::EqualStrStr:
          case StdMember::EqualViewView:
          case StdMember::EqualStrCStr:
          case StdMember::EqualCStrStr:
            res = cmp == 0;
            break;
          case StdMember::LessStrStr:
          case StdMember::LessViewView:
          case StdMember::LessStrCStr:
          case StdMember::LessCStrStr:
            res = cmp < 0;
            break;
          case StdMember::LessEqStrStr:
          case StdMember::LessEqViewView:
          case StdMember::LessEqStrCStr:
          case StdMember::LessEqCStrStr:
            res = cmp <= 0;
            break;
          case StdMember::GreaterStrStr:
          case StdMember::GreaterViewView:
          case StdMember::GreaterStrCStr:
          case StdMember::GreaterCStrStr:
            res = cmp > 0;
            break;
          case StdMember::GreaterEqStrStr:
          case StdMember::GreaterEqViewView:
          case StdMember::GreaterEqStrCStr:
          case StdMember::GreaterEqCStrStr:
            res = cmp >= 0;
            break;
          default:
            break;
          }
          folds.push_back({call, FoldKind::Bool, uint64_t(res)});
          break;
        }
        case StdMember::CompareStr:
        case StdMember::CompareView:
        case StdMember::CompareCStr: {
          auto intTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
          if (!intTy || !intTy.isSigned() || intTy.getWidth() < 16)
            break;
          std::optional<std::string> ownedRhs;
          std::optional<llvm::StringRef> rhs;
          if (info->member == StdMember::CompareStr) {
            rhs = literalFor(info->otherObject);
          } else if (info->member == StdMember::CompareView) {
            mlir::Value rhsObj = info->otherObject
                                     ? info->otherObject
                                     : (call.getArgOperands().size() == 2
                                            ? call.getArgOperands()[1]
                                            : mlir::Value());
            rhs = literalFor(rhsObj);
            bool rhsFromParam = rhs.has_value();
            if (!rhs) {
              if (const auto *cmd =
                      llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                          getFunctionDecl(info->callee));
                  cmd && cmd->getNumParams() == 1) {
                std::optional<unsigned> rp;
                rhs = literalOrGlobalView(
                    rhsObj, cmd->getParamDecl(0)->getType(), ownedRhs, &rp);
                rhsFromParam = rp.has_value();
              }
            }
            if (!lhsFromParam && !rhsFromParam)
              rhs.reset();
          } else if (info->cstrOperand) {
            ownedRhs = resolveCStringLiteral(
                call.getArgOperands()[*info->cstrOperand]);
            if (ownedRhs)
              rhs = llvm::StringRef(*ownedRhs);
          }
          if (!rhs)
            break;
          int cmp = contents.compare(*rhs);
          if (cmp == 0 || onlySignTested(call.getResult())) {
            int64_t norm = cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
            folds.push_back(
                {call, FoldKind::SInt, static_cast<uint64_t>(norm)});
          }
          break;
        }
        case StdMember::CompareSub: {
          auto intTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
          const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(info->callee));
          if (!intTy || !intTy.isSigned() || intTy.getWidth() < 16 || !md ||
              !md->isConst() || !md->getIdentifier() ||
              md->getName() != "compare")
            break;
          unsigned nParams = md->getNumParams();
          if (call.getArgOperands().size() != nParams + 1 || nParams < 3 ||
              nParams > 5 ||
              !md->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
              !md->getParamDecl(1)->getType()->isUnsignedIntegerType())
            break;
          auto pos1 = resolveConstantInt(call.getArgOperands()[1]);
          auto n1 = resolveConstantInt(call.getArgOperands()[2]);
          if (!pos1 || !n1 || *pos1 > contents.size())
            break;
          size_t p1 = static_cast<size_t>(*pos1);
          size_t len1 = static_cast<size_t>(
              std::min<uint64_t>(*n1, contents.size() - p1));
          llvm::StringRef lhsSub = contents.substr(p1, len1);
          auto isSameStringRef = [&](clang::QualType t) {
            const auto *ref =
                t.getCanonicalType()->getAs<clang::LValueReferenceType>();
            if (!ref || !ref->getPointeeType().isConstQualified())
              return false;
            const auto *rd = ref->getPointeeType()->getAsCXXRecordDecl();
            return rd && rd->getCanonicalDecl() ==
                             md->getParent()->getCanonicalDecl();
          };
          std::optional<int> cmp;
          clang::QualType p2 = md->getParamDecl(2)->getType();
          if (nParams == 3 && isConstCharPtr(p2)) {
            if (auto rhs = resolveCStringLiteral(call.getArgOperands()[3]))
              cmp = lhsSub.compare(*rhs);
          } else if (nParams == 4 && isConstCharPtr(p2) &&
                     md->getParamDecl(3)->getType()->isUnsignedIntegerType()) {
            auto rhs = resolveCStringLiteral(call.getArgOperands()[3]);
            auto n2 = resolveConstantInt(call.getArgOperands()[4]);
            if (rhs && n2 && *n2 <= rhs->size())
              cmp = lhsSub.compare(
                  llvm::StringRef(rhs->data(), static_cast<size_t>(*n2)));
          } else if (nParams == 3 && isSameStringRef(p2)) {
            if (auto other = literalFor(call.getArgOperands()[3]))
              cmp = lhsSub.compare(*other);
          } else if (nParams == 5 && isSameStringRef(p2) &&
                     md->getParamDecl(3)->getType()->isUnsignedIntegerType() &&
                     md->getParamDecl(4)->getType()->isUnsignedIntegerType()) {
            auto other = literalFor(call.getArgOperands()[3]);
            auto pos2 = resolveConstantInt(call.getArgOperands()[4]);
            auto n2 = resolveConstantInt(call.getArgOperands()[5]);
            if (other && pos2 && n2 && *pos2 <= other->size()) {
              size_t p2i = static_cast<size_t>(*pos2);
              size_t len2 = static_cast<size_t>(
                  std::min<uint64_t>(*n2, other->size() - p2i));
              cmp = lhsSub.compare(other->substr(p2i, len2));
            }
          }
          if (cmp && (*cmp == 0 || onlySignTested(call.getResult()))) {
            int64_t norm = *cmp < 0 ? -1 : (*cmp > 0 ? 1 : 0);
            folds.push_back(
                {call, FoldKind::SInt, static_cast<uint64_t>(norm)});
          }
          break;
        }
        case StdMember::ObserveOther: {
          const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(info->callee));
          if (!md || !md->isConst() || !md->getIdentifier())
            break;
          llvm::StringRef name = md->getName();
          bool isStartsWith = name == "starts_with" || name == "startsWith";
          bool isEndsWith = name == "ends_with" || name == "endsWith";
          bool isBoolQuery = isStartsWith || isEndsWith || name == "contains";
          bool isSearchQuery =
              name == "find" || name == "rfind" || name == "find_first_of" ||
              name == "find_first_not_of" || name == "find_last_of" ||
              name == "find_last_not_of";
          if (!isBoolQuery && !isSearchQuery)
            break;
          if (md->getNumParams() < 1 ||
              call.getArgOperands().size() != md->getNumParams() + 1)
            break;
          clang::QualType p0 = md->getParamDecl(0)->getType();
          auto isConstCharRef = [](clang::QualType ty) {
            auto *rt =
                ty.getCanonicalType()->getAs<clang::LValueReferenceType>();
            return rt && rt->getPointeeType().isConstQualified() &&
                   rt->getPointeeType()->isCharType();
          };
          auto isSameStringOrCharViewArg = [&](clang::QualType ty) {
            clang::QualType canon = ty.getCanonicalType();
            const clang::CXXRecordDecl *rd = nullptr;
            if (auto *rt = canon->getAs<clang::LValueReferenceType>()) {
              if (!rt->getPointeeType().isConstQualified())
                return false;
              rd = rt->getPointeeType()->getAsCXXRecordDecl();
            } else {
              rd = canon->getAsCXXRecordDecl();
            }
            if (!rd)
              return false;
            if (rd->getCanonicalDecl() == md->getParent()->getCanonicalDecl())
              return true;
            auto *spec =
                llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
            if (!spec || !spec->getIdentifier())
              return false;
            if (spec->getName() == "basic_string_view" &&
                spec->getTemplateArgs().size() >= 1 &&
                spec->getTemplateArgs()[0].getKind() ==
                    clang::TemplateArgument::Type &&
                spec->getTemplateArgs()[0].getAsType()->isCharType())
              return true;
            if (spec->getName() == "Range" &&
                spec->getTemplateArgs().size() == 1 &&
                spec->getTemplateArgs()[0].getKind() ==
                    clang::TemplateArgument::Type) {
              auto *pt = spec->getTemplateArgs()[0]
                             .getAsType()
                             .getCanonicalType()
                             ->getAs<clang::PointerType>();
              return pt && pt->getPointeeType().isConstQualified() &&
                     pt->getPointeeType()->isCharType();
            }
            return false;
          };
          auto resolveConstChar = [&](mlir::Value v) -> std::optional<char> {
            if (p0->isCharType())
              return constByte(v);
            if (!isConstCharRef(p0))
              return std::nullopt;
            mlir::Value base = v;
            while (auto cast = base.getDefiningOp<cir::CastOp>())
              base = cast.getSrc();
            if (auto cslot = base.getDefiningOp<cir::AllocaOp>()) {
              cir::StoreOp singleStore;
              llvm::SmallVector<cir::LifetimeEndOp, 2> cslotEnds;
              for (mlir::Operation *u : cir::nonDebugUsers(cslot.getResult())) {
                if (u == call.getOperation() ||
                    mlir::isa<cir::LifetimeStartOp>(u))
                  continue;
                if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
                  cslotEnds.push_back(le);
                  continue;
                }
                if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
                  if (ld.getAddr() != cslot.getResult() || ld.getIsVolatile() ||
                      ld.getMemOrder())
                    return std::nullopt;
                  continue;
                }
                if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
                  if (st.getAddr() != cslot.getResult() || st.getIsVolatile() ||
                      st.getMemOrder() || singleStore)
                    return std::nullopt;
                  singleStore = st;
                  continue;
                }
                return std::nullopt;
              }
              if (!singleStore || singleStore->getBlock() != call->getBlock() ||
                  !singleStore->isBeforeInBlock(call))
                return std::nullopt;
              for (cir::LifetimeEndOp le : cslotEnds)
                if (le->getBlock() == call->getBlock() &&
                    singleStore->isBeforeInBlock(le) &&
                    le->isBeforeInBlock(call))
                  return std::nullopt;
              return constByte(singleStore.getValue());
            }
            if (auto gg = base.getDefiningOp<cir::GetGlobalOp>()) {
              auto g =
                  mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
                      call, gg.getNameAttr());
              if (!g || !g.getConstant() || g.getTlsModel() ||
                  !g.getInitialValue() || !g.getCtorRegion().empty() ||
                  !g.getDtorRegion().empty())
                return std::nullopt;
              auto lnk = g.getLinkage();
              bool nonInterposable =
                  lnk == cir::GlobalLinkageKind::InternalLinkage ||
                  lnk == cir::GlobalLinkageKind::PrivateLinkage ||
                  (g.getDsoLocal() &&
                   (lnk == cir::GlobalLinkageKind::ExternalLinkage ||
                    lnk == cir::GlobalLinkageKind::LinkOnceODRLinkage ||
                    lnk == cir::GlobalLinkageKind::WeakODRLinkage));
              if (!nonInterposable)
                return std::nullopt;
              auto ia = mlir::dyn_cast<cir::IntAttr>(*g.getInitialValue());
              auto ty = ia ? mlir::dyn_cast<cir::IntType>(ia.getType())
                           : cir::IntType();
              if (!ia || !ty || ty.getWidth() != 8)
                return std::nullopt;
              return static_cast<char>(ia.getValue().getZExtValue());
            }
            return std::nullopt;
          };
          if (isBoolQuery && md->getNumParams() == 1 &&
              mlir::isa<cir::BoolType>(call.getResult().getType())) {
            if (p0->isCharType() || isConstCharRef(p0)) {
              if (std::optional<char> ch =
                      resolveConstChar(call.getArgOperands()[1])) {
                bool res = false;
                if (isStartsWith)
                  res = !contents.empty() && contents.front() == *ch;
                else if (isEndsWith)
                  res = !contents.empty() && contents.back() == *ch;
                else
                  res = contents.contains(*ch);
                folds.push_back({call, FoldKind::Bool, uint64_t(res)});
              }
            } else {
              std::optional<std::string> ownedPat;
              std::optional<llvm::StringRef> pat;
              if (isConstCharPtr(p0)) {
                ownedPat = resolveCStringLiteral(call.getArgOperands()[1]);
                if (ownedPat)
                  pat = llvm::StringRef(*ownedPat);
              } else if (isSameStringOrCharViewArg(p0)) {
                pat =
                    literalOrGlobalView(call.getArgOperands()[1], p0, ownedPat);
              }
              if (pat) {
                bool res = false;
                if (isStartsWith)
                  res = contents.starts_with(*pat);
                else if (isEndsWith)
                  res = contents.ends_with(*pat);
                else
                  res = contents.contains(*pat);
                folds.push_back({call, FoldKind::Bool, uint64_t(res)});
              }
            }
          } else if (isSearchQuery && md->getNumParams() <= 3 &&
                     (md->getNumParams() < 2 ||
                      md->getParamDecl(1)
                          ->getType()
                          ->isUnsignedIntegerType()) &&
                     (md->getNumParams() < 3 ||
                      md->getParamDecl(2)
                          ->getType()
                          ->isUnsignedIntegerType())) {
            auto retTy =
                mlir::dyn_cast<cir::IntType>(call.getResult().getType());
            auto constUInt = [](mlir::Value v) -> std::optional<uint64_t> {
              auto c = v.getDefiningOp<cir::ConstantOp>();
              auto ia = c ? mlir::dyn_cast<cir::IntAttr>(c.getValue())
                          : cir::IntAttr();
              auto ty = c ? mlir::dyn_cast<cir::IntType>(c.getType())
                          : cir::IntType();
              if (!ia || !ty || !ty.isUnsigned() || ty.getWidth() > 64)
                return std::nullopt;
              return ia.getValue().getZExtValue();
            };
            if (retTy && retTy.isUnsigned() &&
                (retTy.getWidth() == 32 || retTy.getWidth() == 64)) {
              std::optional<size_t> posOpt;
              unsigned nParams = md->getNumParams();
              if (nParams == 1) {
                posOpt = (name == "rfind" || name == "find_last_of" ||
                          name == "find_last_not_of")
                             ? std::string::npos
                             : size_t(0);
              } else {
                auto posC =
                    call.getArgOperands()[2].getDefiningOp<cir::ConstantOp>();
                auto posAttr =
                    posC ? mlir::dyn_cast<cir::IntAttr>(posC.getValue())
                         : cir::IntAttr();
                auto posTy = posC ? mlir::dyn_cast<cir::IntType>(posC.getType())
                                  : cir::IntType();
                if (posAttr && posTy && posTy.isUnsigned() &&
                    posTy.getWidth() <= 64)
                  posOpt = posAttr.getValue().isAllOnes()
                               ? std::string::npos
                               : static_cast<size_t>(
                                     posAttr.getValue().getZExtValue());
              }
              if (posOpt) {
                size_t pos = *posOpt;
                std::string s(contents.data(), contents.size());
                auto runCharSearch = [&](char ch) -> size_t {
                  if (name == "find")
                    return s.find(ch, pos);
                  if (name == "rfind")
                    return s.rfind(ch, pos);
                  if (name == "find_first_of")
                    return s.find_first_of(ch, pos);
                  if (name == "find_first_not_of")
                    return s.find_first_not_of(ch, pos);
                  if (name == "find_last_of")
                    return s.find_last_of(ch, pos);
                  return s.find_last_not_of(ch, pos);
                };
                auto runStrSearch = [&](const std::string &pat) -> size_t {
                  if (name == "find")
                    return s.find(pat, pos);
                  if (name == "rfind")
                    return s.rfind(pat, pos);
                  if (name == "find_first_of")
                    return s.find_first_of(pat, pos);
                  if (name == "find_first_not_of")
                    return s.find_first_not_of(pat, pos);
                  if (name == "find_last_of")
                    return s.find_last_of(pat, pos);
                  return s.find_last_not_of(pat, pos);
                };
                std::optional<size_t> idx;
                if (nParams <= 2 && (p0->isCharType() || isConstCharRef(p0))) {
                  if (std::optional<char> ch =
                          resolveConstChar(call.getArgOperands()[1]))
                    idx = runCharSearch(*ch);
                } else if (isConstCharPtr(p0)) {
                  if (std::optional<std::string> pat =
                          resolveCStringLiteral(call.getArgOperands()[1])) {
                    if (nParams <= 2) {
                      idx = runStrSearch(*pat);
                    } else if (auto cnt = constUInt(call.getArgOperands()[3]);
                               cnt && *cnt <= pat->size()) {
                      idx = runStrSearch(pat->substr(0, *cnt));
                    }
                  }
                } else if (nParams <= 2 && isSameStringOrCharViewArg(p0)) {
                  std::optional<std::string> ownedRhs;
                  if (std::optional<llvm::StringRef> rhs = literalOrGlobalView(
                          call.getArgOperands()[1], p0, ownedRhs))
                    idx = runStrSearch(std::string(rhs->data(), rhs->size()));
                }
                if (idx) {
                  uint64_t maxValid =
                      retTy.getWidth() == 32
                          ? uint64_t(std::numeric_limits<uint32_t>::max())
                          : std::numeric_limits<uint64_t>::max();
                  if (*idx == std::string::npos) {
                    folds.push_back({call, FoldKind::SearchNpos, 0});
                  } else if (uint64_t(*idx) < maxValid) {
                    folds.push_back({call, FoldKind::UInt, uint64_t(*idx)});
                  }
                }
              }
            }
          }
          break;
        }
        default:
          break;
        }
      });
      bool roundChanged = false;
      for (Fold &f : folds) {
        cir::CIRBaseBuilderTy builder(*f.call.getContext());
        builder.setInsertionPoint(f.call);
        mlir::Type ty = f.call.getResult().getType();
        mlir::Value c;
        if (f.kind == FoldKind::Bool) {
          if (!mlir::isa<cir::BoolType>(ty))
            continue;
          c = builder.getBool(f.value != 0, f.call.getLoc());
        } else if (f.kind == FoldKind::SInt) {
          auto intTy = mlir::dyn_cast<cir::IntType>(ty);
          if (!intTy || !intTy.isSigned())
            continue;
          c = cir::ConstantOp::create(
              builder, f.call.getLoc(),
              cir::IntAttr::get(intTy, static_cast<int64_t>(f.value)));
        } else if (f.kind == FoldKind::SearchNpos) {
          auto intTy = mlir::dyn_cast<cir::IntType>(ty);
          if (!intTy || !intTy.isUnsigned())
            continue;
          c = cir::ConstantOp::create(
              builder, f.call.getLoc(),
              cir::IntAttr::get(intTy,
                                llvm::APInt::getAllOnes(intTy.getWidth())));
        } else if (f.kind == FoldKind::StrongOrdering) {
          auto recTy = mlir::dyn_cast<cir::RecordType>(ty);
          if (!recTy || recTy.getMembers().size() != 1)
            continue;
          auto fieldTy = mlir::dyn_cast<cir::IntType>(recTy.getMembers()[0]);
          if (!fieldTy || fieldTy.getWidth() != 8 || !fieldTy.isSigned())
            continue;
          auto valAttr =
              cir::IntAttr::get(fieldTy, static_cast<int64_t>(f.value));
          auto recAttr = cir::ConstRecordAttr::get(
              recTy, mlir::ArrayAttr::get(builder.getContext(), {valAttr}));
          c = cir::ConstantOp::create(builder, f.call.getLoc(), recAttr);
        } else {
          if (!mlir::isa<cir::IntType>(ty))
            continue;
          c = builder.getConstantInt(f.call.getLoc(), ty, f.value);
        }
        f.call.getResult().replaceAllUsesWith(c);
        f.call.erase();
        ctx.invalidateCaches();
        roundChanged = true;
        changed = true;
      }
      llvm::SmallPtrSet<mlir::Operation *, 8> touchedStrides;
      llvm::SmallPtrSet<mlir::Operation *, 8> touchedCalls;
      for (LoadFold &lf : loadFolds) {
        cir::CIRBaseBuilderTy builder(*lf.load.getContext());
        builder.setInsertionPoint(lf.load);
        auto intTy = mlir::cast<cir::IntType>(lf.load.getType());
        mlir::Value c = cir::ConstantOp::create(
            builder, lf.load.getLoc(),
            cir::IntAttr::get(intTy, llvm::APInt(8, lf.byte)));
        lf.load.getResult().replaceAllUsesWith(c);
        lf.load.erase();
        if (lf.stride)
          touchedStrides.insert(lf.stride.getOperation());
        touchedCalls.insert(lf.call.getOperation());
        ctx.invalidateCaches();
        roundChanged = true;
        changed = true;
      }
      for (mlir::Operation *op : touchedStrides)
        if (cir::hasNoNonDebugUses(op))
          cir::eraseWithDebugUses(op);
      for (mlir::Operation *op : touchedCalls)
        if (cir::hasNoNonDebugUses(op))
          cir::eraseWithDebugUses(op);
      if (!roundChanged)
        break;
    }
    return changed;
  };
  kind.forward = [](cir::CallOp inner, unsigned operand, const ParamFact &fact,
                    SpecializeContext &ctx) {
    if (!classifyStdCall(inner, ctx.getSymbols()))
      return forwardsToUserCallee(inner, fact, ctx);
    return false; // apply() folds the library calls it knows in place.
  };
  return kind;
}

FactKind makeSpareCapacityKind() {
  FactKind kind;
  kind.name = "spare_capacity";
  kind.apply = [](cir::FuncOp clone, llvm::ArrayRef<ParamFact> facts,
                  SpecializeContext &ctx) {
    for (const ParamFact &f : facts) {
      auto split =
          findGrowthSplit(clone, f.param, ctx.getSymbols(),
                          [&](mlir::Value v) { return ctx.traceToParam(v); });
      if (!split)
        continue;
      mlir::Operation *site = split->ifOp ? split->ifOp.getOperation()
                                          : split->splitCall.getOperation();
      if (!site || !ctx.noWriterBefore(f.param, site))
        continue;
      commitToRoom(*split, clone);
      return true;
    }
    return false;
  };
  kind.forward = [](cir::CallOp inner, unsigned operand, const ParamFact &fact,
                    SpecializeContext &ctx) {
    auto info = classifyStdCall(inner, ctx.getSymbols());
    if (!info || operand != info->objectOperand)
      return false;
    StdKind k = getKind(info->family);
    if (k == StdKind::Sequence) {
      if (info->member != StdMember::PushBack &&
          info->member != StdMember::EmplaceBack)
        return false;
    } else if (k == StdKind::String) {
      const LibraryModel *model = getModel(info->family);
      if (!model || model->tierRule(info->family) != TierRule::SizeThreshold)
        return false;
      if (info->member != StdMember::PushBack &&
          info->member != StdMember::AppendChar)
        return false;
    } else {
      return false;
    }
    return ctx.noWriterBefore(fact.param, inner);
  };
  return kind;
}

} // namespace cir::stdlib
