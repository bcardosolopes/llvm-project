//===- CIRClassHierarchy.cpp - The class hierarchy table and its analyses -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/IR/CIRClassHierarchy.h"

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"

#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Builders.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Process.h"

using namespace cir;

static llvm::cl::opt<bool> clClassHierarchy(
    "clangir-class-hierarchy",
    llvm::cl::desc("Emit ClangIR's class hierarchy table (cir.class_info) and "
                   "raised virtual call sites"),
    llvm::cl::init(false));

static llvm::cl::opt<bool> clHierarchyDevirt(
    "clangir-hierarchy-devirt",
    llvm::cl::desc("Devirtualize virtual calls from ClangIR's class hierarchy "
                   "(implies -clangir-class-hierarchy)"),
    llvm::cl::init(false));

static llvm::cl::opt<bool> clHierarchyVFE(
    "clangir-hierarchy-vfe",
    llvm::cl::desc("Null the vtable slots of local classes that no call can "
                   "load (implies -clangir-class-hierarchy)"),
    llvm::cl::init(false));

static llvm::cl::opt<std::string> clHierarchyStatsDir(
    "clangir-hierarchy-stats-dir",
    llvm::cl::desc("Append the hierarchy pass's counts for each unit, as one "
                   "JSON line, to a file of this directory, or to stderr "
                   "after `cir-hierarchy-stats: ` for -"),
    llvm::cl::init(""));

std::string cir::hierarchyStatsFile() {
  if (clHierarchyStatsDir.empty() || clHierarchyStatsDir == "-")
    return clHierarchyStatsDir;
  return (clHierarchyStatsDir + "/" +
          llvm::Twine(llvm::sys::Process::getProcessId()) + ".jsonl")
      .str();
}

bool cir::isHierarchyDevirtEnabled() { return clHierarchyDevirt; }
bool cir::isHierarchyVFEEnabled() { return clHierarchyVFE; }
bool cir::isClassHierarchyEnabled() {
  return clClassHierarchy || clHierarchyDevirt || clHierarchyVFE;
}

//===----------------------------------------------------------------------===//
// Expansion for lowering
//===----------------------------------------------------------------------===//

void cir::expandClassHierarchy(mlir::ModuleOp module) {
  // A module without the table has no raised calls or marks either: CIRGen
  // emits all of them or none, and cir-link keeps every input's class ops.
  if (!module->hasAttr(classHierarchyAttrName) &&
      module.getOps<ClassInfoOp>().empty())
    return;
  llvm::SmallVector<VTableLoadVirtualFnOp> loads;
  llvm::SmallVector<ClassInfoOp> infos;
  bool marks = false;
  module.walk([&](mlir::Operation *op) {
    if (auto load = mlir::dyn_cast<VTableLoadVirtualFnOp>(op))
      loads.push_back(load);
    else if (auto info = mlir::dyn_cast<ClassInfoOp>(op))
      infos.push_back(info);
    else if (op->hasAttr(dynamicTypeAttrName) || op->hasAttr(thisClassAttrName))
      marks = true;
  });
  if (marks)
    module.walk([](mlir::Operation *op) {
      op->removeAttr(dynamicTypeAttrName);
      op->removeAttr(thisClassAttrName);
    });
  module->removeAttr(classHierarchyAttrName);
  for (ClassInfoOp info : infos)
    info.erase();

  // The ops CIRGen's getVirtualFunctionPointer emits without the table, in the
  // same order and at the same location.
  mlir::OpBuilder builder(module.getContext());
  for (VTableLoadVirtualFnOp load : loads) {
    builder.setInsertionPoint(load);
    mlir::Location loc = load.getLoc();
    auto resultTy = mlir::cast<cir::PointerType>(load.getType());
    mlir::Value fn;
    if (load.getRelativeLayout()) {
      auto u32 = cir::IntType::get(builder.getContext(), 32,
                                   /*isSigned=*/false);
      uint64_t byteOffset = static_cast<uint32_t>(load.getSlot() * 4);
      mlir::Value offset = cir::ConstantOp::create(
          builder, loc, cir::IntAttr::get(u32, byteOffset));
      auto call = cir::LLVMIntrinsicCallOp::create(
          builder, loc, builder.getStringAttr("load.relative"), resultTy,
          mlir::ValueRange{load.getVptr(), offset});
      call->setAttr("tail", builder.getUnitAttr());
      if (load.getInvariantLoad())
        call->setAttr("cir.invariant_load", builder.getUnitAttr());
      fn = call.getResult();
    } else {
      auto slotPtrTy = cir::PointerType::get(resultTy, resultTy.getAddrSpace());
      mlir::Value slotPtr = cir::VTableGetVirtualFnAddrOp::create(
          builder, loc, slotPtrTy, load.getVptr(), load.getSlot());
      mlir::IntegerAttr align;
      if (std::optional<uint64_t> a = load.getAlignment(); a && *a)
        align = builder.getI64IntegerAttr(*a);
      auto slotLoad = cir::LoadOp::create(
          builder, loc, slotPtr, /*isDeref=*/false, /*isVolatile=*/false,
          /*is_nontemporal=*/false, align,
          /*sync_scope=*/cir::SyncScopeKindAttr{},
          /*mem_order=*/cir::MemOrderAttr{}, /*tbaa=*/{});
      if (load.getInvariantLoad())
        slotLoad->setAttr("cir.invariant_load", builder.getUnitAttr());
      fn = slotLoad.getResult();
    }
    load.getResult().replaceAllUsesWith(fn);
    load.erase();
  }
}

//===----------------------------------------------------------------------===//
// ClassHierarchy
//===----------------------------------------------------------------------===//

ClassHierarchy::ClassHierarchy(mlir::ModuleOp module)
    : module(module), symbols(module) {
  for (auto info : module.getOps<ClassInfoOp>()) {
    classes.push_back(info);
    bySymbol[info.getSymName()] = info;
    // CIRGen gives each class its own record type, but cir-link can give two
    // units' classes one: such a record names neither.
    auto [it, inserted] = byRecord.try_emplace(info.getRecord(), info);
    if (!inserted)
      it->second = ClassInfoOp();
  }
  for (ClassInfoOp info : classes) {
    auto &list = bases[info.getOperation()];
    for (mlir::Attribute attr : info.getBases()) {
      auto base = mlir::cast<ClassBaseAttr>(attr);
      if (ClassInfoOp b = lookup(base.getBase()))
        list.push_back(b);
    }
  }
}

llvm::ArrayRef<ClassInfoOp> ClassHierarchy::basesOrSelf(ClassInfoOp cls) {
  std::unique_ptr<llvm::SmallVector<ClassInfoOp>> &cached =
      basesCache[cls.getOperation()];
  if (cached)
    return *cached;
  auto list = std::make_unique<llvm::SmallVector<ClassInfoOp>>();
  llvm::SmallVector<ClassInfoOp> work{cls};
  llvm::DenseSet<mlir::Operation *> seen;
  while (!work.empty()) {
    ClassInfoOp c = work.pop_back_val();
    if (!seen.insert(c.getOperation()).second)
      continue;
    list->push_back(c);
    auto it = bases.find(c.getOperation());
    if (it != bases.end())
      llvm::append_range(work, it->second);
  }
  // The map may have grown while the list was built.
  std::unique_ptr<llvm::SmallVector<ClassInfoOp>> &slot =
      basesCache[cls.getOperation()];
  slot = std::move(list);
  return *slot;
}

void ClassHierarchy::computeDerived() {
  if (derivedComputed)
    return;
  derivedComputed = true;
  for (ClassInfoOp c : classes)
    for (ClassInfoOp b : basesOrSelf(c))
      derived[b.getOperation()].push_back(c);
}

llvm::ArrayRef<ClassInfoOp> ClassHierarchy::derivedOrSelf(ClassInfoOp cls) {
  computeDerived();
  auto it = derived.find(cls.getOperation());
  if (it == derived.end())
    return {};
  return it->second;
}

bool ClassHierarchy::isDerivedOrSelf(ClassInfoOp d, ClassInfoOp b) {
  return llvm::is_contained(basesOrSelf(d), b);
}

bool ClassHierarchy::hasVirtualBaseInChain(ClassInfoOp cls) {
  return llvm::any_of(basesOrSelf(cls),
                      [](ClassInfoOp c) { return c.getVirtualBases(); });
}

llvm::SmallVector<VTableAddressPointAttr, 1>
ClassHierarchy::addressPointsFor(ClassInfoOp cls, ClassInfoOp base) const {
  llvm::SmallVector<VTableAddressPointAttr, 1> out;
  for (mlir::Attribute attr : cls.getAddressPoints()) {
    auto ap = mlir::cast<VTableAddressPointAttr>(attr);
    for (mlir::Attribute b : ap.getBases())
      if (mlir::cast<mlir::FlatSymbolRefAttr>(b).getValue() ==
          base.getSymName()) {
        out.push_back(ap);
        break;
      }
  }
  return out;
}

std::optional<unsigned> ClassHierarchy::slotCount(ClassInfoOp cls) const {
  auto aps = addressPointsFor(cls, cls);
  if (aps.size() != 1)
    return std::nullopt;
  return aps.front().getSlots().size();
}

bool ClassHierarchy::mayBeInstalled(ClassInfoOp cls) {
  mlir::FlatSymbolRefAttr vtable = cls.getVtableAttr();
  if (!vtable)
    return true;
  if (!referencedSymbols) {
    referencedSymbols.emplace();
    for (mlir::Operation &top : module.getBody()->getOperations()) {
      if (mlir::isa<ClassInfoOp, cir::AliasOp>(top))
        continue;
      llvm::StringRef self;
      if (auto sym = mlir::dyn_cast<mlir::SymbolOpInterface>(top))
        self = sym.getName();
      top.walk([&](mlir::Operation *op) {
        op->getAttrDictionary().walk([&](mlir::FlatSymbolRefAttr ref) {
          if (ref.getValue() != self)
            referencedSymbols->insert(ref.getValue());
        });
      });
    }
  }
  llvm::StringRef name = vtable.getValue();
  return referencedSymbols->contains(name) ||
         referencedSymbols->contains((name + ".local").str());
}

llvm::SmallVector<ClassInfoOp>
ClassHierarchy::dispatchClasses(ClassInfoOp base, ClassInfoOp complete,
                                bool phased) {
  llvm::SmallVector<ClassInfoOp> out;
  if (!phased) {
    out.push_back(complete);
    return out;
  }
  // Construction vtables, not the classes' own, serve the phases of a class
  // with a virtual base.
  if (hasVirtualBaseInChain(complete))
    return out;
  for (ClassInfoOp c : basesOrSelf(complete))
    if (isDerivedOrSelf(c, base))
      out.push_back(c);
  return out;
}

mlir::Value ClassHierarchy::objectOfVPtr(mlir::Value vptr) {
  auto load = vptr.getDefiningOp<cir::LoadOp>();
  if (!load)
    return {};
  auto getVPtr = load.getAddr().getDefiningOp<cir::VTableGetVPtrOp>();
  if (!getVPtr)
    return {};
  return getVPtr.getSrc();
}

void ClassHierarchy::computeCallers() {
  directCallers.emplace();
  for (mlir::Operation &top : module.getBody()->getOperations()) {
    if (mlir::isa<ClassInfoOp>(top))
      continue;
    top.walk([&](mlir::Operation *op) {
      mlir::FlatSymbolRefAttr callee;
      if (auto call = mlir::dyn_cast<cir::CallOp>(op))
        callee = call.getCalleeAttr();
      else if (auto call = mlir::dyn_cast<cir::TryCallOp>(op))
        callee = call.getCalleeAttr();
      op->getAttrDictionary().walk([&](mlir::FlatSymbolRefAttr ref) {
        if (ref != callee)
          addressTaken.insert(ref.getValue());
      });
      if (callee)
        if (auto fn = symbols.lookup<cir::FuncOp>(callee.getValue()))
          (*directCallers)[fn.getOperation()].push_back(op);
    });
  }
}

const llvm::SmallVector<mlir::Operation *> *
ClassHierarchy::knownCallers(cir::FuncOp fn) {
  if (!cir::isLocalLinkage(fn.getLinkage()) || fn.isDeclaration() ||
      fn.getAliasee())
    return nullptr;
  if (!directCallers)
    computeCallers();
  if (addressTaken.contains(fn.getSymName()))
    return nullptr;
  auto it = directCallers->find(fn.getOperation());
  if (it == directCallers->end())
    return nullptr;
  return &it->second;
}

bool ClassHierarchy::walkParameter(mlir::BlockArgument arg, unsigned depth,
                                   bool sawBitcast,
                                   llvm::DenseSet<mlir::Value> visited[2],
                                   llvm::SmallVectorImpl<ReceiverClass> &out,
                                   ReceiverStop &stop) {
  auto fn = mlir::dyn_cast<cir::FuncOp>(arg.getOwner()->getParentOp());
  if (!fn) {
    stop = ReceiverStop::Parameter;
    return false;
  }
  unsigned index = arg.getArgNumber();
  // Every caller is in the module: the parameter holds what they pass.
  if (const auto *callers = knownCallers(fn)) {
    llvm::SmallVector<ReceiverClass, 2> inner;
    bool ok = true;
    ReceiverStop innerStop = ReceiverStop::None;
    for (mlir::Operation *call : *callers) {
      mlir::OperandRange args =
          mlir::isa<cir::CallOp>(call)
              ? mlir::cast<cir::CallOp>(call).getArgOperands()
              : mlir::cast<cir::TryCallOp>(call).getArgOperands();
      if (index >= args.size() || !walk(args[index], depth + 1, sawBitcast,
                                        visited, inner, innerStop)) {
        ok = false;
        break;
      }
    }
    if (ok && !inner.empty()) {
      // The `this` of a constructor or destructor: the object is being made
      // or taken apart, so a call on it reaches the function of the class
      // whose constructor or destructor runs, which can be any class between
      // the call's static class and the class the callers made.
      bool partial =
          index == 0 && (fn.isCxxConstructor() || fn.isCxxDestructor());
      ClassInfoOp paramCls;
      if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(arg.getType()))
        paramCls = lookupByRecord(ptrTy.getPointee());
      for (ReceiverClass r : inner) {
        if (r.source != ReceiverSource::Final || r.cls != paramCls)
          r.interprocedural = true;
        r.phased |= partial;
        if (!llvm::is_contained(out, r))
          out.push_back(r);
      }
      return true;
    }
  }
  // A method's `this`: its class or a class derived from it, whatever phase
  // of construction the object is in.
  if (index == 0)
    if (auto marked =
            fn->getAttrOfType<mlir::FlatSymbolRefAttr>(thisClassAttrName))
      if (ClassInfoOp cls = lookup(marked)) {
        bool partial = fn.isCxxConstructor() || fn.isCxxDestructor();
        ReceiverClass r{cls, partial, ReceiverSource::This, true, false};
        if (!llvm::is_contained(out, r))
          out.push_back(r);
        return true;
      }
  // A pointer/reference parameter to a `final` or `local` (internal-linkage)
  // class reached strictly through typed C++ conversions (never a `bitcast` /
  // `reinterpret_cast`): every subclass of a local class is in this module and
  // a `final` class has none. Use `phased = true` for non-`final` local
  // parameters (and for `this` of a ctor/dtor) so concrete base overrides stay
  // virtual if the pointer is passed during base construction/destruction.
  if (!sawBitcast)
    if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(arg.getType()))
      if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
          cls && (cls.getFinal() || cls.getLocal())) {
        bool partial =
            !cls.getFinal() ||
            (index == 0 && (fn.isCxxConstructor() || fn.isCxxDestructor()));
        ReceiverClass r{cls, partial, ReceiverSource::Final, true, false};
        if (!llvm::is_contained(out, r))
          out.push_back(r);
        return true;
      }
  stop = ReceiverStop::Parameter;
  return false;
}

bool ClassHierarchy::addStorage(mlir::Type type, bool phased,
                                ReceiverSource source,
                                llvm::SmallVectorImpl<ReceiverClass> &out,
                                ReceiverStop &stop) {
  // An array's elements are complete objects of its element type; one under
  // construction may be reached through the array, as a member may.
  while (auto array = mlir::dyn_cast<cir::ArrayType>(type)) {
    type = array.getElementType();
    phased = true;
  }
  ClassInfoOp cls = lookupByRecord(type);
  if (!cls) {
    stop = ReceiverStop::NoClass;
    return false;
  }
  ReceiverClass r{cls, phased, source};
  if (!llvm::is_contained(out, r))
    out.push_back(r);
  return true;
}

/// Whether every use of `alloca` loads from it or stores to it as the address,
/// so the values loaded are values stored.
static bool isPlainPointerVariable(cir::AllocaOp alloca) {
  for (mlir::OpOperand &use : alloca->getUses()) {
    mlir::Operation *user = use.getOwner();
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (load.getIsVolatile())
        return false;
      continue;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() != alloca.getResult() || store.getIsVolatile())
        return false;
      continue;
    }
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    return false;
  }
  return true;
}

struct PureReturnTarget {
  enum class Kind { None, Param, StorageType, Global };
  Kind kind = Kind::None;
  unsigned paramIdx = 0;
  mlir::Type storageType;
  std::optional<unsigned> storageRootParam;
  mlir::FlatSymbolRefAttr globalSym;
};

/// Analyze a non-interposable, single-block, side-effect-free forwarding or
/// getter function (zero calls, zero `bitcast`, zero `cir.launder`, zero
/// branches, zero volatile/atomic ops, zero writes outside local stack slots).
/// Returns:
/// - `Param`: returns parameter `k` (optionally through `cir.base_class_addr`
///   upcasts), covering `std::as_const`, `std::addressof`, `std::to_address`,
///   `std::move`, `std::forward`, and inline `Base *` upcast helpers.
/// - `StorageType`: returns the address of a non-union member or array element
///   subobject (`&this->impl_`, `&this->arr_[i]`, optionally upcast to `Base
///   *`).
/// - `Global`: returns the address of a global object (`&g_impl`, optionally
///   upcast to `Base *`).
static PureReturnTarget
analyzePureReturnCallee(cir::FuncOp callee, mlir::SymbolTable &symbols,
                        llvm::function_ref<ClassInfoOp(mlir::Type)> lookupRec) {
  if (!callee || callee.isDeclaration() || !callee.getBody().hasOneBlock())
    return {};
  // Reject interposable/weak definitions whose body may be overridden at link
  // time (including default-visibility non-`dso_local` external definitions
  // under `-fPIC -fsemantic-interposition`).
  cir::GlobalLinkageKind linkage = callee.getLinkage();
  if (linkage != cir::GlobalLinkageKind::InternalLinkage &&
      linkage != cir::GlobalLinkageKind::PrivateLinkage &&
      linkage != cir::GlobalLinkageKind::LinkOnceODRLinkage &&
      linkage != cir::GlobalLinkageKind::ExternalLinkage)
    return {};
  if (linkage == cir::GlobalLinkageKind::ExternalLinkage &&
      !callee.getDsoLocal() &&
      callee.getGlobalVisibility() != cir::VisibilityKind::Hidden &&
      callee.getGlobalVisibility() != cir::VisibilityKind::Protected)
    return {};
  mlir::Block &block = callee.getBody().front();
  auto ret = mlir::dyn_cast<cir::ReturnOp>(block.getTerminator());
  if (!ret || ret.getNumOperands() != 1 ||
      !mlir::isa<cir::PointerType>(ret.getOperand(0).getType()))
    return {};
  // True only for the CIRGen-emitted bitcast from an anonymous constant-
  // initializer global (`cir.global @g : !rec_anon {cir.dynamic_type = ...}`)
  // to its own declared class pointer type.
  auto isAnonInitGlobalBitcast =
      [&](cir::CastOp cast) -> mlir::FlatSymbolRefAttr {
    if (cast.getKind() != cir::CastKind::bitcast)
      return {};
    mlir::FlatSymbolRefAttr sym;
    if (auto gg = cast.getSrc().getDefiningOp<cir::GetGlobalOp>())
      sym = gg.getNameAttr();
    else if (auto c = cast.getSrc().getDefiningOp<cir::ConstantOp>())
      if (auto view = mlir::dyn_cast<cir::GlobalViewAttr>(c.getValue());
          view && (!view.getIndices() || view.getIndices().empty()))
        sym = view.getSymbol();
    if (!sym)
      return {};
    auto global = symbols.lookup<cir::GlobalOp>(sym.getValue());
    if (!global)
      return {};
    auto gRec = mlir::dyn_cast<cir::RecordType>(global.getSymType());
    if (!gRec || gRec.isUnion() || lookupRec(gRec))
      return {};
    auto marked =
        global->getAttrOfType<mlir::FlatSymbolRefAttr>(dynamicTypeAttrName);
    if (!marked)
      return {};
    auto cls = symbols.lookup<ClassInfoOp>(marked.getValue());
    auto dstPtr = mlir::dyn_cast<cir::PointerType>(cast.getType());
    if (!cls || !dstPtr || lookupRec(dstPtr.getPointee()) != cls)
      return {};
    return sym;
  };
  llvm::DenseMap<mlir::Value, mlir::Value> slotVal;
  for (mlir::Operation &op : block.without_terminator()) {
    if (mlir::isa<cir::AllocaOp, cir::LifetimeStartOp, cir::LifetimeEndOp,
                  cir::BaseClassAddrOp, cir::GetMemberOp, cir::GetElementOp,
                  cir::GetGlobalOp, cir::ConstantOp>(op))
      continue;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
      if (isAnonInitGlobalBitcast(cast))
        continue;
      return {};
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (st.getIsVolatile() || st.getMemOrder())
        return {};
      auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || slot->getBlock() != &block)
        return {};
      if (!slotVal.try_emplace(slot.getResult(), st.getValue()).second)
        return {};
      continue;
    }
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return {};
      auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || slot->getBlock() != &block ||
          !slotVal.count(slot.getResult()))
        return {};
      continue;
    }
    return {};
  }
  // Verify that `base` reaches a clean root (`BlockArgument` or non-union
  // global) with zero enclosing `union` members along the entire chain.
  auto verifyStorageBase = [&](mlir::Value base,
                               std::optional<unsigned> &rootParam) -> bool {
    rootParam = std::nullopt;
    mlir::Value b = base;
    for (unsigned s = 0; s < 16 && b; ++s) {
      if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(b)) {
        if (arg.getOwner() != &block)
          return false;
        rootParam = arg.getArgNumber();
        return true;
      }
      if (auto ld = b.getDefiningOp<cir::LoadOp>()) {
        auto it = slotVal.find(ld.getAddr());
        if (it == slotVal.end())
          return false;
        b = it->second;
        continue;
      }
      if (auto bca = b.getDefiningOp<cir::BaseClassAddrOp>()) {
        b = bca.getDerivedAddr();
        continue;
      }
      if (auto gm = b.getDefiningOp<cir::GetMemberOp>()) {
        auto bp = mlir::dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto br = bp ? mlir::dyn_cast<cir::RecordType>(bp.getPointee())
                     : cir::RecordType{};
        if (!br || br.isUnion())
          return false;
        b = gm.getAddr();
        continue;
      }
      if (auto ge = b.getDefiningOp<cir::GetElementOp>()) {
        b = ge.getBase();
        continue;
      }
      if (auto gg = b.getDefiningOp<cir::GetGlobalOp>()) {
        auto global =
            symbols.lookup<cir::GlobalOp>(gg.getNameAttr().getValue());
        if (!global)
          return false;
        if (auto gr = mlir::dyn_cast<cir::RecordType>(global.getSymType());
            gr && gr.isUnion())
          return false;
        return true;
      }
      if (auto c = b.getDefiningOp<cir::ConstantOp>()) {
        if (auto view = mlir::dyn_cast<cir::GlobalViewAttr>(c.getValue());
            view && (!view.getIndices() || view.getIndices().empty())) {
          auto global =
              symbols.lookup<cir::GlobalOp>(view.getSymbol().getValue());
          if (!global)
            return false;
          if (auto gr = mlir::dyn_cast<cir::RecordType>(global.getSymType());
              gr && gr.isUnion())
            return false;
          return true;
        }
        return false;
      }
      return false;
    }
    return false;
  };
  mlir::Value cur = ret.getOperand(0);
  for (unsigned step = 0; step < 16 && cur; ++step) {
    if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(cur)) {
      if (arg.getOwner() == &block) {
        PureReturnTarget res;
        res.kind = PureReturnTarget::Kind::Param;
        res.paramIdx = arg.getArgNumber();
        return res;
      }
      return {};
    }
    if (auto ld = cur.getDefiningOp<cir::LoadOp>()) {
      auto it = slotVal.find(ld.getAddr());
      if (it == slotVal.end())
        return {};
      cur = it->second;
      continue;
    }
    if (auto bca = cur.getDefiningOp<cir::BaseClassAddrOp>()) {
      cur = bca.getDerivedAddr();
      continue;
    }
    if (auto cast = cur.getDefiningOp<cir::CastOp>()) {
      if (mlir::FlatSymbolRefAttr sym = isAnonInitGlobalBitcast(cast)) {
        PureReturnTarget res;
        res.kind = PureReturnTarget::Kind::Global;
        res.globalSym = sym;
        return res;
      }
      return {};
    }
    if (auto gm = cur.getDefiningOp<cir::GetMemberOp>()) {
      auto basePtr = mlir::dyn_cast<cir::PointerType>(gm.getAddr().getType());
      auto baseRec = basePtr
                         ? mlir::dyn_cast<cir::RecordType>(basePtr.getPointee())
                         : cir::RecordType{};
      if (!baseRec || baseRec.isUnion())
        return {};
      auto ptrTy = mlir::dyn_cast<cir::PointerType>(gm.getType());
      std::optional<unsigned> rootParam;
      if (!ptrTy || !verifyStorageBase(gm.getAddr(), rootParam))
        return {};
      PureReturnTarget res;
      res.kind = PureReturnTarget::Kind::StorageType;
      res.storageType = ptrTy.getPointee();
      res.storageRootParam = rootParam;
      return res;
    }
    if (auto ge = cur.getDefiningOp<cir::GetElementOp>()) {
      auto ptrTy = mlir::dyn_cast<cir::PointerType>(ge.getType());
      std::optional<unsigned> rootParam;
      if (!ptrTy || !verifyStorageBase(ge.getBase(), rootParam))
        return {};
      PureReturnTarget res;
      res.kind = PureReturnTarget::Kind::StorageType;
      res.storageType = ptrTy.getPointee();
      res.storageRootParam = rootParam;
      return res;
    }
    if (auto gg = cur.getDefiningOp<cir::GetGlobalOp>()) {
      PureReturnTarget res;
      res.kind = PureReturnTarget::Kind::Global;
      res.globalSym = gg.getNameAttr();
      return res;
    }
    if (auto c = cur.getDefiningOp<cir::ConstantOp>()) {
      if (auto view = mlir::dyn_cast<cir::GlobalViewAttr>(c.getValue());
          view && (!view.getIndices() || view.getIndices().empty())) {
        PureReturnTarget res;
        res.kind = PureReturnTarget::Kind::Global;
        res.globalSym = view.getSymbol();
        return res;
      }
      return {};
    }
    return {};
  }
  return {};
}

static bool isNullPtrConst(mlir::Value v) {
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return false;
  auto cp = mlir::dyn_cast<cir::ConstPtrAttr>(c.getValue());
  return cp && cp.isNullValue();
}

static bool isPureOrPlainLoad(mlir::Operation *op) {
  if (op->getNumRegions() != 0)
    return false;
  if (mlir::isMemoryEffectFree(op))
    return true;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
      ld && !ld.getIsVolatile() && !ld.getMemOrder())
    return true;
  return false;
}

static bool noWriteBetweenInBlock(mlir::Operation *from, mlir::Operation *to) {
  if (!from || !to || from->getBlock() != to->getBlock())
    return false;
  if (from == to)
    return true;
  if (!from->isBeforeInBlock(to))
    return false;
  for (mlir::Operation *op = from->getNextNode(); op && op != to;
       op = op->getNextNode())
    if (!isPureOrPlainLoad(op))
      return false;
  return true;
}

static bool noWriteBeforeInBlock(mlir::Operation *to) {
  if (!to || !to->getBlock())
    return false;
  for (mlir::Operation &op : *to->getBlock()) {
    if (&op == to)
      return true;
    if (!isPureOrPlainLoad(&op))
      return false;
  }
  return false;
}

/// Strip `bitcast` and `ptr_stride` pointer adjustments emitted by
/// `LoweringPrepare`'s `dynamic_cast` vtable fast path to recover the checked
/// source pointer `p`.
static mlir::Value stripDynCastAdjust(mlir::Value v) {
  for (unsigned i = 0; i < 4 && v; ++i) {
    if (auto c = v.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::bitcast) {
      v = c.getSrc();
      continue;
    }
    if (auto s = v.getDefiningOp<cir::PtrStrideOp>()) {
      v = s.getBase();
      continue;
    }
    break;
  }
  return v;
}

/// True when `cond` compares the vptr loaded from `ptr` against any address
/// point in `cls`'s own vtable (`cls` must be `final`), with no writes between
/// the vptr load and `guardOp`.
static bool matchesFinalVTableGuard(mlir::Value cond, mlir::Value ptr,
                                    ClassInfoOp cls, mlir::Operation *guardOp) {
  if (!cls || !cls.getFinal() || !cls.getVtableAttr())
    return false;
  auto cmp = cond.getDefiningOp<cir::CmpOp>();
  if (!cmp || cmp.getKind() != cir::CmpOpKind::eq)
    return false;
  auto checkSide = [&](mlir::Value lhs, mlir::Value rhs) {
    auto ld = lhs.getDefiningOp<cir::LoadOp>();
    auto ap = rhs.getDefiningOp<cir::VTableAddrPointOp>();
    if (!ld || !ap || ld.getIsVolatile() || ld.getMemOrder())
      return false;
    auto gv = ld.getAddr().getDefiningOp<cir::VTableGetVPtrOp>();
    if (!gv || gv.getSrc() != ptr)
      return false;
    if (ap.getNameAttr() != cls.getVtableAttr())
      return false;
    auto apAttr = ap.getAddressPointAttr();
    if (!apAttr)
      return false;
    bool apFound = false;
    for (mlir::Attribute attr : cls.getAddressPoints()) {
      auto cap = mlir::cast<VTableAddressPointAttr>(attr);
      if (cap.getVtableIndex() == apAttr.getIndex() &&
          cap.getAddressPointIndex() == apAttr.getOffset()) {
        apFound = true;
        break;
      }
    }
    return apFound && noWriteBetweenInBlock(ld, guardOp);
  };
  return checkSide(cmp.getLhs(), cmp.getRhs()) ||
         checkSide(cmp.getRhs(), cmp.getLhs());
}

/// True when `addr` passes through an enclosing `union` member, union root
/// object, `bitcast`, `cir.invariant_group`, `launder.invariant.group`, or an
/// opaque/non-passthrough call along any path in its base chain. Fails closed
/// at the recursion cap.
static bool
hasUnsafeStorageBaseImpl(mlir::Value addr, mlir::SymbolTable &symbols,
                         llvm::function_ref<ClassInfoOp(mlir::Type)> lookupRec,
                         llvm::SmallPtrSetImpl<mlir::Value> &visited,
                         unsigned depth) {
  if (!addr)
    return false;
  if (depth >= 16)
    return true;
  if (!visited.insert(addr).second)
    return false;
  if (mlir::isa<mlir::BlockArgument>(addr))
    return false;
  mlir::Operation *def = addr.getDefiningOp();
  if (!def)
    return false;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
      if (!isPlainPointerVariable(slot))
        return true;
      bool sawStore = false;
      for (mlir::Operation *u : slot->getUsers()) {
        if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
          sawStore = true;
          if (hasUnsafeStorageBaseImpl(st.getValue(), symbols, lookupRec,
                                       visited, depth + 1))
            return true;
        }
      }
      return !sawStore;
    }
    return hasUnsafeStorageBaseImpl(ld.getAddr(), symbols, lookupRec, visited,
                                    depth + 1);
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
    if (cast.getKind() == cir::CastKind::bitcast)
      return true;
    if (cast.getKind() == cir::CastKind::array_to_ptrdecay)
      return hasUnsafeStorageBaseImpl(cast.getSrc(), symbols, lookupRec,
                                      visited, depth + 1);
    return true;
  }
  if (mlir::isa<cir::InvariantGroupOp>(def))
    return true;
  if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(def)) {
    llvm::StringRef n = intr.getIntrinsicName();
    if (n == "launder.invariant.group" || n == "llvm.launder.invariant.group")
      return true;
    return true;
  }
  if (auto sel = mlir::dyn_cast<cir::SelectOp>(def)) {
    return hasUnsafeStorageBaseImpl(sel.getTrueValue(), symbols, lookupRec,
                                    visited, depth + 1) ||
           hasUnsafeStorageBaseImpl(sel.getFalseValue(), symbols, lookupRec,
                                    visited, depth + 1);
  }
  if (auto tern = mlir::dyn_cast<cir::TernaryOp>(def)) {
    unsigned idx = mlir::cast<mlir::OpResult>(addr).getResultNumber();
    for (mlir::Region *reg : {&tern.getTrueRegion(), &tern.getFalseRegion()}) {
      if (reg->empty())
        return true;
      for (mlir::Block &b : *reg) {
        auto y = mlir::dyn_cast<cir::YieldOp>(b.getTerminator());
        if (!y || idx >= y->getNumOperands())
          continue;
        if (hasUnsafeStorageBaseImpl(y->getOperand(idx), symbols, lookupRec,
                                     visited, depth + 1))
          return true;
      }
    }
    return false;
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    if (call.isIndirect() || call.getException() || !call.getCleanup().empty())
      return true;
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    if (!callee)
      return true;
    PureReturnTarget t = analyzePureReturnCallee(callee, symbols, lookupRec);
    if (t.kind == PureReturnTarget::Kind::Param &&
        t.paramIdx < call.getArgOperands().size())
      return hasUnsafeStorageBaseImpl(call.getArgOperands()[t.paramIdx],
                                      symbols, lookupRec, visited, depth + 1);
    return true;
  }
  if (mlir::isa<cir::TryCallOp>(def))
    return true;
  if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(def)) {
    auto bp = mlir::dyn_cast<cir::PointerType>(gm.getAddr().getType());
    auto br = bp ? mlir::dyn_cast<cir::RecordType>(bp.getPointee())
                 : cir::RecordType{};
    if (!br || br.isUnion())
      return true;
    return hasUnsafeStorageBaseImpl(gm.getAddr(), symbols, lookupRec, visited,
                                    depth + 1);
  }
  if (auto ge = mlir::dyn_cast<cir::GetElementOp>(def))
    return hasUnsafeStorageBaseImpl(ge.getBase(), symbols, lookupRec, visited,
                                    depth + 1);
  if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(def))
    return hasUnsafeStorageBaseImpl(ps.getBase(), symbols, lookupRec, visited,
                                    depth + 1);
  if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(def))
    return hasUnsafeStorageBaseImpl(bca.getDerivedAddr(), symbols, lookupRec,
                                    visited, depth + 1);
  if (auto dca = mlir::dyn_cast<cir::DerivedClassAddrOp>(def))
    return hasUnsafeStorageBaseImpl(dca.getBaseAddr(), symbols, lookupRec,
                                    visited, depth + 1);
  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(def)) {
    auto rec = mlir::dyn_cast<cir::RecordType>(alloca.getAllocaType());
    return rec && rec.isUnion();
  }
  if (auto gg = mlir::dyn_cast<cir::GetGlobalOp>(def)) {
    if (auto g = symbols.lookup<cir::GlobalOp>(gg.getNameAttr().getValue()))
      if (auto rec = mlir::dyn_cast<cir::RecordType>(g.getSymType());
          rec && rec.isUnion())
        return true;
    return false;
  }
  if (auto c = mlir::dyn_cast<cir::ConstantOp>(def)) {
    if (auto view = mlir::dyn_cast<cir::GlobalViewAttr>(c.getValue()))
      if (auto g = symbols.lookup<cir::GlobalOp>(view.getSymbol().getValue()))
        if (auto rec = mlir::dyn_cast<cir::RecordType>(g.getSymType());
            rec && rec.isUnion())
          return true;
    return false;
  }
  return false;
}

static bool
hasUnsafeStorageBase(mlir::Value addr, mlir::SymbolTable &symbols,
                     llvm::function_ref<ClassInfoOp(mlir::Type)> lookupRec) {
  llvm::SmallPtrSet<mlir::Value, 8> visited;
  return hasUnsafeStorageBaseImpl(addr, symbols, lookupRec, visited, 0);
}

static bool isNonInterposableFunc(cir::FuncOp callee) {
  if (!callee || callee.isDeclaration() || callee.getFunctionType().isVarArg())
    return false;
  cir::GlobalLinkageKind linkage = callee.getLinkage();
  if (linkage != cir::GlobalLinkageKind::InternalLinkage &&
      linkage != cir::GlobalLinkageKind::PrivateLinkage &&
      linkage != cir::GlobalLinkageKind::LinkOnceODRLinkage &&
      linkage != cir::GlobalLinkageKind::ExternalLinkage)
    return false;
  if (linkage == cir::GlobalLinkageKind::ExternalLinkage &&
      !callee.getDsoLocal() &&
      callee.getGlobalVisibility() != cir::VisibilityKind::Hidden &&
      callee.getGlobalVisibility() != cir::VisibilityKind::Protected)
    return false;
  return true;
}

/// Unwrap nested complete non-union single-field structs (e.g.
/// `std::unique_ptr<T, std::default_delete<T>>` on `libstdc++` and `libc++`,
/// `gsl::not_null<T *>`, or single-pointer holders) down to the sole stored
/// pointer type. Returns null for unions, multi-field structs, or incomplete
/// records.
static cir::PointerType singlePointerFieldType(mlir::Type ty,
                                               unsigned depth = 0) {
  if (depth > 8)
    return {};
  if (auto ptr = mlir::dyn_cast<cir::PointerType>(ty))
    return ptr;
  auto rec = mlir::dyn_cast<cir::RecordType>(ty);
  if (!rec || rec.isUnion() || rec.isIncomplete() || rec.getNumElements() != 1)
    return {};
  return singlePointerFieldType(rec.getMembers()[0], depth + 1);
}

static bool isEmptyRecordType(mlir::Type ty) {
  auto rec = mlir::dyn_cast<cir::RecordType>(ty);
  if (!rec || rec.isUnion() || rec.isIncomplete())
    return false;
  if (rec.getNumElements() == 0)
    return true;
  if (rec.getPadded() && rec.getNumElements() == 1) {
    auto i = mlir::dyn_cast<cir::IntType>(rec.getMembers()[0]);
    return i && i.getWidth() == 8;
  }
  return false;
}

static bool isEmptyYieldRegion(mlir::Region &r) {
  if (r.empty())
    return true;
  if (!r.hasOneBlock())
    return false;
  mlir::Block &b = r.front();
  return std::next(b.begin()) == b.end() && mlir::isa<cir::YieldOp>(b.front());
}

static bool isTerminateOrResumeTry(cir::TryOp tryOp) {
  if (!tryOp || !tryOp.getSynthetic() || !tryOp.getTryRegion().hasOneBlock())
    return false;
  for (mlir::Region &h : tryOp.getHandlerRegions()) {
    if (h.empty() || !h.hasOneBlock())
      return false;
    for (mlir::Operation &op : h.front()) {
      if (mlir::isa<cir::CatchParamOp, cir::UnreachableOp, cir::ResumeOp,
                    cir::YieldOp>(op))
        continue;
      if (auto c = mlir::dyn_cast<cir::CallOp>(op);
          c && !c.isIndirect() &&
          c.getCalleeAttr().getValue() == "_ZSt9terminatev")
        continue;
      return false;
    }
  }
  return true;
}

static bool isCtorLikeReturn(cir::FuncOp callee, cir::PointerType arg0Ptr) {
  mlir::Type retTy = callee.getFunctionType().getReturnType();
  if (mlir::isa<cir::VoidType>(retTy))
    return true;
  // 32-bit ARM EABI C++ constructors return `this` (`arg0`).
  return retTy == arg0Ptr && mlir::isa_and_nonnull<cir::CXXCtorAttr>(
                                 callee.getCxxSpecialMemberAttr());
}

static bool isNoopEmptyCtor(cir::FuncOp callee, mlir::SymbolTable &symbols,
                            unsigned depth = 0) {
  if (depth > 12 || !isNonInterposableFunc(callee) ||
      callee.getNumArguments() < 1 || callee.getNumArguments() > 2 ||
      !callee.getBody().hasOneBlock())
    return false;
  auto thisPtr = mlir::dyn_cast<cir::PointerType>(callee.getArgumentTypes()[0]);
  if (!thisPtr || !isEmptyRecordType(thisPtr.getPointee()) ||
      !isCtorLikeReturn(callee, thisPtr))
    return false;
  mlir::Block &entry = callee.getBody().front();
  if (!mlir::isa<cir::ReturnOp>(entry.getTerminator()))
    return false;
  llvm::SmallPtrSet<mlir::Operation *, 8> locals;
  std::function<bool(mlir::Block &)> checkBlock = [&](mlir::Block &b) -> bool {
    for (mlir::Operation &op : b.without_terminator()) {
      if (auto a = mlir::dyn_cast<cir::AllocaOp>(op)) {
        locals.insert(&op);
        continue;
      }
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp,
                    cir::BaseClassAddrOp, cir::GetMemberOp, cir::ConstantOp>(
              op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!slot || !locals.contains(slot))
          return false;
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
        auto sp = mlir::dyn_cast<cir::PointerType>(cast.getSrc().getType());
        auto dp = mlir::dyn_cast<cir::PointerType>(cast.getType());
        if (cast.getKind() == cir::CastKind::bitcast && sp && dp &&
            isEmptyRecordType(dp.getPointee()) &&
            (isEmptyRecordType(sp.getPointee()) ||
             singlePointerFieldType(sp.getPointee())))
          continue;
        return false;
      }
      if (auto sc = mlir::dyn_cast<cir::ScopeOp>(op)) {
        if (!sc.getScopeRegion().hasOneBlock() ||
            !checkBlock(sc.getScopeRegion().front()))
          return false;
        continue;
      }
      if (auto tr = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isTerminateOrResumeTry(tr) ||
            !checkBlock(tr.getTryRegion().front()))
          return false;
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        if (call.isIndirect() || !isEmptyYieldRegion(call.getCleanup()))
          return false;
        auto sub = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (sub && sub != callee && isNoopEmptyCtor(sub, symbols, depth + 1))
          continue;
        return false;
      }
      return false;
    }
    return true;
  };
  return checkBlock(entry);
}

static bool isPureEmptyGetter(cir::FuncOp callee, mlir::SymbolTable &symbols,
                              unsigned depth = 0) {
  if (depth > 12 || !isNonInterposableFunc(callee) ||
      callee.getNumArguments() != 1 || !callee.getBody().hasOneBlock())
    return false;
  auto retPtr = mlir::dyn_cast<cir::PointerType>(
      callee.getFunctionType().getReturnType());
  if (!retPtr || !isEmptyRecordType(retPtr.getPointee()))
    return false;
  mlir::Block &entry = callee.getBody().front();
  if (!mlir::isa<cir::ReturnOp>(entry.getTerminator()))
    return false;
  llvm::SmallPtrSet<mlir::Operation *, 8> locals;
  std::function<bool(mlir::Block &)> checkBlock = [&](mlir::Block &b) -> bool {
    for (mlir::Operation &op : b.without_terminator()) {
      if (mlir::isa<cir::AllocaOp>(op)) {
        locals.insert(&op);
        continue;
      }
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp,
                    cir::BaseClassAddrOp, cir::GetMemberOp, cir::ConstantOp>(
              op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!slot || !locals.contains(slot))
          return false;
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
        auto sp = mlir::dyn_cast<cir::PointerType>(cast.getSrc().getType());
        auto dp = mlir::dyn_cast<cir::PointerType>(cast.getType());
        if (cast.getKind() == cir::CastKind::bitcast && sp && dp &&
            isEmptyRecordType(dp.getPointee()) &&
            (isEmptyRecordType(sp.getPointee()) ||
             singlePointerFieldType(sp.getPointee())))
          continue;
        return false;
      }
      if (auto tr = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isTerminateOrResumeTry(tr) ||
            !checkBlock(tr.getTryRegion().front()))
          return false;
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        if (call.isIndirect() || !isEmptyYieldRegion(call.getCleanup()))
          return false;
        auto sub = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (sub && sub != callee && isPureEmptyGetter(sub, symbols, depth + 1))
          continue;
        return false;
      }
      return false;
    }
    return true;
  };
  return checkBlock(entry);
}

/// Mechanically verifies that `callee` reads (and when `allowNullOut`,
/// optionally nulls out like `unique_ptr::release`) the sole pointer field of
/// its single-pointer wrapper argument `arg0`. When `returnsSlotPtr` is true,
/// `callee` returns the address of that pointer field (`ptr<ptr<T>>`, e.g.
/// `std::get<0>()` or `__compressed_pair::first()`); otherwise it returns the
/// loaded `ptr<T>` (`operator->()`, `get()`, `operator*()`, `release()`).
static bool isPureWrapperPtrGetter(cir::FuncOp callee,
                                   mlir::SymbolTable &symbols,
                                   bool returnsSlotPtr, bool allowNullOut,
                                   unsigned depth = 0) {
  if (depth > 12 || !isNonInterposableFunc(callee) ||
      callee.getNumArguments() != 1 || !callee.getBody().hasOneBlock())
    return false;
  auto argPtr = mlir::dyn_cast<cir::PointerType>(callee.getArgumentTypes()[0]);
  if (!argPtr)
    return false;
  cir::PointerType elemPtrTy = singlePointerFieldType(argPtr.getPointee());
  if (!elemPtrTy)
    return false;
  mlir::Type retTy = callee.getFunctionType().getReturnType();
  if (returnsSlotPtr) {
    auto rp = mlir::dyn_cast<cir::PointerType>(retTy);
    if (!rp || rp.getPointee() != elemPtrTy)
      return false;
  } else {
    if (retTy != elemPtrTy)
      return false;
  }

  mlir::Block &entry = callee.getBody().front();
  auto ret = mlir::dyn_cast<cir::ReturnOp>(entry.getTerminator());
  if (!ret || ret->getNumOperands() != 1)
    return false;

  enum class Orig { None, ArgObj, ArgSlotPtr, ArgElemPtr, NullPtr };
  llvm::DenseMap<mlir::Value, Orig> valOrig;
  llvm::DenseMap<mlir::Operation *, Orig> localOrig;
  llvm::SmallPtrSet<mlir::Operation *, 8> locals;
  valOrig[entry.getArgument(0)] = Orig::ArgObj;
  bool nulledOut = false;

  std::function<bool(mlir::Block &)> checkBlock = [&](mlir::Block &b) -> bool {
    for (mlir::Operation &op : b.without_terminator()) {
      if (mlir::isa<cir::AllocaOp>(op)) {
        locals.insert(&op);
        continue;
      }
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        continue;
      if (auto c = mlir::dyn_cast<cir::ConstantOp>(op)) {
        if (auto cp = mlir::dyn_cast<cir::ConstPtrAttr>(c.getValue());
            cp && cp.isNullValue())
          valOrig[c.getResult()] = Orig::NullPtr;
        continue;
      }
      if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(op)) {
        auto bp = mlir::dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto br = bp ? mlir::dyn_cast<cir::RecordType>(bp.getPointee())
                     : cir::RecordType{};
        if (!br || br.isUnion())
          return false;
        if (valOrig.lookup(gm.getAddr()) == Orig::ArgObj) {
          auto rp = mlir::dyn_cast<cir::PointerType>(gm.getType());
          if (rp && rp.getPointee() == elemPtrTy)
            valOrig[gm.getResult()] = Orig::ArgSlotPtr;
          else if (rp && singlePointerFieldType(rp.getPointee()) == elemPtrTy)
            valOrig[gm.getResult()] = Orig::ArgObj;
        }
        continue;
      }
      if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(op)) {
        if (valOrig.lookup(bca.getDerivedAddr()) == Orig::ArgObj) {
          auto rp = mlir::dyn_cast<cir::PointerType>(bca.getType());
          if (rp && singlePointerFieldType(rp.getPointee()) == elemPtrTy)
            valOrig[bca.getResult()] = Orig::ArgObj;
        }
        continue;
      }
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && locals.contains(slot)) {
          valOrig[ld.getResult()] = localOrig.lookup(slot);
          continue;
        }
        if (valOrig.lookup(ld.getAddr()) == Orig::ArgSlotPtr && !nulledOut) {
          valOrig[ld.getResult()] = Orig::ArgElemPtr;
          continue;
        }
        return false;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        if (auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && locals.contains(slot)) {
          localOrig[slot] = valOrig.lookup(st.getValue());
          continue;
        }
        if (allowNullOut && !returnsSlotPtr &&
            valOrig.lookup(st.getAddr()) == Orig::ArgSlotPtr &&
            valOrig.lookup(st.getValue()) == Orig::NullPtr) {
          nulledOut = true;
          continue;
        }
        return false;
      }
      if (auto sc = mlir::dyn_cast<cir::ScopeOp>(op)) {
        if (!sc.getScopeRegion().hasOneBlock() ||
            !checkBlock(sc.getScopeRegion().front()))
          return false;
        continue;
      }
      if (auto tr = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isTerminateOrResumeTry(tr) ||
            !checkBlock(tr.getTryRegion().front()))
          return false;
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        if (call.isIndirect() || !isEmptyYieldRegion(call.getCleanup()) ||
            call.getNumResults() != 1 || call.getArgOperands().size() != 1)
          return false;
        auto sub = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (!sub || sub == callee)
          return false;
        if (valOrig.lookup(call.getArgOperands()[0]) != Orig::ArgObj)
          return false;
        if (isPureWrapperPtrGetter(sub, symbols, /*returnsSlotPtr=*/true,
                                   /*allowNullOut=*/false, depth + 1)) {
          valOrig[call.getResult()] = Orig::ArgSlotPtr;
          continue;
        }
        if (!returnsSlotPtr && !nulledOut &&
            isPureWrapperPtrGetter(sub, symbols, /*returnsSlotPtr=*/false,
                                   allowNullOut, depth + 1)) {
          valOrig[call.getResult()] = Orig::ArgElemPtr;
          if (allowNullOut)
            nulledOut = true;
          continue;
        }
        return false;
      }
      return false;
    }
    return true;
  };
  if (!checkBlock(entry))
    return false;
  Orig got = valOrig.lookup(ret.getOperand(0));
  return returnsSlotPtr ? (got == Orig::ArgSlotPtr) : (got == Orig::ArgElemPtr);
}

/// Mechanically verifies that `callee` is a read-only boolean query on a
/// single-pointer wrapper (such as `std::unique_ptr::operator bool()`): reads
/// only `arg0`'s sole pointer field (and/or calls verified pure getters),
/// writes only local stack slots, and returns `!cir.bool`.
static bool isPureWrapperBoolQuery(cir::FuncOp callee,
                                   mlir::SymbolTable &symbols,
                                   unsigned wrapperArgIdx = 0,
                                   unsigned depth = 0) {
  if (depth > 6 || !isNonInterposableFunc(callee) ||
      callee.getNumArguments() < 1 || callee.getNumArguments() > 2 ||
      wrapperArgIdx >= callee.getNumArguments() ||
      !mlir::isa<cir::BoolType>(callee.getFunctionType().getReturnType()) ||
      !callee.getBody().hasOneBlock())
    return false;
  auto argPtr = mlir::dyn_cast<cir::PointerType>(
      callee.getArgumentTypes()[wrapperArgIdx]);
  if (!argPtr)
    return false;
  cir::PointerType elemPtrTy = singlePointerFieldType(argPtr.getPointee());
  if (!elemPtrTy)
    return false;
  mlir::Block &entry = callee.getBody().front();
  auto ret = mlir::dyn_cast<cir::ReturnOp>(entry.getTerminator());
  if (!ret || ret->getNumOperands() != 1)
    return false;

  enum class Orig { None, ArgObj, ArgSlotPtr, ArgElemPtr };
  llvm::DenseMap<mlir::Value, Orig> valOrig;
  llvm::DenseMap<mlir::Operation *, Orig> localOrig;
  llvm::SmallPtrSet<mlir::Operation *, 8> locals;
  valOrig[entry.getArgument(wrapperArgIdx)] = Orig::ArgObj;

  std::function<bool(mlir::Block &)> checkBlock = [&](mlir::Block &b) -> bool {
    for (mlir::Operation &op : b.without_terminator()) {
      if (mlir::isa<cir::AllocaOp>(op)) {
        locals.insert(&op);
        continue;
      }
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::ConstantOp,
                    cir::CmpOp, cir::SelectOp>(op))
        continue;
      if (auto u = mlir::dyn_cast<cir::UnaryOp>(op);
          u && u.getKind() == cir::UnaryOpKind::Not)
        continue;
      if (auto c = mlir::dyn_cast<cir::CastOp>(op);
          c && c.getKind() == cir::CastKind::ptr_to_bool)
        continue;
      if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(op)) {
        auto bp = mlir::dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto br = bp ? mlir::dyn_cast<cir::RecordType>(bp.getPointee())
                     : cir::RecordType{};
        if (!br || br.isUnion())
          return false;
        if (valOrig.lookup(gm.getAddr()) == Orig::ArgObj) {
          auto rp = mlir::dyn_cast<cir::PointerType>(gm.getType());
          if (rp && rp.getPointee() == elemPtrTy)
            valOrig[gm.getResult()] = Orig::ArgSlotPtr;
          else if (rp && singlePointerFieldType(rp.getPointee()) == elemPtrTy)
            valOrig[gm.getResult()] = Orig::ArgObj;
        }
        continue;
      }
      if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(op)) {
        if (valOrig.lookup(bca.getDerivedAddr()) == Orig::ArgObj) {
          auto rp = mlir::dyn_cast<cir::PointerType>(bca.getType());
          if (rp && singlePointerFieldType(rp.getPointee()) == elemPtrTy)
            valOrig[bca.getResult()] = Orig::ArgObj;
        }
        continue;
      }
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && locals.contains(slot)) {
          valOrig[ld.getResult()] = localOrig.lookup(slot);
          continue;
        }
        if (valOrig.lookup(ld.getAddr()) == Orig::ArgSlotPtr) {
          valOrig[ld.getResult()] = Orig::ArgElemPtr;
          continue;
        }
        return false;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!slot || !locals.contains(slot))
          return false;
        localOrig[slot] = valOrig.lookup(st.getValue());
        continue;
      }
      if (auto sc = mlir::dyn_cast<cir::ScopeOp>(op)) {
        if (!sc.getScopeRegion().hasOneBlock() ||
            !checkBlock(sc.getScopeRegion().front()))
          return false;
        continue;
      }
      if (auto tr = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isTerminateOrResumeTry(tr) ||
            !checkBlock(tr.getTryRegion().front()))
          return false;
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        if (call.isIndirect() || !isEmptyYieldRegion(call.getCleanup()) ||
            call.getNumResults() != 1 || call.getArgOperands().size() < 1 ||
            call.getArgOperands().size() > 2)
          return false;
        unsigned matchedIdx = 0;
        unsigned matches = 0;
        for (unsigned i = 0; i < call.getArgOperands().size(); ++i) {
          if (valOrig.lookup(call.getArgOperands()[i]) == Orig::ArgObj) {
            matchedIdx = i;
            ++matches;
          }
        }
        if (matches != 1)
          return false;
        auto sub = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (!sub || sub == callee)
          return false;
        if (call.getArgOperands().size() == 1 &&
            isPureWrapperPtrGetter(sub, symbols, /*returnsSlotPtr=*/true,
                                   /*allowNullOut=*/false)) {
          valOrig[call.getResult()] = Orig::ArgSlotPtr;
          continue;
        }
        if (call.getArgOperands().size() == 1 &&
            isPureWrapperPtrGetter(sub, symbols, /*returnsSlotPtr=*/false,
                                   /*allowNullOut=*/false)) {
          valOrig[call.getResult()] = Orig::ArgElemPtr;
          continue;
        }
        if (isPureWrapperBoolQuery(sub, symbols, matchedIdx, depth + 1))
          continue;
        return false;
      }
      return false;
    }
    return true;
  };
  return checkBlock(entry);
}

enum class WrapperInitKind {
  None,
  InitNull,
  RawParam,
  RawParamPtr,
  MoveFromWrapper
};

/// Mechanically verifies that a constructor/helper `callee` initializes the
/// sole pointer field of `arg0` either to null (`InitNull`), from raw pointer
/// `arg1` (`RawParam`), from pointer-to-raw-pointer `arg1` (`RawParamPtr`), or
/// by moving/reading the sole pointer field of wrapper `arg1`
/// (`MoveFromWrapper`).
static WrapperInitKind analyzeWrapperInitCallee(cir::FuncOp callee,
                                                mlir::SymbolTable &symbols,
                                                unsigned depth = 0) {
  if (depth > 12 || !isNonInterposableFunc(callee) ||
      callee.getNumArguments() < 1 || callee.getNumArguments() > 3 ||
      !callee.getBody().hasOneBlock())
    return WrapperInitKind::None;
  auto arg0Ptr = mlir::dyn_cast<cir::PointerType>(callee.getArgumentTypes()[0]);
  if (!arg0Ptr || !isCtorLikeReturn(callee, arg0Ptr))
    return WrapperInitKind::None;
  cir::PointerType dstElemPtrTy = singlePointerFieldType(arg0Ptr.getPointee());
  if (!dstElemPtrTy)
    return WrapperInitKind::None;

  WrapperInitKind expected = WrapperInitKind::None;
  cir::PointerType srcElemPtrTy;
  if (callee.getNumArguments() == 1) {
    expected = WrapperInitKind::InitNull;
  } else {
    mlir::Type a1Ty = callee.getArgumentTypes()[1];
    if (callee.getNumArguments() == 3) {
      mlir::Type a2Ty = callee.getArgumentTypes()[2];
      auto a2Ptr = mlir::dyn_cast<cir::PointerType>(a2Ty);
      if (!isEmptyRecordType(a2Ty) &&
          !(a2Ptr && isEmptyRecordType(a2Ptr.getPointee())))
        return WrapperInitKind::None;
    }
    if (auto a1Ptr = mlir::dyn_cast<cir::PointerType>(a1Ty)) {
      if (a1Ptr == dstElemPtrTy) {
        expected = WrapperInitKind::RawParam;
      } else if (auto innerPtr =
                     mlir::dyn_cast<cir::PointerType>(a1Ptr.getPointee())) {
        if (innerPtr == dstElemPtrTy ||
            mlir::isa<cir::RecordType>(innerPtr.getPointee())) {
          expected = WrapperInitKind::RawParamPtr;
          srcElemPtrTy = innerPtr;
        }
      } else if (cir::PointerType srcField =
                     singlePointerFieldType(a1Ptr.getPointee())) {
        expected = WrapperInitKind::MoveFromWrapper;
        srcElemPtrTy = srcField;
      }
    }
  }
  if (expected == WrapperInitKind::None)
    return WrapperInitKind::None;

  mlir::Block &entry = callee.getBody().front();
  if (!mlir::isa<cir::ReturnOp>(entry.getTerminator()))
    return WrapperInitKind::None;

  enum class Orig {
    None,
    DstObj,
    DstSlotPtr,
    SrcPtrVal,
    SrcPtrAddr,
    SrcWrapperObj,
    NullPtr,
    EmptyObj
  };
  llvm::DenseMap<mlir::Value, Orig> valOrig;
  llvm::DenseMap<mlir::Operation *, Orig> localOrig;
  llvm::SmallPtrSet<mlir::Operation *, 8> locals;
  valOrig[entry.getArgument(0)] = Orig::DstObj;
  if (expected == WrapperInitKind::RawParam)
    valOrig[entry.getArgument(1)] = Orig::SrcPtrVal;
  else if (expected == WrapperInitKind::RawParamPtr)
    valOrig[entry.getArgument(1)] = Orig::SrcPtrAddr;
  else if (expected == WrapperInitKind::MoveFromWrapper)
    valOrig[entry.getArgument(1)] = Orig::SrcWrapperObj;
  if (callee.getNumArguments() == 3)
    valOrig[entry.getArgument(2)] = Orig::EmptyObj;

  // Track the final state written to `DstSlotPtr`.
  enum class WriteState { Unwritten, WrittenNull, WrittenSrc };
  WriteState written = WriteState::Unwritten;

  std::function<bool(mlir::Block &)> checkBlock = [&](mlir::Block &b) -> bool {
    for (mlir::Operation &op : b.without_terminator()) {
      if (auto a = mlir::dyn_cast<cir::AllocaOp>(op)) {
        locals.insert(&op);
        if (isEmptyRecordType(a.getAllocaType()))
          valOrig[a.getResult()] = Orig::EmptyObj;
        continue;
      }
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        continue;
      if (auto c = mlir::dyn_cast<cir::ConstantOp>(op)) {
        if (auto cp = mlir::dyn_cast<cir::ConstPtrAttr>(c.getValue());
            cp && cp.isNullValue())
          valOrig[c.getResult()] = Orig::NullPtr;
        continue;
      }
      if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(op)) {
        auto bp = mlir::dyn_cast<cir::PointerType>(gm.getAddr().getType());
        auto br = bp ? mlir::dyn_cast<cir::RecordType>(bp.getPointee())
                     : cir::RecordType{};
        if (!br || br.isUnion())
          return false;
        Orig bo = valOrig.lookup(gm.getAddr());
        auto rp = mlir::dyn_cast<cir::PointerType>(gm.getType());
        if (bo == Orig::DstObj && rp) {
          if (rp.getPointee() == dstElemPtrTy)
            valOrig[gm.getResult()] = Orig::DstSlotPtr;
          else if (singlePointerFieldType(rp.getPointee()) == dstElemPtrTy)
            valOrig[gm.getResult()] = Orig::DstObj;
          else if (isEmptyRecordType(rp.getPointee()))
            valOrig[gm.getResult()] = Orig::EmptyObj;
        }
        continue;
      }
      if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(op)) {
        Orig so = valOrig.lookup(bca.getDerivedAddr());
        auto rp = mlir::dyn_cast<cir::PointerType>(bca.getType());
        if (!rp)
          return false;
        if (so == Orig::DstObj) {
          if (singlePointerFieldType(rp.getPointee()) == dstElemPtrTy)
            valOrig[bca.getResult()] = Orig::DstObj;
          else if (isEmptyRecordType(rp.getPointee()))
            valOrig[bca.getResult()] = Orig::EmptyObj;
        } else if (so == Orig::SrcPtrVal && rp == dstElemPtrTy) {
          valOrig[bca.getResult()] = Orig::SrcPtrVal;
        }
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
        auto sp = mlir::dyn_cast<cir::PointerType>(cast.getSrc().getType());
        auto dp = mlir::dyn_cast<cir::PointerType>(cast.getType());
        Orig so = valOrig.lookup(cast.getSrc());
        if (cast.getKind() == cir::CastKind::bitcast && sp && dp &&
            isEmptyRecordType(dp.getPointee()) &&
            (isEmptyRecordType(sp.getPointee()) || so == Orig::DstObj ||
             so == Orig::SrcWrapperObj)) {
          valOrig[cast.getResult()] = Orig::EmptyObj;
          continue;
        }
        return false;
      }
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && locals.contains(slot)) {
          valOrig[ld.getResult()] = localOrig.lookup(slot);
          continue;
        }
        if (valOrig.lookup(ld.getAddr()) == Orig::SrcPtrAddr) {
          valOrig[ld.getResult()] = Orig::SrcPtrVal;
          continue;
        }
        if (valOrig.lookup(ld.getAddr()) == Orig::EmptyObj) {
          valOrig[ld.getResult()] = Orig::EmptyObj;
          continue;
        }
        return false;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        if (auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
            slot && locals.contains(slot)) {
          localOrig[slot] = valOrig.lookup(st.getValue());
          if (localOrig[slot] == Orig::SrcPtrVal)
            valOrig[slot.getResult()] = Orig::SrcPtrAddr;
          else if (!isEmptyRecordType(slot.getAllocaType()))
            valOrig[slot.getResult()] = Orig::None;
          continue;
        }
        if (valOrig.lookup(st.getAddr()) == Orig::DstSlotPtr) {
          Orig vo = valOrig.lookup(st.getValue());
          if (vo == Orig::SrcPtrVal) {
            written = WriteState::WrittenSrc;
            continue;
          }
          if (vo == Orig::NullPtr) {
            written = WriteState::WrittenNull;
            continue;
          }
        }
        return false;
      }
      if (auto sc = mlir::dyn_cast<cir::ScopeOp>(op)) {
        if (!sc.getScopeRegion().hasOneBlock() ||
            !checkBlock(sc.getScopeRegion().front()))
          return false;
        continue;
      }
      if (auto tr = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isTerminateOrResumeTry(tr) ||
            !checkBlock(tr.getTryRegion().front()))
          return false;
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        if (call.isIndirect() || !isEmptyYieldRegion(call.getCleanup()))
          return false;
        auto sub = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (!sub || sub == callee)
          return false;
        auto args = call.getArgOperands();
        if (args.empty())
          return false;
        // Pure empty-struct constructors and empty deleter getters.
        if (call.getNumResults() <= 1 &&
            isNoopEmptyCtor(sub, symbols, depth + 1))
          continue;
        if (call.getNumResults() == 1 &&
            isPureEmptyGetter(sub, symbols, depth + 1)) {
          valOrig[call.getResult()] = Orig::EmptyObj;
          continue;
        }
        // Pure 1-arg identity passthrough (`std::forward`, `std::move`).
        if (call.getNumResults() == 1 && args.size() == 1) {
          auto subRet = analyzePureReturnCallee(
              sub, symbols, [](mlir::Type) { return ClassInfoOp{}; });
          if (subRet.kind == PureReturnTarget::Kind::Param &&
              subRet.paramIdx == 0) {
            valOrig[call.getResult()] = valOrig.lookup(args[0]);
            continue;
          }
        }
        // Slot pointer getter on `DstObj` (e.g. `_M_ptr()`).
        if (call.getNumResults() == 1 && args.size() == 1 &&
            valOrig.lookup(args[0]) == Orig::DstObj &&
            isPureWrapperPtrGetter(sub, symbols, /*returnsSlotPtr=*/true,
                                   /*allowNullOut=*/false, depth + 1)) {
          valOrig[call.getResult()] = Orig::DstSlotPtr;
          continue;
        }
        // Pointer reader/releaser on `SrcWrapperObj` (e.g. `u.release()`).
        if (call.getNumResults() == 1 && args.size() == 1 &&
            valOrig.lookup(args[0]) == Orig::SrcWrapperObj &&
            isPureWrapperPtrGetter(sub, symbols, /*returnsSlotPtr=*/false,
                                   /*allowNullOut=*/true, depth + 1)) {
          valOrig[call.getResult()] = Orig::SrcPtrVal;
          continue;
        }
        // Recursive sub-constructor on `DstObj` (void on Itanium, `this` on
        // ARM32).
        if (call.getNumResults() <= 1 &&
            valOrig.lookup(args[0]) == Orig::DstObj) {
          WrapperInitKind sk =
              analyzeWrapperInitCallee(sub, symbols, depth + 1);
          if (sk == WrapperInitKind::InitNull && args.size() == 1) {
            written = WriteState::WrittenNull;
            continue;
          }
          if (sk == WrapperInitKind::RawParam && args.size() >= 2 &&
              valOrig.lookup(args[1]) == Orig::SrcPtrVal) {
            written = WriteState::WrittenSrc;
            continue;
          }
          if (sk == WrapperInitKind::RawParamPtr && args.size() >= 2 &&
              valOrig.lookup(args[1]) == Orig::SrcPtrAddr) {
            written = WriteState::WrittenSrc;
            continue;
          }
          if (sk == WrapperInitKind::MoveFromWrapper && args.size() >= 2 &&
              valOrig.lookup(args[1]) == Orig::SrcWrapperObj) {
            written = WriteState::WrittenSrc;
            continue;
          }
        }
        return false;
      }
      return false;
    }
    return true;
  };
  if (!checkBlock(entry))
    return WrapperInitKind::None;
  if (expected == WrapperInitKind::InitNull)
    return written == WriteState::WrittenNull ? WrapperInitKind::InitNull
                                              : WrapperInitKind::None;
  return written == WriteState::WrittenSrc ? expected : WrapperInitKind::None;
}

/// Mechanically verifies that a factory function (`std::make_unique<T>(...)`)
/// constructs its return-slot single-pointer wrapper once from a fresh
/// `new T(...)` pointer carrying `{cir.dynamic_type = @cls}` and never mutates
/// the return slot afterwards.
static mlir::FlatSymbolRefAttr analyzeWrapperFactoryCallee(
    cir::FuncOp callee, mlir::SymbolTable &symbols,
    llvm::function_ref<ClassInfoOp(mlir::Type)> lookupRec) {
  if (!isNonInterposableFunc(callee) || !callee.getBody().hasOneBlock())
    return {};
  mlir::Type retTy = callee.getFunctionType().getReturnType();
  if (!singlePointerFieldType(retTy))
    return {};
  mlir::Block &entry = callee.getBody().front();
  auto ret = mlir::dyn_cast<cir::ReturnOp>(entry.getTerminator());
  if (!ret || ret->getNumOperands() != 1)
    return {};
  auto retLd = ret.getOperand(0).getDefiningOp<cir::LoadOp>();
  if (!retLd || retLd.getIsVolatile() || retLd.getMemOrder() ||
      retLd->getBlock() != &entry)
    return {};
  auto retSlot = retLd.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!retSlot || retSlot->getBlock() != &entry ||
      retSlot.getAllocaType() != retTy)
    return {};

  cir::CallOp initCall;
  for (mlir::Operation *u : retSlot->getUsers()) {
    if (u == retLd.getOperation() ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    auto c = mlir::dyn_cast<cir::CallOp>(u);
    if (!c || c.isIndirect() || c.getException() || !c.getCleanup().empty() ||
        c.getArgOperands().size() < 2 || c.getArgOperands()[0] != retSlot ||
        initCall)
      return {};
    auto sub = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
    if (!sub ||
        analyzeWrapperInitCallee(sub, symbols) != WrapperInitKind::RawParam)
      return {};
    // Ensure `initCall` lives in `entry` or a direct single-block `cir.scope`
    // in `entry` strictly before `retLd`.
    mlir::Operation *anc = c;
    while (anc && anc->getBlock() != &entry) {
      mlir::Operation *p = anc->getParentOp();
      auto sc = mlir::dyn_cast_or_null<cir::ScopeOp>(p);
      if (!sc || !sc.getScopeRegion().hasOneBlock())
        return {};
      anc = p;
    }
    if (!anc || anc->getBlock() != &entry || !anc->isBeforeInBlock(retLd))
      return {};
    initCall = c;
  }
  if (!initCall)
    return {};
  mlir::Value ptr = initCall.getArgOperands()[1];
  for (unsigned step = 0; step < 8 && ptr; ++step) {
    if (auto bca = ptr.getDefiningOp<cir::BaseClassAddrOp>()) {
      ptr = bca.getDerivedAddr();
      continue;
    }
    if (auto cast = ptr.getDefiningOp<cir::CastOp>();
        cast && cast.getKind() == cir::CastKind::bitcast) {
      auto dynTy =
          cast->getAttrOfType<mlir::FlatSymbolRefAttr>(dynamicTypeAttrName);
      auto dstPtr = mlir::dyn_cast<cir::PointerType>(cast.getType());
      auto srcCall = cast.getSrc().getDefiningOp<cir::CallOp>();
      if (!dynTy || !dstPtr || !srcCall || srcCall.isIndirect())
        return {};
      auto cls = symbols.lookup<ClassInfoOp>(dynTy.getValue());
      if (!cls || lookupRec(dstPtr.getPointee()) != cls)
        return {};
      return dynTy;
    }
    return {};
  }
  return {};
}

static bool isNonInterposableConstGlobal(cir::GlobalOp g) {
  if (!g || !g.getConstant() || !g.getInitialValueAttr())
    return false;
  cir::GlobalLinkageKind linkage = g.getLinkage();
  if (linkage != cir::GlobalLinkageKind::InternalLinkage &&
      linkage != cir::GlobalLinkageKind::PrivateLinkage &&
      linkage != cir::GlobalLinkageKind::LinkOnceODRLinkage &&
      linkage != cir::GlobalLinkageKind::ExternalLinkage)
    return false;
  if (linkage == cir::GlobalLinkageKind::ExternalLinkage && !g.getDsoLocal() &&
      g.getGlobalVisibility() != cir::VisibilityKind::Hidden &&
      g.getGlobalVisibility() != cir::VisibilityKind::Protected)
    return false;
  return true;
}

bool ClassHierarchy::walk(mlir::Value value, unsigned depth, bool sawBitcast,
                          llvm::DenseSet<mlir::Value> visited[2],
                          llvm::SmallVectorImpl<ReceiverClass> &out,
                          ReceiverStop &stop) {
  if (depth > 64 || visited[0].size() + visited[1].size() > 4096) {
    stop = ReceiverStop::Limit;
    return false;
  }
  // A value seen on this walk adds nothing new: what flows around a cycle
  // came from outside it.
  if (!visited[sawBitcast ? 1 : 0].insert(value).second)
    return true;

  if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(value)) {
    mlir::Block *block = arg.getOwner();
    if (block->isEntryBlock()) {
      if (block->getParent()->getParentOp() &&
          mlir::isa<cir::FuncOp>(block->getParent()->getParentOp()))
        return walkParameter(arg, depth, sawBitcast, visited, out, stop);
      stop = ReceiverStop::Parameter;
      return false;
    }
    for (auto it = block->pred_begin(), e = block->pred_end(); it != e; ++it) {
      auto branch =
          mlir::dyn_cast<mlir::BranchOpInterface>((*it)->getTerminator());
      if (!branch) {
        stop = ReceiverStop::Other;
        return false;
      }
      bool found = false;
      for (unsigned i = 0, n = branch->getNumSuccessors(); i != n; ++i) {
        if (branch->getSuccessor(i) != block)
          continue;
        mlir::SuccessorOperands operands = branch.getSuccessorOperands(i);
        mlir::Value incoming = operands[arg.getArgNumber()];
        if (!incoming) {
          stop = ReceiverStop::Other;
          return false;
        }
        found = true;
        if (!walk(incoming, depth + 1, sawBitcast, visited, out, stop))
          return false;
      }
      if (!found) {
        stop = ReceiverStop::Other;
        return false;
      }
    }
    return true;
  }

  mlir::Operation *def = value.getDefiningOp();
  // A null pointer: a call through it is undefined, so it adds no type.
  if (auto constant = mlir::dyn_cast<cir::ConstantOp>(def))
    if (auto null = mlir::dyn_cast<cir::ConstPtrAttr>(constant.getValue());
        null && null.isNullValue())
      return true;
  if (auto marked =
          def->getAttrOfType<mlir::FlatSymbolRefAttr>(dynamicTypeAttrName)) {
    // A new-expression's value designates the complete object it created,
    // and nothing else uses that value before the constructor has run.
    if (ClassInfoOp cls = lookup(marked)) {
      ReceiverClass r{cls, false, ReceiverSource::New};
      if (!llvm::is_contained(out, r))
        out.push_back(r);
      return true;
    }
  }
  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(def)) {
    // A local object: this function is suspended in its constructor and
    // destructor, so every use here sees the complete class.
    return addStorage(alloca.getAllocaType(), /*phased=*/false,
                      ReceiverSource::Local, out, stop);
  }
  // A global: CIRGen names its class when the global's type does not (a
  // constant initializer's record).
  auto addGlobal = [&](mlir::FlatSymbolRefAttr name) {
    auto global = symbols.lookup<cir::GlobalOp>(name.getValue());
    if (!global) {
      stop = ReceiverStop::Other;
      return false;
    }
    if (auto marked =
            global->getAttrOfType<mlir::FlatSymbolRefAttr>(dynamicTypeAttrName))
      if (ClassInfoOp cls = lookup(marked)) {
        ReceiverClass r{cls, true, ReceiverSource::Storage};
        if (!llvm::is_contained(out, r))
          out.push_back(r);
        return true;
      }
    return addStorage(global.getSymType(), /*phased=*/true,
                      ReceiverSource::Storage, out, stop);
  };
  if (auto getGlobal = mlir::dyn_cast<cir::GetGlobalOp>(def))
    return addGlobal(getGlobal.getNameAttr());
  if (auto constant = mlir::dyn_cast<cir::ConstantOp>(def))
    if (auto view = mlir::dyn_cast<cir::GlobalViewAttr>(constant.getValue());
        view && (!view.getIndices() || view.getIndices().empty()))
      return addGlobal(view.getSymbol());
  auto lookupRec = [&](mlir::Type t) { return lookupByRecord(t); };
  if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
    auto basePtr = mlir::dyn_cast<cir::PointerType>(member.getAddr().getType());
    auto baseRec = basePtr
                       ? mlir::dyn_cast<cir::RecordType>(basePtr.getPointee())
                       : cir::RecordType{};
    if (!baseRec || baseRec.isUnion() ||
        hasUnsafeStorageBase(member.getAddr(), symbols, lookupRec)) {
      stop = ReceiverStop::Other;
      return false;
    }
    auto ptrTy = mlir::cast<cir::PointerType>(member.getType());
    return addStorage(ptrTy.getPointee(), /*phased=*/true,
                      ReceiverSource::Storage, out, stop);
  }
  if (auto element = mlir::dyn_cast<cir::GetElementOp>(def)) {
    if (hasUnsafeStorageBase(element.getBase(), symbols, lookupRec)) {
      stop = ReceiverStop::Other;
      return false;
    }
    auto ptrTy = mlir::cast<cir::PointerType>(element.getType());
    return addStorage(ptrTy.getPointee(), /*phased=*/true,
                      ReceiverSource::Storage, out, stop);
  }
  if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def))
    return walk(base.getDerivedAddr(), depth + 1, sawBitcast, visited, out,
                stop);
  if (auto derivedAddr = mlir::dyn_cast<cir::DerivedClassAddrOp>(def)) {
    if (walk(derivedAddr.getBaseAddr(), depth + 1, sawBitcast, visited, out,
             stop))
      return true;
    if (!sawBitcast)
      if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(derivedAddr.getType()))
        if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
            cls && (cls.getFinal() || cls.getLocal())) {
          ReceiverClass r{cls, /*phased=*/!cls.getFinal(),
                          ReceiverSource::Final, true, false};
          if (!llvm::is_contained(out, r))
            out.push_back(r);
          return true;
        }
    return false;
  }
  if (auto dynCast = mlir::dyn_cast<cir::DynamicCastOp>(def)) {
    if (!sawBitcast && (dynCast.getKind() == cir::DynamicCastKind::Ptr ||
                        dynCast.getKind() == cir::DynamicCastKind::Ref))
      if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(dynCast.getType()))
        if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
            cls && (cls.getFinal() || cls.getLocal())) {
          ReceiverClass r{cls, false, ReceiverSource::Final, true, false};
          if (!llvm::is_contained(out, r))
            out.push_back(r);
          return true;
        }
    stop = ReceiverStop::Other;
    return false;
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
    if (cast.getKind() == cir::CastKind::bitcast) {
      // LoweringPrepare lowers `cir.dyn_cast` to `bitcast(__dynamic_cast(
      // src, src_rtti, dst_rtti, hint)) -> ptr<T>`. When `dst_rtti` matches
      // a `final` or `local` class's `typeinfo`, any non-null result has
      // dynamic type `cls` or a class derived from it (all in this module for
      // `local`).
      if (!sawBitcast)
        if (auto call = cast.getSrc().getDefiningOp<cir::CallOp>();
            call && !call.isIndirect() &&
            call.getCalleeAttr().getValue() == "__dynamic_cast" &&
            call.getArgOperands().size() == 4)
          if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(cast.getType()))
            if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
                cls && (cls.getFinal() || cls.getLocal()) &&
                cls.getTypeinfoAttr())
              if (auto c =
                      call.getArgOperands()[2].getDefiningOp<cir::ConstantOp>())
                if (auto view =
                        mlir::dyn_cast<cir::GlobalViewAttr>(c.getValue());
                    view && (!view.getIndices() || view.getIndices().empty()) &&
                    view.getSymbol() == cls.getTypeinfoAttr()) {
                  ReceiverClass r{cls, false, ReceiverSource::Final, true,
                                  false};
                  if (!llvm::is_contained(out, r))
                    out.push_back(r);
                  return true;
                }
      // LoweringPrepare lowers `dynamic_cast<Final &>` at -O2 to:
      //   if (!(vptr(src) == &_ZTV<Final>[primary])) { __cxa_bad_cast();
      //   unreachable; } bitcast(src) -> ptr<Final>
      // Because the `then` branch never falls through and `cls` is `final`,
      // execution reaching the `bitcast` proves dynamic type `cls`.
      if (!sawBitcast)
        if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(cast.getType()))
          if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
              cls && cls.getFinal())
            if (auto ifOp =
                    mlir::dyn_cast_or_null<cir::IfOp>(cast->getPrevNode());
                ifOp && ifOp->getNumResults() == 0 &&
                ifOp.getElseRegion().empty() &&
                ifOp.getThenRegion().hasOneBlock() &&
                mlir::isa<cir::UnreachableOp>(
                    ifOp.getThenRegion().front().getTerminator()))
              if (auto un = ifOp.getCondition().getDefiningOp<cir::UnaryOp>();
                  un && un.getKind() == cir::UnaryOpKind::Not &&
                  matchesFinalVTableGuard(un.getInput(),
                                          stripDynCastAdjust(cast.getResult()),
                                          cls, ifOp)) {
                ReceiverClass r{cls, false, ReceiverSource::Final, true, false};
                if (!llvm::is_contained(out, r))
                  out.push_back(r);
                return true;
              }
      return walk(cast.getSrc(), depth + 1, /*sawBitcast=*/true, visited, out,
                  stop);
    }
    if (cast.getKind() == cir::CastKind::array_to_ptrdecay) {
      // The first element of an array object.
      return walk(cast.getSrc(), depth + 1, sawBitcast, visited, out, stop);
    }
    stop = ReceiverStop::Other;
    return false;
  }
  if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
    // Another element of the same array of class objects.
    auto ptrTy = mlir::cast<cir::PointerType>(stride.getType());
    ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
    if (!cls) {
      stop = ReceiverStop::NoClass;
      return false;
    }
    llvm::SmallVector<ReceiverClass, 2> inner;
    if (!walk(stride.getBase(), depth + 1, sawBitcast, visited, inner, stop))
      return false;
    for (ReceiverClass r : inner) {
      if (r.cls != cls) {
        stop = ReceiverStop::Other;
        return false;
      }
      r.phased = true;
      if (!llvm::is_contained(out, r))
        out.push_back(r);
    }
    return true;
  }
  if (auto select = mlir::dyn_cast<cir::SelectOp>(def)) {
    // Calling a virtual function on a null pointer is UB, so a `#cir.ptr<null>`
    // arm cannot be a live receiver (require at least one non-null arm).
    bool anyNonNull = false;
    for (mlir::Value arm : {select.getTrueValue(), select.getFalseValue()}) {
      if (isNullPtrConst(arm))
        continue;
      anyNonNull = true;
      if (!walk(arm, depth + 1, sawBitcast, visited, out, stop))
        return false;
    }
    return anyNonNull;
  }
  if (auto ternary = mlir::dyn_cast<cir::TernaryOp>(def)) {
    unsigned index = mlir::cast<mlir::OpResult>(value).getResultNumber();
    // LoweringPrepare lowers `dynamic_cast<Final *>` on a primary base at -O2
    // to `cir.ternary(vptr(p) == &_ZTV<Final>[primary], bitcast(p), null)`.
    if (!sawBitcast && index == 0 && ternary.getTrueRegion().hasOneBlock() &&
        ternary.getFalseRegion().hasOneBlock()) {
      auto ty = mlir::dyn_cast<cir::YieldOp>(
          ternary.getTrueRegion().front().getTerminator());
      auto fy = mlir::dyn_cast<cir::YieldOp>(
          ternary.getFalseRegion().front().getTerminator());
      if (ty && fy && ty->getNumOperands() == 1 && fy->getNumOperands() == 1 &&
          isNullPtrConst(fy->getOperand(0))) {
        if (auto cast = ty->getOperand(0).getDefiningOp<cir::CastOp>();
            cast && cast.getKind() == cir::CastKind::bitcast &&
            cast->getBlock() == &ternary.getTrueRegion().front() &&
            noWriteBeforeInBlock(cast)) {
          if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(cast.getType()))
            if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
                cls && cls.getFinal() &&
                matchesFinalVTableGuard(ternary.getCond(),
                                        stripDynCastAdjust(cast.getResult()),
                                        cls, ternary)) {
              ReceiverClass r{cls, false, ReceiverSource::Final, true, false};
              if (!llvm::is_contained(out, r))
                out.push_back(r);
              return true;
            }
        }
      }
    }
    bool anyNonNull = false;
    for (mlir::Region *region :
         {&ternary.getTrueRegion(), &ternary.getFalseRegion()}) {
      for (mlir::Block &block : *region) {
        auto yield = mlir::dyn_cast<cir::YieldOp>(block.getTerminator());
        if (!yield)
          continue;
        if (index >= yield->getNumOperands())
          return false;
        mlir::Value arm = yield->getOperand(index);
        if (isNullPtrConst(arm))
          continue;
        anyNonNull = true;
        if (!walk(arm, depth + 1, sawBitcast, visited, out, stop))
          return false;
      }
    }
    return anyNonNull;
  }
  if (auto load = mlir::dyn_cast<cir::LoadOp>(def)) {
    // A pointer variable no one else can write: its value is one of the
    // values stored to it (reading it uninitialized is undefined).
    auto alloca = load.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!alloca || !mlir::isa<cir::PointerType>(alloca.getAllocaType()) ||
        !isPlainPointerVariable(alloca)) {
      // Constant non-interposable pointer global (`static Base *const p = &g`)
      // or constant pointer table (`static Base *const tbl[] = { &g1, &g2 }`).
      if (!sawBitcast && !load.getIsVolatile()) {
        auto lookupConstGlobal = [&](mlir::Value addr) -> cir::GlobalOp {
          if (auto gg = addr.getDefiningOp<cir::GetGlobalOp>())
            return symbols.lookup<cir::GlobalOp>(gg.getNameAttr().getValue());
          if (auto c = addr.getDefiningOp<cir::ConstantOp>())
            if (auto view = mlir::dyn_cast<cir::GlobalViewAttr>(c.getValue());
                view && (!view.getIndices() || view.getIndices().empty()))
              return symbols.lookup<cir::GlobalOp>(view.getSymbol().getValue());
          return {};
        };
        auto resolveViewAttr = [&](mlir::Attribute elemAttr) -> int {
          if (auto ptrAttr = mlir::dyn_cast<cir::ConstPtrAttr>(elemAttr);
              ptrAttr && ptrAttr.isNullValue())
            return 0; // null receiver on virtual call is UB
          auto view = mlir::dyn_cast<cir::GlobalViewAttr>(elemAttr);
          if (!view || (view.getIndices() && !view.getIndices().empty()))
            return -1;
          return addGlobal(view.getSymbol()) ? 1 : -1;
        };
        if (cir::GlobalOp g = lookupConstGlobal(load.getAddr());
            isNonInterposableConstGlobal(g)) {
          size_t savedOut = out.size();
          if (resolveViewAttr(g.getInitialValueAttr()) == 1)
            return true;
          out.resize(savedOut);
        }
        mlir::Value arrBase;
        mlir::Value idxVal;
        if (auto ge = load.getAddr().getDefiningOp<cir::GetElementOp>()) {
          arrBase = ge.getBase();
          idxVal = ge.getIndex();
        } else if (auto ps = load.getAddr().getDefiningOp<cir::PtrStrideOp>()) {
          if (auto decay = ps.getBase().getDefiningOp<cir::CastOp>();
              decay && decay.getKind() == cir::CastKind::array_to_ptrdecay) {
            arrBase = decay.getSrc();
            idxVal = ps.getStride();
          }
        }
        if (arrBase) {
          if (cir::GlobalOp g = lookupConstGlobal(arrBase);
              isNonInterposableConstGlobal(g)) {
            if (auto arr = mlir::dyn_cast<cir::ConstArrayAttr>(
                    g.getInitialValueAttr())) {
              if (auto elts = mlir::dyn_cast<mlir::ArrayAttr>(arr.getElts());
                  elts && !elts.empty() && elts.size() <= 64) {
                std::optional<uint64_t> constIdx;
                mlir::Value iv = idxVal;
                if (auto ic = iv.getDefiningOp<cir::CastOp>();
                    ic && ic.getKind() == cir::CastKind::integral) {
                  auto srcTy =
                      mlir::dyn_cast<cir::IntType>(ic.getSrc().getType());
                  auto dstTy = mlir::dyn_cast<cir::IntType>(ic.getType());
                  if (srcTy && dstTy && dstTy.getWidth() >= srcTy.getWidth() &&
                      (!srcTy.isSigned() || dstTy.isSigned()))
                    iv = ic.getSrc();
                }
                if (auto c = iv.getDefiningOp<cir::ConstantOp>())
                  if (auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue()))
                    if (!ia.isSigned() || !ia.getValue().isNegative())
                      constIdx = ia.getValue().getZExtValue();
                size_t savedOut = out.size();
                if (constIdx) {
                  if (*constIdx < elts.size() &&
                      resolveViewAttr(elts[*constIdx]) == 1)
                    return true;
                } else {
                  bool ok = true;
                  bool anyNonNull = false;
                  for (mlir::Attribute elt : elts) {
                    int r = resolveViewAttr(elt);
                    if (r < 0) {
                      ok = false;
                      break;
                    }
                    if (r > 0)
                      anyNonNull = true;
                  }
                  if (ok && anyNonNull)
                    return true;
                }
                out.resize(savedOut);
              }
            }
          }
        }
      }
      // Loading a pointer of static type `Final *` or `Local *` from memory (a
      // struct member, global pointer, or smart-pointer storage): a `final`
      // class has no subclasses and every subclass of a `local` class is in
      // this module; `phased = true` accounts for base construction and
      // destruction phases. Do not fall through here when `alloca` is a plain
      // local pointer variable whose store walk failed (e.g. a `bitcast`).
      if (!sawBitcast)
        if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(load.getType()))
          if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
              cls && (cls.getFinal() || cls.getLocal())) {
            ReceiverClass r{cls, /*phased=*/true, ReceiverSource::Final,
                            /*anySubclass=*/true, false};
            if (!llvm::is_contained(out, r))
              out.push_back(r);
            return true;
          }
      stop = ReceiverStop::Memory;
      return false;
    }
    bool any = false;
    for (mlir::Operation *user : alloca->getUsers())
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        any = true;
        if (!walk(store.getValue(), depth + 1, sawBitcast, visited, out, stop))
          return false;
      }
    if (!any) {
      stop = ReceiverStop::Memory;
      return false;
    }
    return true;
  }
  if (mlir::isa<cir::CallOp, cir::TryCallOp>(def)) {
    // Walk through pure, non-interposable forwarding or subobject/global getter
    // calls (`std::as_const`, `std::to_address`, inline upcasts,
    // `&this->impl_`,
    // `&this->arr_[i]`, `&g_impl`) — never through `std::launder`, `bitcast`,
    // unions, weak symbols, or interposable external definitions.
    if (auto call = mlir::dyn_cast<cir::CallOp>(def);
        call && !call.isIndirect() && !call.getException() &&
        call.getCleanup().empty()) {
      if (auto callee =
              symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue())) {
        PureReturnTarget target = analyzePureReturnCallee(
            callee, symbols, [&](mlir::Type t) { return lookupByRecord(t); });
        if (target.kind == PureReturnTarget::Kind::Param &&
            target.paramIdx < call.getArgOperands().size()) {
          if (walk(call.getArgOperands()[target.paramIdx], depth + 1,
                   sawBitcast, visited, out, stop))
            return true;
        } else if (!sawBitcast &&
                   target.kind == PureReturnTarget::Kind::StorageType) {
          // If the getter's subobject is rooted at a caller parameter (e.g.
          // `this`), reject when the caller passed a `bitcast`, launder,
          // opaque call, or union member pointer along any path.
          bool callerBaseOk = true;
          if (target.storageRootParam) {
            if (*target.storageRootParam >= call.getArgOperands().size() ||
                hasUnsafeStorageBase(
                    call.getArgOperands()[*target.storageRootParam], symbols,
                    lookupRec))
              callerBaseOk = false;
          }
          if (callerBaseOk && addStorage(target.storageType, /*phased=*/true,
                                         ReceiverSource::Storage, out, stop))
            return true;
        } else if (!sawBitcast &&
                   target.kind == PureReturnTarget::Kind::Global) {
          if (addGlobal(target.globalSym))
            return true;
        } else if (!sawBitcast && call.getArgOperands().size() == 1 &&
                   isPureWrapperPtrGetter(callee, symbols,
                                          /*returnsSlotPtr=*/false,
                                          /*allowNullOut=*/false)) {
          // Local single-pointer wrapper (`std::unique_ptr`, `gsl::not_null`,
          // or custom holder) constructed once before `call` with zero
          // mutating calls (`reset`/`release`/`swap`/`operator=`) or escapes.
          std::function<bool(cir::AllocaOp, mlir::Operation *, unsigned)>
              walkWrapperSlot = [&](cir::AllocaOp slot,
                                    mlir::Operation *useSite,
                                    unsigned wDepth) -> bool {
            if (wDepth > 6 || !slot ||
                !singlePointerFieldType(slot.getAllocaType()))
              return false;
            mlir::Block *slotBlock = slot->getBlock();
            mlir::Operation *useAnchor = useSite;
            while (useAnchor && useAnchor->getBlock() != slotBlock)
              useAnchor = useAnchor->getParentOp();
            if (!useAnchor || useAnchor->getBlock() != slotBlock)
              return false;
            auto anchorInSlotBlock =
                [&](mlir::Operation *op) -> mlir::Operation * {
              mlir::Operation *a = op;
              while (a && a->getBlock() != slotBlock) {
                mlir::Operation *p = a->getParentOp();
                auto sc = mlir::dyn_cast_or_null<cir::ScopeOp>(p);
                if (!sc || !sc.getScopeRegion().hasOneBlock())
                  return nullptr;
                a = p;
              }
              return (a && a->getBlock() == slotBlock) ? a : nullptr;
            };
            mlir::Operation *initOp = nullptr;
            WrapperInitKind initKind = WrapperInitKind::None;
            mlir::FlatSymbolRefAttr factoryDynTy;
            for (mlir::Operation *u : slot->getUsers()) {
              if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
                continue;
              if (u == useSite)
                continue;
              if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
                if (st.getAddr() != slot || st.getIsVolatile() ||
                    st.getMemOrder() || initOp)
                  return false;
                mlir::Operation *stAnc = anchorInSlotBlock(st);
                if (!stAnc || !stAnc->isBeforeInBlock(useAnchor))
                  return false;
                auto fCall = st.getValue().getDefiningOp<cir::CallOp>();
                if (!fCall || fCall.isIndirect() || fCall.getException() ||
                    !fCall.getCleanup().empty())
                  return false;
                auto fCallee = symbols.lookup<cir::FuncOp>(
                    fCall.getCalleeAttr().getValue());
                mlir::FlatSymbolRefAttr dynTy =
                    analyzeWrapperFactoryCallee(fCallee, symbols, lookupRec);
                if (!dynTy)
                  return false;
                initOp = st;
                factoryDynTy = dynTy;
                continue;
              }
              auto c = mlir::dyn_cast<cir::CallOp>(u);
              if (!c || c.isIndirect() || c.getArgOperands().empty())
                return false;
              unsigned slotArgIdx = c.getArgOperands().size();
              for (unsigned i = 0; i < c.getArgOperands().size(); ++i)
                if (c.getArgOperands()[i] == slot) {
                  if (slotArgIdx != c.getArgOperands().size())
                    return false;
                  slotArgIdx = i;
                }
              if (slotArgIdx >= c.getArgOperands().size())
                return false;
              auto sub =
                  symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
              if (!sub)
                return false;
              // Read-only 2-arg boolean comparison (`nullptr == p` or `p !=
              // nullptr`).
              if (slotArgIdx != 0) {
                if (!c.getException() && c.getCleanup().empty() &&
                    c.getArgOperands().size() == 2 &&
                    isPureWrapperBoolQuery(sub, symbols, slotArgIdx))
                  continue;
                return false;
              }
              // Destructor allowed strictly after `useSite` (in the same
              // non-loop block or strictly later in `slotBlock`) or inside a
              // `cir.try` cleanup/unwind that does not precede `useAnchor`.
              if (mlir::isa_and_nonnull<cir::CXXDtorAttr>(
                      sub.getCxxSpecialMemberAttr())) {
                mlir::Operation *dAnc = c;
                bool inCleanup = false;
                bool inLoopUnderSlot = false;
                while (dAnc && dAnc->getBlock() != slotBlock) {
                  mlir::Operation *p = dAnc->getParentOp();
                  if (mlir::isa_and_nonnull<cir::LoopOpInterface>(p))
                    inLoopUnderSlot = true;
                  if (auto tr = mlir::dyn_cast_or_null<cir::TryOp>(p))
                    if (dAnc->getParentRegion() != &tr.getTryRegion())
                      inCleanup = true;
                  if (auto outerCall = mlir::dyn_cast_or_null<cir::CallOp>(p))
                    if (dAnc->getParentRegion() == &outerCall.getCleanup())
                      inCleanup = true;
                  dAnc = p;
                }
                if (!dAnc || dAnc->getBlock() != slotBlock)
                  return false;
                if (inCleanup) {
                  if (dAnc->isBeforeInBlock(useAnchor))
                    return false;
                  continue;
                }
                if (!inLoopUnderSlot) {
                  mlir::Operation *uInDBlock = useSite;
                  while (uInDBlock && uInDBlock->getBlock() != c->getBlock())
                    uInDBlock = uInDBlock->getParentOp();
                  if (uInDBlock && uInDBlock->getBlock() == c->getBlock() &&
                      uInDBlock->isBeforeInBlock(c))
                    continue;
                }
                // An early-return destructor (`if (!p) return 0;`) on a
                // non-throwing straight-line exit path that terminates at
                // `cir.return`/`cir.unreachable` without enclosing `useSite`
                // (and with zero nested regions, breaks, continues, gotos, or
                // non-destructor calls between `c` and the terminator) can
                // never execute before `useSite`.
                if (!c.getException() && c.getCleanup().empty() &&
                    mlir::isa<cir::ReturnOp, cir::UnreachableOp>(
                        c->getBlock()->getTerminator())) {
                  bool straightLineExit = true;
                  mlir::Operation *term = c->getBlock()->getTerminator();
                  for (mlir::Operation *after = c->getNextNode();
                       after && after != term; after = after->getNextNode()) {
                    if (after->getNumRegions() != 0) {
                      straightLineExit = false;
                      break;
                    }
                    if (mlir::isa<cir::LifetimeEndOp, cir::LoadOp, cir::StoreOp,
                                  cir::ConstantOp, cir::CastOp,
                                  cir::GetMemberOp>(after))
                      continue;
                    if (auto dc = mlir::dyn_cast<cir::CallOp>(after)) {
                      if (!dc.isIndirect() && !dc.getException() &&
                          dc.getCleanup().empty()) {
                        auto dSub = symbols.lookup<cir::FuncOp>(
                            dc.getCalleeAttr().getValue());
                        if (dSub && mlir::isa_and_nonnull<cir::CXXDtorAttr>(
                                        dSub.getCxxSpecialMemberAttr()))
                          continue;
                      }
                    }
                    straightLineExit = false;
                    break;
                  }
                  if (straightLineExit) {
                    bool inNonSynthTry = false;
                    bool exitsBeforeUse = false;
                    for (mlir::Operation *p = c->getParentOp();
                         p && p != slotBlock->getParentOp();
                         p = p->getParentOp()) {
                      if (auto tr = mlir::dyn_cast<cir::TryOp>(p);
                          tr && !tr.getSynthetic())
                        inNonSynthTry = true;
                      if (mlir::isa<cir::IfOp, cir::SwitchOp>(p) &&
                          !p->isAncestor(useSite))
                        exitsBeforeUse = true;
                    }
                    if (!inNonSynthTry && exitsBeforeUse)
                      continue;
                  }
                }
                if (useAnchor->isBeforeInBlock(dAnc))
                  continue;
                return false;
              }
              if (c.getException() || !c.getCleanup().empty())
                return false;
              // Read-only pointer getter and boolean query calls on the wrapper
              // (`operator->`, `get`, `operator*`, `operator bool`,
              // `operator==(nullptr_t)`, `operator!=(nullptr_t)`) are safe.
              if (c.getArgOperands().size() == 1 &&
                  (isPureWrapperPtrGetter(sub, symbols,
                                          /*returnsSlotPtr=*/false,
                                          /*allowNullOut=*/false) ||
                   isPureWrapperBoolQuery(sub, symbols, 0)))
                continue;
              if (c.getArgOperands().size() == 2 &&
                  isPureWrapperBoolQuery(sub, symbols, slotArgIdx))
                continue;
              // Sole initializing constructor call strictly before `useAnchor`.
              if (!initOp && c.getArgOperands().size() >= 2) {
                WrapperInitKind ik = analyzeWrapperInitCallee(sub, symbols);
                if (ik == WrapperInitKind::RawParam ||
                    ik == WrapperInitKind::MoveFromWrapper) {
                  mlir::Operation *cAnc = anchorInSlotBlock(c);
                  if (!cAnc || !cAnc->isBeforeInBlock(useAnchor))
                    return false;
                  initOp = c;
                  initKind = ik;
                  continue;
                }
              }
              return false;
            }
            if (!initOp)
              return false;
            if (factoryDynTy) {
              if (auto cls =
                      symbols.lookup<ClassInfoOp>(factoryDynTy.getValue())) {
                ReceiverClass r{cls, /*phased=*/false, ReceiverSource::Local,
                                false, false};
                if (!llvm::is_contained(out, r))
                  out.push_back(r);
                return true;
              }
              return false;
            }
            auto initCall = mlir::cast<cir::CallOp>(initOp);
            if (initKind == WrapperInitKind::RawParam)
              return walk(initCall.getArgOperands()[1], depth + 1,
                          /*sawBitcast=*/false, visited, out, stop);
            if (initKind == WrapperInitKind::MoveFromWrapper) {
              auto srcSlot =
                  initCall.getArgOperands()[1].getDefiningOp<cir::AllocaOp>();
              return walkWrapperSlot(srcSlot, initCall, wDepth + 1);
            }
            return false;
          };
          if (auto slot =
                  call.getArgOperands()[0].getDefiningOp<cir::AllocaOp>())
            if (walkWrapperSlot(slot, call, 0))
              return true;
        }
      }
    }
    // A call returning `Final *`/`&` or `Local *`/`&` (e.g. a factory,
    // smart-pointer `get()`, or container `operator[]`): `phased = true`
    // accounts for base construction/destruction phases, so pure-virtual
    // interface calls and non-overridden base methods devirtualize safely while
    // overridden concrete base methods stay virtual.
    if (!sawBitcast)
      if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(value.getType()))
        if (ClassInfoOp cls = lookupByRecord(ptrTy.getPointee());
            cls && (cls.getFinal() || cls.getLocal())) {
          ReceiverClass r{cls, /*phased=*/true, ReceiverSource::Final,
                          /*anySubclass=*/true, false};
          if (!llvm::is_contained(out, r))
            out.push_back(r);
          return true;
        }
    stop = ReceiverStop::Call;
  } else {
    stop = ReceiverStop::Other;
  }
  return false;
}

std::optional<llvm::SmallVector<ReceiverClass, 2>>
ClassHierarchy::receiverClasses(mlir::Value object, ReceiverStop *stopOut) {
  llvm::SmallVector<ReceiverClass, 2> out;
  llvm::DenseSet<mlir::Value> visited[2];
  ReceiverStop stop = ReceiverStop::None;
  if (!walk(object, 0, /*sawBitcast=*/false, visited, out, stop) ||
      out.empty()) {
    if (stopOut)
      *stopOut = stop == ReceiverStop::None ? ReceiverStop::Other : stop;
    return std::nullopt;
  }
  if (stopOut)
    *stopOut = ReceiverStop::None;
  return out;
}
