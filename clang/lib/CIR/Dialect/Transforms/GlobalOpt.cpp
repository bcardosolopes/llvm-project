//===- GlobalOpt.cpp - Fold ClangIR variables only loaded and stored ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Three of LLVM GlobalOpt's rules for a variable of local linkage whose
// address only plain loads and stores use (llvm/lib/Transforms/IPO/
// GlobalOpt.cpp, processInternalGlobal):
//
// - nothing loads it: its stores go, then the variable (CleanupConstant-
//   GlobalUsers on a global that is never loaded);
// - every store stores its initializer: a load gives the initializer
//   (GlobalStatus::InitializerStored makes the global constant);
// - it starts null, every store stores one other constant, and every load
//   is only called: a load gives that constant, since a call of null is
//   undefined (optimizeOnceStoredGlobal, OptimizeAwayTrappingUsesOfLoads).
//
// A CPU dispatch pointer is the common case: `static fn *p = NULL;` set by a
// function that picks an implementation, of which one is compiled for the
// target, and called through elsewhere.
//
//===----------------------------------------------------------------------===//

#include "GlobalOptAliases.h"
#include "PassDetail.h"
#include "StaticCtors.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallVector.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRGLOBALOPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// Whether an attribute named `name` holds debug information, which does
/// not count as a reference (as in SymbolDCE).
bool isDebugInfoName(llvm::StringRef name) {
  return name.starts_with("cir.debug") || name.starts_with("llvm.di_") ||
         name.starts_with("llvm.dbg.");
}

/// Adds every name an attribute may use to reference a symbol: symbol
/// references and every string, as SymbolDCE counts them. A string that
/// happens to spell a variable's name only keeps the variable.
void collectNames(Attribute attr, llvm::DenseSet<StringAttr> &names) {
  attr.walk<WalkOrder::PreOrder>([&](Attribute nested) -> WalkResult {
    if (isa<LLVM::DINodeAttr, LocationAttr>(nested))
      return WalkResult::skip();
    if (auto dict = dyn_cast<DictionaryAttr>(nested)) {
      for (NamedAttribute entry : dict) {
        if (isDebugInfoName(entry.getName().getValue()))
          continue;
        names.insert(entry.getName());
        collectNames(entry.getValue(), names);
      }
      return WalkResult::skip();
    }
    if (auto ref = dyn_cast<SymbolRefAttr>(nested))
      names.insert(ref.getRootReference());
    else if (auto string = dyn_cast<StringAttr>(nested))
      names.insert(string);
    else if (auto method = dyn_cast<cir::MethodAttr>(nested))
      if (std::optional<FlatSymbolRefAttr> symbol = method.getSymbol())
        names.insert(symbol->getAttr());
    return WalkResult::advance();
  });
}

/// The names an operation references other than through a `cir.get_global`
/// of a variable: every attribute, except a symbol's own name and the name
/// a `cir.get_global` reads.
void collectOtherReferences(Operation *op, llvm::DenseSet<StringAttr> &names) {
  StringRef symbolName = SymbolTable::getSymbolAttrName();
  bool isGetGlobal = isa<cir::GetGlobalOp>(op);
  for (NamedAttribute attr : op->getAttrs()) {
    StringRef name = attr.getName().getValue();
    if (name == symbolName || isDebugInfoName(name))
      continue;
    if (isGetGlobal && name == "name")
      continue;
    collectNames(attr.getValue(), names);
  }
}

/// A constant a store may store, or a load may give: a `cir.const` or the
/// address of a function or variable. An initializer that names a symbol
/// keeps its `#cir.global_view` (which may decay an array to a pointer to
/// its first element) to rebuild it; a stored address has only the symbol.
struct ConstantValue {
  Attribute attr;           // the `cir.const` value or the view, or null
  FlatSymbolRefAttr symbol; // the address, or null
  Type type;

  bool operator==(const ConstantValue &other) const {
    if (type != other.type)
      return false;
    if (symbol || other.symbol)
      return symbol == other.symbol;
    return attr == other.attr;
  }
  bool isNull() const {
    auto ptr = dyn_cast_if_present<cir::ConstPtrAttr>(attr);
    return ptr && ptr.isNullValue();
  }
};

std::optional<ConstantValue> getStoredConstant(Value value) {
  Operation *def = value.getDefiningOp();
  if (auto constant = dyn_cast_if_present<cir::ConstantOp>(def)) {
    Attribute attr = constant.getValue();
    if (!isa<cir::IntAttr, cir::BoolAttr, cir::ConstPtrAttr>(attr))
      return std::nullopt;
    return ConstantValue{attr, {}, value.getType()};
  }
  if (auto address = dyn_cast_if_present<cir::GetGlobalOp>(def)) {
    if (address.getTls())
      return std::nullopt;
    return ConstantValue{{}, address.getNameAttr(), value.getType()};
  }
  return std::nullopt;
}

/// Whether `type` is the type `cir.get_global` gives for `symbol`: a
/// pointer to the function or variable's own type.
bool isAddressType(SymbolTable &symbols, FlatSymbolRefAttr symbol, Type type) {
  auto ptr = dyn_cast<cir::PointerType>(type);
  if (!ptr || ptr.getAddrSpace())
    return false;
  Operation *target = symbols.lookup(symbol.getAttr());
  if (auto func = dyn_cast_if_present<cir::FuncOp>(target))
    return ptr.getPointee() == func.getFunctionType();
  if (auto var = dyn_cast_if_present<cir::GlobalOp>(target))
    return ptr.getPointee() == var.getSymType() && !var.getTlsModelAttr();
  return false;
}

std::optional<ConstantValue> getInitializer(SymbolTable &symbols,
                                            cir::GlobalOp global) {
  std::optional<Attribute> init = global.getInitialValue();
  if (!init || !*init)
    return std::nullopt;
  Type type = global.getSymType();
  if (auto view = dyn_cast<cir::GlobalViewAttr>(*init)) {
    if (view.getIndices() || view.getType() != type)
      return std::nullopt;
    if (isAddressType(symbols, view.getSymbol(), type))
      return ConstantValue{{}, view.getSymbol(), type};
    return ConstantValue{view, view.getSymbol(), type};
  }
  if (auto typed = dyn_cast<TypedAttr>(*init);
      typed && typed.getType() == type &&
      isa<cir::IntAttr, cir::BoolAttr, cir::ConstPtrAttr>(typed))
    return ConstantValue{typed, {}, type};
  return std::nullopt;
}

/// Materializes `value` just before `user`.
Value materialize(OpBuilder &builder, Operation *user,
                  const ConstantValue &value) {
  builder.setInsertionPoint(user);
  if (value.symbol && !value.attr)
    return cir::GetGlobalOp::create(builder, user->getLoc(), value.type,
                                    value.symbol);
  return cir::ConstantOp::create(builder, user->getLoc(),
                                 cast<TypedAttr>(value.attr));
}

/// The loads, stores and address computations of one variable.
struct Accesses {
  SmallVector<cir::GetGlobalOp> addresses;
  SmallVector<cir::LoadOp> loads;
  SmallVector<cir::StoreOp> stores;
  bool simple = true;
};

/// Whether a call of null is defined in `op`'s function
/// (-fno-delete-null-pointer-checks), as LLVM's NullPointerIsDefined.
bool nullPointerIsValid(Operation *op) {
  auto func = op->getParentOfType<cir::FuncOp>();
  if (!func)
    return true;
  std::optional<cir::ExtraFuncAttributesAttr> extra = func.getExtraAttrs();
  return extra && *extra && extra->getElements().get("null-pointer-is-valid");
}

/// Whether `load`'s value is only called: the indirect callee of calls
/// that do not also pass it, in a function where calling null is undefined.
bool isOnlyCalled(cir::LoadOp load) {
  if (nullPointerIsValid(load))
    return false;
  Value value = load.getResult();
  for (Operation *user : cir::nonDebugUsers(value)) {
    auto call = dyn_cast<cir::CallOp>(user);
    if (!call || !call.isIndirect() || call.getIndirectCall() != value)
      return false;
    for (Value arg : call.getArgOperands())
      if (arg == value)
        return false;
  }
  return true;
}

bool isEligible(cir::GlobalOp global) {
  cir::GlobalLinkageKind linkage = global.getLinkage();
  if (linkage != cir::GlobalLinkageKind::InternalLinkage &&
      linkage != cir::GlobalLinkageKind::PrivateLinkage)
    return false;
  if (global.getTlsModelAttr() || global.getSectionAttr() ||
      global.getComdat() || global.getAnnotationsAttr() ||
      global.getAddrSpaceAttr() || !global.getCtorRegion().empty() ||
      !global.getDtorRegion().empty())
    return false;
  return isa<cir::IntType, cir::BoolType, cir::PointerType>(
      global.getSymType());
}

struct CIRGlobalOptPass : public impl::CIRGlobalOptBase<CIRGlobalOptPass> {
  using CIRGlobalOptBase::CIRGlobalOptBase;

  /// Every `cir.get_global`, by the name it reads.
  llvm::MapVector<StringAttr, Accesses> accesses;

  /// The entry of the symbol `address` reads, without adding one: `fold`
  /// holds a reference into the map. A symbol without one is named only by
  /// initializers, so the pass never folds it.
  Accesses *findAccesses(cir::GetGlobalOp address) {
    auto it = accesses.find(address.getNameAttr().getAttr());
    return it == accesses.end() ? nullptr : &it->second;
  }

  void runOnOperation() override {
    ModuleOp module = getOperation();
    if (rules != "all" && rules != "none") {
      module.emitError() << "cir-global-opt: rules must be all or none, not '"
                         << rules << "'";
      return signalPassFailure();
    }
    // GlobalOpt's order: the static constructors, the variables' rules, then
    // the aliases; classic's pre-link pipeline canonicalizes aliases after
    // GlobalOpt.
    bool changed = false;
    if (staticCtors) {
      cir::StaticCtorStats stats;
      cir::StaticCtorBudget budget;
      budget.loopIterations = loopBudget;
      budget.operations = opBudget;
      budget.loopNonZeroBytes = loopNonZeroBytes;
      changed |= cir::evaluateStaticCtors(module, stats, budget);
      numCtorsEvaluated += stats.evaluated;
      numAtExitRemoved += stats.atExitRemoved;
      numLoopBudgetRefused += stats.loopBudgetRefused;
      numOpBudgetRefused += stats.opBudgetRefused;
      numNonZeroRefused += stats.nonZeroRefused;
      numP3Refused += stats.p3Refused;
      numLoopNonZeroBytes += stats.loopNonZeroBytes;
    }
    if (rules == "all")
      changed |= runVariableRules(module);
    cir::GlobalAliasStats aliasStats;
    if (aliases)
      changed |= cir::optimizeGlobalAliases(module, aliasStats);
    if (canonicalizeAliases)
      changed |= cir::canonicalizeAliases(module, aliasStats);
    numAliasesResolved += aliasStats.resolved;
    numAliasesRemoved += aliasStats.removed;
    numAliasesKeptUnknownUse += aliasStats.keptUnknownUse;
    numAliasesKeptType += aliasStats.keptType;
    numAliasesCanonicalized += aliasStats.canonicalized;
    if (!changed)
      markAllAnalysesPreserved();
  }

  /// The three variable rules; returns whether the module changed.
  bool runVariableRules(ModuleOp module) {
    llvm::DenseSet<StringAttr> otherReferences;
    accesses.clear();
    module->walk([&](Operation *op) {
      collectOtherReferences(op, otherReferences);
      auto address = dyn_cast<cir::GetGlobalOp>(op);
      if (!address)
        return;
      Accesses &entry = accesses[address.getNameAttr().getAttr()];
      entry.addresses.push_back(address);
      if (address.getTls())
        entry.simple = false;
    });

    OpBuilder builder(module.getContext());
    SymbolTable symbols(module);
    bool changed = false;
    for (cir::GlobalOp global :
         llvm::make_early_inc_range(module.getOps<cir::GlobalOp>())) {
      StringAttr name = global.getSymNameAttr();
      if (!isEligible(global) || otherReferences.contains(name))
        continue;
      Accesses &entry = accesses[name];
      if (!entry.simple || !classify(global, entry))
        continue;
      changed |= fold(builder, symbols, global, entry);
    }
    return changed;
  }

  /// Sorts every use of the variable's addresses into loads and stores, or
  /// returns false for any other use.
  bool classify(cir::GlobalOp global, Accesses &entry) {
    Type type = global.getSymType();
    for (cir::GetGlobalOp address : entry.addresses) {
      Value addr = address.getAddr();
      for (Operation *user : cir::nonDebugUsers(addr)) {
        if (auto load = dyn_cast<cir::LoadOp>(user)) {
          if (load.getAddr() != addr || load.getIsVolatile() ||
              load.getMemOrder() || load.getType() != type)
            return false;
          entry.loads.push_back(load);
          continue;
        }
        if (auto store = dyn_cast<cir::StoreOp>(user)) {
          if (store.getAddr() != addr || store.getValue() == addr ||
              store.getIsVolatile() || store.getMemOrder() ||
              store.getValue().getType() != type)
            return false;
          entry.stores.push_back(store);
          continue;
        }
        return false;
      }
    }
    return true;
  }

  bool fold(OpBuilder &builder, SymbolTable &symbols, cir::GlobalOp global,
            Accesses &entry) {
    if (!entry.loads.empty()) {
      std::optional<ConstantValue> value = loadedValue(symbols, global, entry);
      if (!value)
        return false;
      for (cir::LoadOp load : entry.loads) {
        Value folded = materialize(builder, load, *value);
        if (auto address = folded.getDefiningOp<cir::GetGlobalOp>())
          if (Accesses *other = findAccesses(address))
            other->addresses.push_back(address);
        load.getResult().replaceAllUsesWith(folded);
        load.erase();
        ++numFoldedLoads;
      }
      entry.loads.clear();
    }
    // Nothing loads the variable now: what it holds is never read.
    for (cir::StoreOp store : entry.stores) {
      Operation *def = store.getValue().getDefiningOp();
      store.erase();
      ++numErasedStores;
      // The stored constant, if nothing else uses it. An address leaves the
      // list of its symbol's addresses first.
      if (isa_and_present<cir::ConstantOp, cir::GetGlobalOp>(def) &&
          cir::isTriviallyDeadIgnoringDebug(def)) {
        if (auto address = dyn_cast<cir::GetGlobalOp>(def))
          if (Accesses *other = findAccesses(address))
            llvm::erase(other->addresses, address);
        cir::eraseWithDebugUses(def);
      }
    }
    for (cir::GetGlobalOp address : entry.addresses)
      cir::eraseWithDebugUses(address);
    symbols.erase(global);
    ++numErasedVariables;
    return true;
  }

  /// What every load of the variable gives, if one constant.
  std::optional<ConstantValue> loadedValue(SymbolTable &symbols,
                                           cir::GlobalOp global,
                                           const Accesses &entry) {
    std::optional<ConstantValue> init = getInitializer(symbols, global);
    if (!init)
      return std::nullopt;
    std::optional<ConstantValue> stored;
    bool allStoreInit = true;
    for (cir::StoreOp store : entry.stores) {
      std::optional<ConstantValue> value = getStoredConstant(store.getValue());
      if (!value)
        return std::nullopt;
      if (!(*value == *init))
        allStoreInit = false;
      if (stored && !(*stored == *value))
        stored = ConstantValue{}; // two different constants
      else if (!stored)
        stored = value;
    }
    if (allStoreInit)
      return init;
    // Null at first, one other constant stored, and only called: a load
    // before the store would call null. Null may be a valid address in
    // another address space.
    if (!init->isNull() || !stored || (!stored->attr && !stored->symbol) ||
        stored->isNull() ||
        cast<cir::PointerType>(global.getSymType()).getAddrSpace())
      return std::nullopt;
    for (cir::StoreOp store : entry.stores)
      if (!(*getStoredConstant(store.getValue()) == *stored))
        return std::nullopt;
    for (cir::LoadOp load : entry.loads)
      if (!isOnlyCalled(load))
        return std::nullopt;
    return stored;
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRGlobalOptPass() {
  return std::make_unique<CIRGlobalOptPass>();
}
