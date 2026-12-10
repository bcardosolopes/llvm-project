//===- SymbolDCE.cpp - Erase dead ClangIR symbols by their linkage --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Erases the functions, variables and aliases of a module that nothing live
// references, deciding by ClangIR linkage with the roots of LLVM's GlobalDCE
// (llvm/lib/Transforms/IPO/GlobalDCE.cpp), so that the module lowers to what
// GlobalDCE would leave of its LLVM IR.
//
// MLIR's SymbolDCE reads MLIR symbol visibility, under which ClangIR keeps
// every linkonce and available_externally definition public, so it removes
// almost nothing here.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRSYMBOLDCE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// Whether an attribute named `name` holds debug information: the
/// `cir.debug*` attributes of ops and of the module, and the module's
/// `llvm.di_*` and `llvm.dbg.*` lists.
bool isDebugInfoName(llvm::StringRef name) {
  return name.starts_with("cir.debug") || name.starts_with("llvm.di_") ||
         name.starts_with("llvm.dbg.");
}

/// Calls a function for every name an operation's attributes may use to
/// reference a symbol: the root of each symbol reference, nested ones
/// included, and every string. ClangIR names some symbols by string: the
/// module's constructor and destructor lists (`#cir.global_ctor`) and its
/// annotations, which lowering resolves by name. Taking every string as a
/// possible reference can only keep a symbol, never lose one. Locations are
/// not read: the `#cir.inlined_function` frames the inliner leaves in them
/// name a callee for debug information only, and lowering does not need that
/// callee. Debug information is not read either: a subprogram names its
/// function by its linkage name, and a function that only debug information
/// names goes, as without debug information. That is every LLVM dialect
/// debug information attribute, wherever it is, and every attribute whose
/// name isDebugInfoName accepts. Attributes other than plain ones are walked
/// once each.
class SymbolRefFinder {
public:
  void forEach(Operation *op, llvm::function_ref<void(StringAttr)> fn) {
    std::optional<RegisteredOperationName> info = op->getRegisteredInfo();
    if (!info || !op->getPropertiesStorageSize()) {
      visit(op->getAttrDictionary(), fn);
      return;
    }
    for (StringAttr name : info->getAttributeNames())
      if (std::optional<Attribute> attr = op->getInherentAttr(name))
        if (*attr)
          visit(*attr, fn);
    for (NamedAttribute attr : op->getDiscardableAttrs())
      if (!isDebugInfoName(attr.getName().getValue()))
        visit(attr.getValue(), fn);
  }

  void visit(Attribute attr, llvm::function_ref<void(StringAttr)> fn) {
    if (auto ref = dyn_cast<FlatSymbolRefAttr>(attr)) {
      fn(ref.getAttr());
      return;
    }
    if (auto string = dyn_cast<StringAttr>(attr)) {
      fn(string);
      return;
    }
    if (isa<IntegerAttr, TypeAttr, UnitAttr, LLVM::DINodeAttr>(attr))
      return;
    auto it = namesByAttr.find(attr);
    if (it == namesByAttr.end()) {
      llvm::SmallVector<StringAttr, 1> names;
      collect(attr, names);
      it = namesByAttr.try_emplace(attr, std::move(names)).first;
    }
    for (StringAttr name : it->second)
      fn(name);
  }

private:
  static void collect(Attribute attr,
                      llvm::SmallVectorImpl<StringAttr> &names) {
    attr.walk<WalkOrder::PreOrder>([&](Attribute nested) -> WalkResult {
      if (isa<LLVM::DINodeAttr>(nested))
        return WalkResult::skip();
      if (auto dict = dyn_cast<DictionaryAttr>(nested)) {
        for (NamedAttribute entry : dict) {
          if (isDebugInfoName(entry.getName().getValue()))
            continue;
          names.push_back(entry.getName());
          collect(entry.getValue(), names);
        }
        return WalkResult::skip();
      }
      if (auto ref = dyn_cast<SymbolRefAttr>(nested))
        names.push_back(ref.getRootReference());
      else if (auto string = dyn_cast<StringAttr>(nested))
        names.push_back(string);
      // A member function pointer holds its function in a std::optional,
      // which the walk does not enter.
      else if (auto method = dyn_cast<cir::MethodAttr>(nested))
        if (std::optional<FlatSymbolRefAttr> symbol = method.getSymbol())
          names.push_back(symbol->getAttr());
      return WalkResult::advance();
    });
  }

  llvm::DenseMap<Attribute, llvm::SmallVector<StringAttr, 1>> namesByAttr;
};

/// What a top-level operation is to the analysis.
enum class SymbolKind {
  /// Live whatever references it.
  Root,
  /// A definition that may go when nothing live references it: local,
  /// linkonce or available_externally linkage, as GlobalDCE's
  /// isDiscardableIfUnused (see discardable()).
  Discardable,
  /// A declaration: it goes when nothing live references it.
  Declaration,
};

/// Whether a definition with `linkage` may go when nothing references it.
/// Without `linkonce`, only definitions an object's symbol table never
/// offers to the linker: local and available_externally ones.
bool discardable(cir::GlobalLinkageKind linkage, bool linkonce) {
  if (cir::isLocalLinkage(linkage) ||
      cir::isAvailableExternallyLinkage(linkage))
    return true;
  return linkonce && cir::isDiscardableIfUnused(linkage);
}

SymbolKind classify(Operation *op, bool linkonce) {
  if (auto func = dyn_cast<cir::FuncOp>(op)) {
    // A constructor or destructor of the module: llvm.global_ctors and
    // llvm.global_dtors are appending globals, which GlobalDCE keeps.
    if (func.getGlobalCtorPriority() || func.getGlobalDtorPriority())
      return SymbolKind::Root;
    // An alias is a definition (cir::FuncOp::isDeclaration).
    if (func.isDeclaration())
      return SymbolKind::Declaration;
    return discardable(func.getLinkage(), linkonce) ? SymbolKind::Discardable
                                                    : SymbolKind::Root;
  }
  if (auto global = dyn_cast<cir::GlobalOp>(op)) {
    // Before LoweringPrepare a dynamic initializer or destructor lives in the
    // variable's regions; afterwards it is a function in the constructor
    // list. Either way it runs whether or not anything names the variable.
    if (!global.getCtorRegion().empty() || !global.getDtorRegion().empty())
      return SymbolKind::Root;
    if (global.isDeclaration())
      return SymbolKind::Declaration;
    return discardable(global.getLinkage(), linkonce) ? SymbolKind::Discardable
                                                      : SymbolKind::Root;
  }
  if (auto alias = dyn_cast<cir::AliasOp>(op))
    return discardable(alias.getLinkage(), linkonce) ? SymbolKind::Discardable
                                                     : SymbolKind::Root;
  // Anything else (the class hierarchy table, for one) keeps what it names.
  return SymbolKind::Root;
}

/// The comdat group a function or variable belongs to, or a null attribute:
/// ClangIR marks a member with `comdat` and names the group with
/// `comdat_name` when it is not the symbol's own name (a C5 or D5
/// constructor or destructor group, a guard variable in its variable's
/// group), as lowering reads them.
StringAttr ownComdat(Operation *op) {
  bool member = false;
  if (auto func = dyn_cast<cir::FuncOp>(op))
    member = func.getComdat();
  else if (auto global = dyn_cast<cir::GlobalOp>(op))
    member = global.getComdat();
  if (!member)
    return {};
  if (auto name = op->getAttrOfType<StringAttr>("comdat_name"))
    return name;
  return cast<SymbolOpInterface>(op).getNameAttr();
}

/// The aliasee an alias names, or a null attribute for anything else.
StringAttr aliaseeOf(Operation *op) {
  if (auto alias = dyn_cast<cir::AliasOp>(op))
    return alias.getAliaseeAttr().getAttr();
  if (auto func = dyn_cast<cir::FuncOp>(op))
    if (FlatSymbolRefAttr aliasee = func.getAliaseeAttr())
      return aliasee.getAttr();
  return {};
}

struct CIRSymbolDCEPass : public impl::CIRSymbolDCEBase<CIRSymbolDCEPass> {
  using CIRSymbolDCEBase::CIRSymbolDCEBase;

  void runOnOperation() override {
    SymbolDCEResult result = cir::eraseDeadSymbols(getOperation(), linkonce);
    numErasedFunctions += result.functions;
    numErasedVariables += result.variables;
    numErasedAliases += result.aliases;
    numErasedDeclarations += result.declarations;
    if (!result.changed())
      markAllAnalysesPreserved();
  }
};

} // namespace

mlir::SymbolDCEResult cir::eraseDeadSymbols(mlir::ModuleOp module,
                                            bool linkonce) {
  llvm::SmallVector<Operation *> ops;
  llvm::DenseMap<StringAttr, Operation *> byName;
  for (Operation &op : *module.getBody()) {
    ops.push_back(&op);
    if (auto symbol = dyn_cast<SymbolOpInterface>(op))
      byName.try_emplace(symbol.getNameAttr(), &op);
  }
  // An alias belongs to its aliasee's comdat, as llvm::GlobalAlias::getComdat
  // answers through the aliasee: when the aliasee's group is kept, the alias
  // is kept with it, since the linker may keep this object's copy of the
  // group for another object that names the alias.
  llvm::DenseMap<Operation *, StringAttr> comdatOfOp;
  llvm::DenseMap<StringAttr, llvm::SmallVector<Operation *, 2>> comdats;
  for (Operation *op : ops) {
    Operation *object = op;
    llvm::SmallPtrSet<Operation *, 4> seen;
    while (StringAttr aliasee = aliaseeOf(object)) {
      Operation *next = byName.lookup(aliasee);
      if (!next || !seen.insert(next).second)
        break;
      object = next;
    }
    if (aliaseeOf(object))
      continue;
    if (StringAttr comdat = ownComdat(object)) {
      comdatOfOp[op] = comdat;
      comdats[comdat].push_back(op);
    }
  }
  auto comdatOf = [&](Operation *op) { return comdatOfOp.lookup(op); };

  llvm::DenseSet<Operation *> live;
  llvm::SmallVector<Operation *> worklist;
  llvm::DenseSet<StringAttr> comdatsLive;
  auto markLive = [&](Operation *op) {
    if (!live.insert(op).second)
      return;
    worklist.push_back(op);
    // A live member keeps its whole comdat, as in GlobalDCE.
    if (StringAttr comdat = comdatOf(op);
        comdat && comdatsLive.insert(comdat).second)
      for (Operation *member : comdats[comdat])
        if (live.insert(member).second)
          worklist.push_back(member);
  };
  auto markName = [&](StringAttr name) {
    if (Operation *op = byName.lookup(name))
      markLive(op);
  };

  SymbolRefFinder refs;
  // What the module's own attributes name is live: the used and
  // compiler-used lists, the constructor and destructor lists and the
  // annotations, which are appending globals in LLVM IR.
  refs.visit(module->getAttrDictionary(), markName);
  for (Operation *op : ops)
    if (classify(op, linkonce) == SymbolKind::Root)
      markLive(op);
  // A constant that only debug ops use is debug information too: what it
  // names goes as without debug information, and its debug ops follow.
  llvm::SmallVector<cir::ConstantOp> debugOnlyConstants;
  auto isDebugOp = [](Operation *user) {
    return isa<cir::DebugValueOp, cir::DebugDeclareOp>(user);
  };
  while (!worklist.empty()) {
    Operation *op = worklist.pop_back_val();
    op->walk([&](Operation *nested) {
      if (auto constant = dyn_cast<cir::ConstantOp>(nested);
          constant && !constant->use_empty() && // debug-uses: counts them
          llvm::all_of(constant->getUsers(),    // debug-uses: counts them
                       isDebugOp)) {
        debugOnlyConstants.push_back(constant);
        return;
      }
      refs.forEach(nested, markName);
    });
  }
  auto erased = [&](Operation *op) {
    return !live.contains(op) && classify(op, linkonce) != SymbolKind::Root;
  };
  // Before a symbol goes, each debug value that names it through such a
  // constant takes poison and each declaration goes, so that nothing names
  // the erased symbol.
  for (cir::ConstantOp constant : debugOnlyConstants) {
    bool namesErased = false;
    refs.forEach(constant, [&](StringAttr name) {
      if (Operation *target = byName.lookup(name); target && erased(target))
        namesErased = true;
    });
    if (!namesErased)
      continue;
    for (OpOperand &use : llvm::make_early_inc_range(
             constant->getUses())) { // debug-uses: all are debug ops
      Operation *user = use.getOwner();
      if (isa<cir::DebugDeclareOp>(user)) {
        user->erase();
        continue;
      }
      OpBuilder builder(user);
      use.set(cir::ConstantOp::create(
          builder, user->getLoc(), cir::PoisonAttr::get(constant.getType())));
    }
    constant.erase();
  }

  SymbolDCEResult result;
  for (Operation *op : ops) {
    if (!erased(op))
      continue;
    if (auto func = dyn_cast<cir::FuncOp>(op))
      ++(func.isDeclaration() ? result.declarations : result.functions);
    else if (auto global = dyn_cast<cir::GlobalOp>(op))
      ++(global.isDeclaration() ? result.declarations : result.variables);
    else if (isa<cir::AliasOp>(op))
      ++result.aliases;
    else
      continue;
    op->erase();
  }
  return result;
}

std::unique_ptr<Pass> mlir::createCIRSymbolDCEPass() {
  return std::make_unique<CIRSymbolDCEPass>();
}
