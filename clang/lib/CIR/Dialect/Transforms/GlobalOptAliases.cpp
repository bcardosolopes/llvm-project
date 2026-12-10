//===- GlobalOptAliases.cpp - LLVM GlobalOpt's alias rules on ClangIR -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Two of the alias transforms of LLVM's pre-link pipeline, on ClangIR:
//
// - OptimizeGlobalAliases (llvm/lib/Transforms/IPO/GlobalOpt.cpp:2294-2370),
//   with deleteIfDead (:1351-1380), hasUseOtherThanLLVMUsed (:2240-2254),
//   mayHaveOtherReferences (:2256-2261), hasUsesToReplace (:2263-2292) and
//   the comdats it may not discard (:2798-2810). A module-local alias of a
//   module-local object has its uses replaced by the object; a local one
//   then goes, or the object takes the name and linkage of an alias that
//   other units may reference.
// - CanonicalizeAliasesPass (llvm/lib/Transforms/Utils/CanonicalizeAliases.
//   cpp), which classic runs at the end of every pre-link pipeline: an alias
//   of an alias names the object at the end of the chain.
//
// An alias is a `cir.func` with an aliasee, or a `cir.alias` that is not an
// ifunc. The lowering's view of each symbol decides: a weak `cir.alias` has
// weak linkage, and an alias is in the comdat of the object it aliases.
//
// LLVM's uses of an alias are, in ClangIR, the `cir.get_global` and
// `cir.call` that name it, `#cir.global_view` and `#cir.method` in any
// attribute, the aliasee of another alias, the module's constructor and
// destructor lists and its used lists. A `cir.get_global` whose value only
// debug ops use is not a use, as a debug record is not. Debug information
// does not count. Any other reference to an alias (another attribute that
// names it, or a string that spells its name) leaves it as it is: such an
// alias may keep a fold LLVM makes, but gets none LLVM does not make. A use
// whose rewrite would change a type ClangIR checks also leaves its alias:
// a call that needs more than pointer bitcasts, a view with indices into
// another type, a method of another type, a thread-local address.
//
//===----------------------------------------------------------------------===//

#include "GlobalOptAliases.h"

#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/IR/CIROpsEnums.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/SymbolTable.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

using namespace mlir;

namespace {

/// Whether an attribute named `name` holds debug information, which does
/// not count as a reference (as in cir-global-opt's variable rules).
bool isDebugInfoName(llvm::StringRef name) {
  return name.starts_with("cir.debug") || name.starts_with("llvm.di_") ||
         name.starts_with("llvm.dbg.");
}

bool isAlias(Operation *op) {
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.getAliasee().has_value();
  if (auto alias = dyn_cast<cir::AliasOp>(op))
    return !alias.getIsIfunc();
  return false;
}

FlatSymbolRefAttr aliaseeOf(Operation *op) {
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.getAliaseeAttr();
  return cast<cir::AliasOp>(op).getAliaseeAttr();
}

void setAliasee(Operation *op, FlatSymbolRefAttr aliasee) {
  if (auto func = dyn_cast<cir::FuncOp>(op))
    func.setAliaseeAttr(aliasee);
  else
    cast<cir::AliasOp>(op).setAliaseeAttr(aliasee);
}

/// A global value in LLVM's terms: a variable, function or `cir.alias`.
bool isGlobalValue(Operation *op) {
  return isa<cir::GlobalOp, cir::FuncOp, cir::AliasOp>(op);
}

/// The LLVM linkage the lowering gives the symbol.
cir::GlobalLinkageKind linkageOf(Operation *op) {
  if (auto global = dyn_cast<cir::GlobalOp>(op))
    return global.getLinkage();
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.getLinkage();
  auto alias = cast<cir::AliasOp>(op);
  return alias.getWeak() ? cir::GlobalLinkageKind::WeakAnyLinkage
                         : alias.getLinkage();
}

bool dsoLocalOf(Operation *op) {
  if (auto global = dyn_cast<cir::GlobalOp>(op))
    return global.getDsoLocal();
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.getDsoLocal();
  return cast<cir::AliasOp>(op).getDsoLocal();
}

cir::VisibilityKind visibilityOf(Operation *op) {
  if (auto global = dyn_cast<cir::GlobalOp>(op))
    return global.getGlobalVisibility();
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.getGlobalVisibility();
  return cast<cir::AliasOp>(op).getGlobalVisibility();
}

Type symbolTypeOf(Operation *op) {
  if (auto global = dyn_cast<cir::GlobalOp>(op))
    return global.getSymType();
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.getFunctionType();
  return cast<cir::AliasOp>(op).getSymType();
}

/// Aliases and ifuncs are always definitions (GlobalValue::isDeclaration).
bool isDeclaration(Operation *op) {
  if (auto global = dyn_cast<cir::GlobalOp>(op))
    return global.isDeclaration();
  if (auto func = dyn_cast<cir::FuncOp>(op))
    return func.isDeclaration();
  return false;
}

/// GlobalValue::isImplicitDSOLocal (llvm/include/llvm/IR/GlobalValue.h:300).
bool isImplicitDSOLocal(cir::GlobalLinkageKind linkage,
                        cir::VisibilityKind visibility) {
  return cir::isLocalLinkage(linkage) ||
         (visibility != cir::VisibilityKind::Default &&
          linkage != cir::GlobalLinkageKind::ExternalWeakLinkage);
}

/// IsModuleLocal (GlobalOpt.cpp:2301-2304): dso_local, explicitly or
/// implicitly, and not replaceable by another definition in the link.
bool isModuleLocal(Operation *op) {
  cir::GlobalLinkageKind linkage = linkageOf(op);
  return !cir::isInterposableLinkage(linkage) &&
         (dsoLocalOf(op) || isImplicitDSOLocal(linkage, visibilityOf(op)));
}

/// The comdat a symbol is in, by the selector name the lowering gives it
/// (`comdat_name`, else the symbol's own name). An alias is in the comdat of
/// the object it aliases (GlobalValue::getComdat); an ifunc in none.
StringAttr comdatOf(Operation *op, SymbolTable &symbols) {
  llvm::SmallPtrSet<Operation *, 4> seen;
  while (op && isAlias(op)) {
    if (!seen.insert(op).second)
      return {};
    op = symbols.lookup(aliaseeOf(op).getAttr());
  }
  if (!op)
    return {};
  bool inComdat = false;
  if (auto global = dyn_cast<cir::GlobalOp>(op))
    inComdat = global.getComdat();
  else if (auto func = dyn_cast<cir::FuncOp>(op))
    inComdat = func.getComdat();
  if (!inComdat)
    return {};
  if (auto name = op->getAttrOfType<StringAttr>("comdat_name"))
    return name;
  return SymbolTable::getSymbolName(op);
}

/// The references to one symbol name.
struct Refs {
  /// The `cir.get_global` ops; the ones whose value only debug ops use are
  /// not uses, as a debug record is not.
  llvm::SmallVector<cir::GetGlobalOp> addresses;
  unsigned liveAddresses = 0;
  llvm::SmallVector<cir::CallOp> calls;
  /// The aliases whose aliasee it is.
  llvm::SmallVector<Operation *> aliasees;
  /// The ops whose attributes hold its views and methods, once per
  /// reference.
  llvm::SmallVector<Operation *> owners;
  unsigned views = 0;
  bool indexedViews = false;
  unsigned methods = 0;
  /// Entries of the constructor and destructor lists (function or data).
  unsigned listEntries = 0;
  /// Entries of the used lists: uses of LLVM's @llvm.used and
  /// @llvm.compiler.used arrays.
  unsigned usedEntries = 0;
  unsigned unknownSymbols = 0;
  unsigned unknownStrings = 0;

  /// LLVM's use count, as far as one or more matters.
  unsigned uses() const {
    return liveAddresses + calls.size() + aliasees.size() + views + methods +
           listEntries + usedEntries + unknownSymbols + unknownStrings;
  }
  bool hasUnknown() const { return unknownSymbols || unknownStrings; }

  /// Takes every reference of `other`, which then has none (as
  /// Value::replaceAllUsesWith moves every use).
  void take(Refs &other) {
    llvm::append_range(addresses, other.addresses);
    liveAddresses += other.liveAddresses;
    llvm::append_range(calls, other.calls);
    llvm::append_range(aliasees, other.aliasees);
    llvm::append_range(owners, other.owners);
    views += other.views;
    indexedViews |= other.indexedViews;
    methods += other.methods;
    listEntries += other.listEntries;
    usedEntries += other.usedEntries;
    unknownSymbols += other.unknownSymbols;
    unknownStrings += other.unknownStrings;
    other = Refs();
  }
};

using RefIndex = llvm::DenseMap<StringAttr, Refs>;

StringRef ctorsName() { return cir::CIRDialect::getGlobalCtorsAttrName(); }
StringRef dtorsName() { return cir::CIRDialect::getGlobalDtorsAttrName(); }
StringRef usedName() { return cir::CIRDialect::getLLVMUsedAttrName(); }
StringRef compilerUsedName() {
  return cir::CIRDialect::getLLVMCompilerUsedAttrName();
}

/// Adds the references in `attr` of `owner`. Views and methods are known
/// only outside the module's own attributes; every other symbol reference
/// and every string is an unknown reference to the name it spells. Types
/// reference no symbol.
void indexAttribute(Attribute attr, Operation *owner, bool knownViews,
                    RefIndex &index) {
  if (!attr || isa<IntegerAttr, FloatAttr, UnitAttr, TypeAttr, DenseArrayAttr,
                   DenseElementsAttr, LLVM::DINodeAttr, LocationAttr>(attr))
    return;
  if (auto string = dyn_cast<StringAttr>(attr)) {
    ++index[string].unknownStrings;
    return;
  }
  if (auto view = dyn_cast<cir::GlobalViewAttr>(attr)) {
    Refs &refs = index[view.getSymbol().getAttr()];
    if (!knownViews) {
      ++refs.unknownSymbols;
      return;
    }
    ++refs.views;
    refs.owners.push_back(owner);
    if (view.getIndices() && !view.getIndices().empty())
      refs.indexedViews = true;
    return;
  }
  if (auto method = dyn_cast<cir::MethodAttr>(attr)) {
    std::optional<FlatSymbolRefAttr> symbol = method.getSymbol();
    if (!symbol)
      return;
    Refs &refs = index[symbol->getAttr()];
    if (!knownViews) {
      ++refs.unknownSymbols;
      return;
    }
    ++refs.methods;
    refs.owners.push_back(owner);
    return;
  }
  if (auto ref = dyn_cast<SymbolRefAttr>(attr)) {
    ++index[ref.getRootReference()].unknownSymbols;
    return;
  }
  if (auto list = dyn_cast<ArrayAttr>(attr)) {
    for (Attribute element : list)
      indexAttribute(element, owner, knownViews, index);
    return;
  }
  if (auto dict = dyn_cast<DictionaryAttr>(attr)) {
    for (NamedAttribute entry : dict) {
      if (isDebugInfoName(entry.getName().getValue()))
        continue;
      ++index[entry.getName()].unknownStrings;
      indexAttribute(entry.getValue(), owner, knownViews, index);
    }
    return;
  }
  attr.walkImmediateSubElements(
      [&](Attribute nested) {
        indexAttribute(nested, owner, knownViews, index);
      },
      [](Type) {});
}

RefIndex buildIndex(ModuleOp module) {
  RefIndex index;
  StringRef symbolName = SymbolTable::getSymbolAttrName();
  module->walk([&](Operation *op) {
    bool isModule = op == module.getOperation();
    for (NamedAttribute attr : op->getAttrs()) {
      StringRef name = attr.getName().getValue();
      if (name == symbolName || isDebugInfoName(name))
        continue;
      if (isModule && (name == ctorsName() || name == dtorsName())) {
        if (auto list = dyn_cast<ArrayAttr>(attr.getValue())) {
          for (Attribute entry : list) {
            StringAttr function, data;
            if (auto ctor = dyn_cast<cir::GlobalCtorAttr>(entry)) {
              function = ctor.getName();
              data = ctor.getAssociatedData();
            } else if (auto dtor = dyn_cast<cir::GlobalDtorAttr>(entry)) {
              function = dtor.getName();
              data = dtor.getAssociatedData();
            } else {
              indexAttribute(entry, op, /*knownViews=*/false, index);
              continue;
            }
            ++index[function].listEntries;
            if (data)
              ++index[data].listEntries;
          }
          continue;
        }
      }
      if (isModule && (name == usedName() || name == compilerUsedName())) {
        if (auto list = dyn_cast<ArrayAttr>(attr.getValue())) {
          for (Attribute entry : list) {
            if (auto ref = dyn_cast<FlatSymbolRefAttr>(entry))
              ++index[ref.getAttr()].usedEntries;
            else
              indexAttribute(entry, op, /*knownViews=*/false, index);
          }
          continue;
        }
      }
      if (auto address = dyn_cast<cir::GetGlobalOp>(op);
          address && name == "name") {
        Refs &refs = index[address.getNameAttr().getAttr()];
        refs.addresses.push_back(address);
        if (!cir::nonDebugUsers(address.getAddr()).empty())
          ++refs.liveAddresses;
        continue;
      }
      if (auto call = dyn_cast<cir::CallOp>(op);
          call && name == cir::CIRDialect::getCalleeAttrName()) {
        if (auto callee = call.getCalleeAttr()) {
          index[callee.getAttr()].calls.push_back(call);
          continue;
        }
      }
      if (isa<cir::FuncOp, cir::AliasOp>(op) && name == "aliasee") {
        if (auto aliasee = dyn_cast<FlatSymbolRefAttr>(attr.getValue())) {
          index[aliasee.getAttr()].aliasees.push_back(op);
          continue;
        }
      }
      indexAttribute(attr.getValue(), op, /*knownViews=*/!isModule, index);
    }
  });
  return index;
}

/// The names of the used lists, as GlobalOpt's LLVMUsed (GlobalOpt.cpp:
/// 2183-2236) holds them: an entry of @llvm.used leaves @llvm.compiler.used
/// (:2299-2300).
struct UsedSets {
  llvm::DenseSet<StringAttr> used;
  llvm::DenseSet<StringAttr> compilerUsed;
  bool hasUsed = false;
  bool hasCompilerUsed = false;

  explicit UsedSets(ModuleOp module) {
    auto collect = [&](StringRef name, llvm::DenseSet<StringAttr> &set) {
      auto list = module->getAttrOfType<ArrayAttr>(name);
      if (!list)
        return false;
      for (Attribute entry : list)
        if (auto ref = dyn_cast<FlatSymbolRefAttr>(entry))
          set.insert(ref.getAttr());
      return true;
    };
    hasUsed = collect(usedName(), used);
    hasCompilerUsed = collect(compilerUsedName(), compilerUsed);
    for (StringAttr name : used)
      compilerUsed.erase(name);
  }

  bool contains(StringAttr name) const {
    return used.contains(name) || compilerUsed.contains(name);
  }

  /// syncVariablesAndSets and setUsedInitializer (GlobalOpt.cpp:2143-2181):
  /// each list is its set sorted by name, and an empty list goes.
  void sync(ModuleOp module) const {
    auto write = [&](StringRef name, bool had,
                     const llvm::DenseSet<StringAttr> &set) {
      if (!had)
        return;
      if (set.empty()) {
        module->removeAttr(name);
        return;
      }
      llvm::SmallVector<StringAttr> names(set.begin(), set.end());
      llvm::sort(names, [](StringAttr a, StringAttr b) {
        return a.getValue().compare(b.getValue()) < 0;
      });
      llvm::SmallVector<Attribute> refs;
      for (StringAttr entry : names)
        refs.push_back(FlatSymbolRefAttr::get(entry));
      module->setAttr(name, ArrayAttr::get(module.getContext(), refs));
    };
    write(usedName(), hasUsed, used);
    write(compilerUsedName(), hasCompilerUsed, compilerUsed);
  }
};

class AliasOptimizer {
public:
  AliasOptimizer(ModuleOp module, cir::GlobalAliasStats &stats)
      : module(module), symbols(module), stats(stats) {}

  /// One call of OptimizeGlobalAliases (GlobalOpt.cpp:2294-2370), with the
  /// comdats it may not discard as GlobalOpt's loop computes them before it
  /// (:2798-2810).
  bool runOnce();

  /// The aliases the last call kept for a reference or a type.
  unsigned keptUnknownUse = 0;
  unsigned keptType = 0;

private:
  /// deleteIfDead (GlobalOpt.cpp:1351-1380) for an alias.
  bool deleteIfDead(Operation *alias, Refs &refs);
  /// hasUseOtherThanLLVMUsed (GlobalOpt.cpp:2240-2254).
  bool hasUseOtherThanUsed(StringAttr name, const Refs &refs) const {
    if (refs.uses() == 0)
      return false;
    if (refs.uses() > 1)
      return true;
    return !used->contains(name);
  }
  /// mayHaveOtherReferences (GlobalOpt.cpp:2256-2261).
  bool mayHaveOtherReferences(Operation *op) const {
    return !cir::isLocalLinkage(linkageOf(op)) ||
           used->contains(SymbolTable::getSymbolName(op));
  }
  /// Whether every use of `alias` can name `target` instead.
  bool canRewrite(Operation *alias, Operation *target, const Refs &refs) const;
  /// Value::replaceAllUsesWith(Aliasee) for the alias's uses.
  void replaceUses(Operation *alias, Operation *target, Refs &refs);
  /// The rename case of OptimizeGlobalAliases (GlobalOpt.cpp:2349-2359).
  void renameTarget(Operation *alias, Operation *target);
  void eraseAlias(Operation *alias, Refs &refs);
  void rewriteLists(StringAttr from, StringAttr to);

  ModuleOp module;
  SymbolTable symbols;
  cir::GlobalAliasStats &stats;
  RefIndex index;
  llvm::DenseSet<StringAttr> notDiscardableComdats;
  std::optional<UsedSets> used;
};

bool AliasOptimizer::deleteIfDead(Operation *alias, Refs &refs) {
  cir::GlobalLinkageKind linkage = linkageOf(alias);
  // An alias is never a declaration.
  if (!cir::isDiscardableIfUnused(linkage))
    return false;
  if (StringAttr comdat = comdatOf(alias, symbols))
    if (!cir::isLocalLinkage(linkage) && notDiscardableComdats.contains(comdat))
      return false;
  if (refs.uses() != 0)
    return false;
  eraseAlias(alias, refs);
  return true;
}

void AliasOptimizer::eraseAlias(Operation *alias, Refs &refs) {
  // Its own reference to its aliasee goes with it.
  StringAttr aliasee = aliaseeOf(alias).getAttr();
  auto it = index.find(aliasee);
  if (it != index.end())
    llvm::erase(it->second.aliasees, alias);
  // The addresses only debug ops use: the debug values lose them, as LLVM's
  // SalvageDebugInfo leaves them.
  for (cir::GetGlobalOp address : refs.addresses)
    cir::eraseWithDebugUses(address);
  refs = Refs();
  index.erase(SymbolTable::getSymbolName(alias));
  symbols.erase(alias);
}

bool AliasOptimizer::canRewrite(Operation *alias, Operation *target,
                                const Refs &refs) const {
  for (cir::GetGlobalOp address : refs.addresses)
    if (address.getTls())
      return false;
  // A call must name a function of the calling convention it has.
  auto targetFunc = dyn_cast<cir::FuncOp>(target);
  if (!refs.calls.empty()) {
    if (!targetFunc)
      return false;
    for (cir::CallOp call : refs.calls)
      if (call.getCallingConv() != targetFunc.getCallingConv())
        return false;
  }
  Type aliasType = symbolTypeOf(alias);
  Type targetType = symbolTypeOf(target);
  if (aliasType == targetType)
    return true;
  // An index into the alias's type means another offset in the target's.
  if (refs.indexedViews || refs.methods)
    return false;
  if (refs.calls.empty())
    return true;
  if (targetFunc.getNoProto())
    return false;
  cir::FuncType type = targetFunc.getFunctionType();
  auto pointerCast = [](Type from, Type to) {
    auto fromPtr = dyn_cast<cir::PointerType>(from);
    auto toPtr = dyn_cast<cir::PointerType>(to);
    return fromPtr && toPtr && fromPtr.getAddrSpace() == toPtr.getAddrSpace();
  };
  for (cir::CallOp call : refs.calls) {
    // A static chain argument has no parameter.
    if (auto argAttrs = call->getAttrOfType<ArrayAttr>("cir.call_arg_attrs"))
      for (Attribute attr : argAttrs)
        if (auto dict = dyn_cast<DictionaryAttr>(attr);
            dict && dict.get("cir.nest"))
          return false;
    auto args = call.getArgOperands();
    if (type.isVarArg() || args.size() != type.getNumInputs())
      return false;
    for (auto [arg, param] : llvm::zip(args, type.getInputs()))
      if (arg.getType() != param && !pointerCast(arg.getType(), param))
        return false;
    if (type.hasVoidReturn() != (call->getNumResults() == 0))
      return false;
    if (call->getNumResults() == 1 &&
        call->getResult(0).getType() != type.getReturnType() &&
        !pointerCast(type.getReturnType(), call->getResult(0).getType()))
      return false;
  }
  return true;
}

void AliasOptimizer::rewriteLists(StringAttr from, StringAttr to) {
  for (StringRef listName : {ctorsName(), dtorsName()}) {
    auto list = module->getAttrOfType<ArrayAttr>(listName);
    if (!list)
      continue;
    auto swap = [&](StringAttr name) { return name == from ? to : name; };
    llvm::SmallVector<Attribute> entries;
    bool changed = false;
    for (Attribute entry : list) {
      if (auto ctor = dyn_cast<cir::GlobalCtorAttr>(entry)) {
        StringAttr data = ctor.getAssociatedData();
        if (ctor.getName() == from || (data && data == from)) {
          entry = cir::GlobalCtorAttr::get(
              module.getContext(), swap(ctor.getName()), ctor.getPriority(),
              data ? swap(data) : data);
          changed = true;
        }
      } else if (auto dtor = dyn_cast<cir::GlobalDtorAttr>(entry)) {
        StringAttr data = dtor.getAssociatedData();
        if (dtor.getName() == from || (data && data == from)) {
          entry = cir::GlobalDtorAttr::get(
              module.getContext(), swap(dtor.getName()), dtor.getPriority(),
              data ? swap(data) : data);
          changed = true;
        }
      }
      entries.push_back(entry);
    }
    if (changed)
      module->setAttr(listName, ArrayAttr::get(module.getContext(), entries));
  }
}

void AliasOptimizer::replaceUses(Operation *alias, Operation *target,
                                 Refs &refs) {
  StringAttr aliasName = SymbolTable::getSymbolName(alias);
  StringAttr targetName = SymbolTable::getSymbolName(target);
  FlatSymbolRefAttr aliasRef = FlatSymbolRefAttr::get(aliasName);
  FlatSymbolRefAttr targetRef = FlatSymbolRefAttr::get(targetName);
  Type targetType = symbolTypeOf(target);

  // A value of the alias's type, from one of the target's.
  auto castBack = [](Value value, Type type) {
    OpBuilder builder(value.getContext());
    builder.setInsertionPointAfterValue(value);
    auto cast = cir::CastOp::create(builder, value.getLoc(), type,
                                    cir::CastKind::bitcast, value);
    value.replaceAllUsesExcept(cast.getResult(), cast);
  };

  for (cir::GetGlobalOp address : refs.addresses) {
    address.setNameAttr(targetRef);
    Value value = address.getAddr();
    auto oldType = cast<cir::PointerType>(value.getType());
    if (oldType.getPointee() == targetType)
      continue;
    value.setType(cir::PointerType::get(targetType, oldType.getAddrSpace()));
    castBack(value, oldType);
  }

  // Calls of the same function type keep their operands and results, which
  // the verifier may have let differ from the type.
  bool sameType = symbolTypeOf(alias) == targetType;
  for (cir::CallOp call : refs.calls) {
    call.setCalleeAttr(targetRef);
    if (sameType)
      continue;
    auto type = cast<cir::FuncOp>(target).getFunctionType();
    OpBuilder builder(call);
    OperandRange args = call.getArgOperands();
    unsigned first = args.getBeginOperandIndex();
    for (unsigned i = 0, e = args.size(); i < e; ++i) {
      OpOperand &arg = call->getOpOperand(first + i);
      Type param = type.getInput(i);
      if (arg.get().getType() == param)
        continue;
      auto cast = cir::CastOp::create(builder, call.getLoc(), param,
                                      cir::CastKind::bitcast, arg.get());
      arg.set(cast.getResult());
    }
    if (call->getNumResults() == 1) {
      Value result = call->getResult(0);
      Type oldType = result.getType();
      if (oldType != type.getReturnType()) {
        result.setType(type.getReturnType());
        castBack(result, oldType);
      }
    }
  }

  for (Operation *op : refs.aliasees)
    setAliasee(op, targetRef);

  if (!refs.owners.empty()) {
    AttrTypeReplacer replacer;
    replacer.addReplacement(
        [&](cir::GlobalViewAttr view) -> std::optional<Attribute> {
          if (view.getSymbol() != aliasRef)
            return std::nullopt;
          return cir::GlobalViewAttr::get(
              view.getContext(), view.getType(), targetRef, view.getIndices(),
              view.getRawByteOffset(), view.getAddrAdjustment(),
              view.getInRange(), view.getNoCFI(), view.getInbounds());
        });
    replacer.addReplacement(
        [&](cir::MethodAttr method) -> std::optional<Attribute> {
          if (method.getSymbol() != aliasRef)
            return std::nullopt;
          return cir::MethodAttr::get(
              method.getContext(), method.getType(), targetRef,
              method.getVtableOffset(), method.getThisAdjustment(),
              method.getPtrauthDiscriminator(), method.getNoCFI());
        });
    llvm::SmallPtrSet<Operation *, 8> done;
    for (Operation *owner : refs.owners)
      if (done.insert(owner).second)
        replacer.replaceElementsIn(owner, /*replaceAttrs=*/true,
                                   /*replaceLocs=*/false,
                                   /*replaceTypes=*/false);
  }

  if (refs.listEntries)
    rewriteLists(aliasName, targetName);

  // The used lists keep naming the alias: syncVariablesAndSets writes them
  // back from their sets, which still hold it (or the target under its
  // name). Until then, LLVM counts those entries as uses of the target.
  index[targetName].take(refs);
  index[aliasName] = Refs();
}

void AliasOptimizer::renameTarget(Operation *alias, Operation *target) {
  StringAttr aliasName = SymbolTable::getSymbolName(alias);
  StringAttr oldName = SymbolTable::getSymbolName(target);
  cir::GlobalLinkageKind linkage = linkageOf(alias);
  bool dsoLocal = dsoLocalOf(alias);
  cir::VisibilityKind visibility = visibilityOf(alias);

  // The alias goes first, which frees its name.
  Refs aliasRefs;
  eraseAlias(alias, aliasRefs);

  // The target keeps its comdat, which the lowering names after it.
  bool inComdat = false;
  if (auto global = dyn_cast<cir::GlobalOp>(target))
    inComdat = global.getComdat();
  else if (auto func = dyn_cast<cir::FuncOp>(target))
    inComdat = func.getComdat();
  if (inComdat && !target->hasAttr("comdat_name"))
    target->setAttr("comdat_name", oldName);

  // takeName: every reference to the target follows it.
  if (failed(symbols.rename(target, aliasName)))
    llvm_unreachable("the alias's name is free");
  rewriteLists(oldName, aliasName);
  auto it = index.find(oldName);
  if (it != index.end()) {
    Refs refs = std::move(it->second);
    index.erase(it);
    index[aliasName].take(refs);
  }

  // setLinkage, setDSOLocal and setVisibility, in that order: the last makes
  // an implicitly dso_local value dso_local, which ClangIR leaves implicit
  // for local linkage.
  if (!cir::isLocalLinkage(linkage))
    dsoLocal |= isImplicitDSOLocal(linkage, visibility);
  MLIRContext *ctx = target->getContext();
  auto visibilityAttr = cir::VisibilityAttr::get(ctx, visibility);
  if (auto global = dyn_cast<cir::GlobalOp>(target)) {
    global.setLinkage(linkage);
    global.setDsoLocal(dsoLocal);
    global.setGlobalVisibilityAttr(visibilityAttr);
  } else if (auto func = dyn_cast<cir::FuncOp>(target)) {
    func.setLinkage(linkage);
    func.setDsoLocal(dsoLocal);
    func.setGlobalVisibilityAttr(visibilityAttr);
  } else {
    auto other = cast<cir::AliasOp>(target);
    other.setLinkage(linkage);
    other.setWeak(false);
    other.setDsoLocal(dsoLocal);
    other.setGlobalVisibilityAttr(visibilityAttr);
  }
  // As CIRGen gives a symbol of that linkage.
  SymbolTable::setSymbolVisibility(
      target, cir::isLocalLinkage(linkage) ? SymbolTable::Visibility::Private
                                           : SymbolTable::Visibility::Public);
}

bool AliasOptimizer::runOnce() {
  keptUnknownUse = keptType = 0;
  used.emplace(module);
  if (llvm::none_of(module.getBody()->getOperations(),
                    [](Operation &op) { return isAlias(&op); })) {
    used->sync(module);
    return false;
  }
  index = buildIndex(module);

  // The comdats that are not discardable (GlobalOpt.cpp:2798-2810).
  notDiscardableComdats.clear();
  llvm::SmallVector<Operation *> aliases;
  for (Operation &op : module.getBody()->getOperations()) {
    if (!isGlobalValue(&op))
      continue;
    if (isAlias(&op))
      aliases.push_back(&op);
    StringAttr comdat = comdatOf(&op, symbols);
    if (!comdat)
      continue;
    unsigned uses = 0;
    auto it = index.find(SymbolTable::getSymbolName(&op));
    if (it != index.end())
      uses = it->second.uses();
    cir::GlobalLinkageKind linkage = linkageOf(&op);
    bool keep;
    if (isa<cir::FuncOp>(op) && !isAlias(&op)) {
      // Function::isDefTriviallyDead.
      keep =
          !((cir::isLinkOnceLinkage(linkage) || cir::isLocalLinkage(linkage) ||
             cir::isAvailableExternallyLinkage(linkage)) &&
            uses == 0);
    } else {
      keep = !cir::isDiscardableIfUnused(linkage) || uses != 0;
    }
    if (keep)
      notDiscardableComdats.insert(comdat);
  }

  bool changed = false;
  for (Operation *alias : aliases) {
    StringAttr aliasName = SymbolTable::getSymbolName(alias);
    // A copy: the index changes under the steps below.
    Refs refs = index.lookup(aliasName);
    if (deleteIfDead(alias, refs)) {
      ++stats.removed;
      changed = true;
      continue;
    }

    // If the alias can change at link time, nothing can be done.
    if (!isModuleLocal(alias))
      continue;
    Operation *target = symbols.lookup(aliaseeOf(alias).getAttr());
    // An aliasee is a definition in valid IR.
    if (!target || !isGlobalValue(target) || isDeclaration(target) ||
        (isa<cir::AliasOp>(target) && !isAlias(target)) ||
        !isModuleLocal(target))
      continue;

    // hasUsesToReplace (GlobalOpt.cpp:2263-2292).
    if (cir::isWeakForLinker(linkageOf(alias)))
      continue;
    bool rename = false;
    bool replace = hasUseOtherThanUsed(aliasName, refs);
    if (mayHaveOtherReferences(alias) && !mayHaveOtherReferences(target)) {
      rename = true;
      replace = true;
    }
    if (!replace)
      continue;

    // What ClangIR cannot rewrite leaves the alias as it is.
    if (refs.hasUnknown()) {
      ++keptUnknownUse;
      continue;
    }
    if (rename) {
      auto it = index.find(SymbolTable::getSymbolName(target));
      if (it != index.end() &&
          (it->second.unknownStrings || it->second.methods)) {
        ++keptUnknownUse;
        continue;
      }
    }
    if (!canRewrite(alias, target, refs)) {
      ++keptType;
      continue;
    }

    replaceUses(alias, target, refs);
    ++stats.resolved;
    changed = true;

    if (rename) {
      renameTarget(alias, target);
    } else {
      if (mayHaveOtherReferences(alias))
        continue;
      eraseAlias(alias, refs);
    }
    ++stats.removed;
  }

  used->sync(module);
  return changed;
}

} // namespace

bool cir::optimizeGlobalAliases(ModuleOp module, GlobalAliasStats &stats) {
  AliasOptimizer optimizer(module, stats);
  bool changed = false;
  while (optimizer.runOnce())
    changed = true;
  stats.keptUnknownUse += optimizer.keptUnknownUse;
  stats.keptType += optimizer.keptType;
  return changed;
}

bool cir::canonicalizeAliases(ModuleOp module, GlobalAliasStats &stats) {
  SymbolTable symbols(module);
  bool changed = false;
  for (Operation &op : module.getBody()->getOperations()) {
    if (!isAlias(&op))
      continue;
    // The end of the chain: the first aliasee that is not an alias.
    FlatSymbolRefAttr aliasee = aliaseeOf(&op);
    llvm::SmallPtrSet<Operation *, 4> seen = {&op};
    Operation *target = symbols.lookup(aliasee.getAttr());
    while (target && isAlias(target)) {
      if (!seen.insert(target).second) {
        target = nullptr;
        break;
      }
      aliasee = aliaseeOf(target);
      target = symbols.lookup(aliasee.getAttr());
    }
    if (!target || aliasee == aliaseeOf(&op))
      continue;
    setAliasee(&op, aliasee);
    ++stats.canonicalized;
    changed = true;
  }
  return changed;
}
