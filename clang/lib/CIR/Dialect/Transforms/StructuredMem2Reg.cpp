//===- StructuredMem2Reg.cpp - Promote locals on structured ClangIR -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Promotes the scalar locals of structured ClangIR to SSA values, with their
// loads and stores anywhere under `cir.scope`, `cir.if`, `cir.ternary`, the
// loops, `cir.switch`, `cir.try` and `cir.cleanup.scope`, without flattening
// the function first. MLIR's mem2reg gives a value only to the loads in the
// slot's own region.
//
// The value of a slot at a point is computed on demand, as in Braun et al.,
// "Simple and Efficient Construction of Static Single Assignment Form"
// (CC 2013): the last store before the point in its block, else the value at
// the block's entry. The entry of a block with predecessors joins their
// values; the entry of a region joins what flows into it in the op's own
// control flow, modeled exactly for each op below; the end of an op that
// holds a store joins what leaves its regions. A join whose inputs are all one
// value, and that value can be used at the join, is that value. Any other join
// needs a new SSA value: a block argument, or a new result of a `cir.if`,
// `cir.scope` or `cir.ternary`, which the op's yields pass. A join that would
// need a loop-carried value, a value into a switch case, or a result of
// another op is not made, and its slot is left in memory. So is a slot whose
// value is needed at a point the op's model does not carry values from: a
// `cir.break` or `cir.continue` that leaves several ops, or a throwing op
// inside a region with a store of the slot, for a handler or cleanup that
// reads it.
//
// A function with control flow outside these models (goto, labels, indirect
// branches, asm goto, block addresses, a case label nested in a statement of
// its case, coroutines) is left alone.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/Location.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/AutoVarInit.h"
#include "clang/CIR/Dialect/Transforms/MovedLoads.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/Support/CommandLine.h"
#include <deque>
#include <map>
#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_STRUCTUREDMEM2REG
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

static llvm::cl::opt<bool> clAutoVarInit(
    "cir-structured-mem2reg-auto-var-init",
    llvm::cl::desc("cir-structured-mem2reg: read the zero fill of "
                   "-ftrivial-auto-var-init that CIRGen writes with a memset "
                   "into a scalar local as a store of the zero value; a "
                   "local the pass does not promote keeps its memset"),
    llvm::cl::init(false));

static llvm::cl::opt<bool> clForwardRecordsAutoVarInit(
    "cir-structured-mem2reg-forward-records-auto-var-init",
    llvm::cl::desc("Wherever cir-structured-mem2reg forwards record stores "
                   "(forward-records), read a zero fill of "
                   "-ftrivial-auto-var-init as the local's initial value, as "
                   "the forward-records-auto-var-init option does"),
    llvm::cl::init(false));

// Off by default. With it, a union local that only type-puns between its
// members first takes an integer type of its size (retypeUnionPuns), so that
// the promotion below can take it, as LLVM's SROA takes such a union.
static llvm::cl::opt<bool> clUnionPuns(
    "cir-structured-mem2reg-union-puns",
    llvm::cl::desc("cir-structured-mem2reg: before promoting, give an integer "
                   "type of its size to a union local used only through "
                   "integer and floating-point members of that size"),
    llvm::cl::init(false));

namespace {

using cir::PromoteStructuredLocalsCounts;
using cir::PromoteStructuredLocalsOptions;
using Refusal = cir::PromoteStructuredLocalsCounts::Refusal;

//===----------------------------------------------------------------------===//
// The type rule before CallConvLowering
//===----------------------------------------------------------------------===//

/// Whether a local of `type` is promoted before CallConvLowering: the types
/// whose values every Android ABI passes and returns as they are, in one
/// register of their own size. Aggregates, vectors, complex numbers,
/// _BitInt and 128-bit integers, half and long double keep their slots,
/// which CallConvLowering coerces arguments and results through.
static bool isPromotedBeforeABI(mlir::Type type) {
  if (mlir::isa<cir::BoolType, cir::PointerType, cir::SingleType,
                cir::DoubleType>(type))
    return true;
  if (auto integer = mlir::dyn_cast<cir::IntType>(type))
    return llvm::is_contained({8u, 16u, 32u, 64u}, integer.getWidth());
  return false;
}

/// Whether `alloca` holds an argument in another representation than the
/// argument's type, as a _BitInt argument is held as a wider integer:
/// CallConvLowering coerces such an argument through the slot.
static bool holdsConvertedArgument(cir::AllocaOp alloca) {
  auto users = alloca->getUsers(); // debug-uses: only its stores count
  for (mlir::Operation *user : users) {
    auto store = mlir::dyn_cast<cir::StoreOp>(user);
    if (!store || store.getAddr() != alloca.getResult())
      continue;
    mlir::Value value = store.getValue();
    while (auto cast = value.getDefiningOp<cir::CastOp>())
      value = cast.getSrc();
    if (value != store.getValue() && mlir::isa<mlir::BlockArgument>(value))
      return true;
  }
  return false;
}

/// Whether a load of `alloca` reaches, through the loads, casts and pointer
/// strides CallConvLowering's findAlloca walks back through, the address of a
/// memory operation on a value of another type than the promoted ones.
/// CallConvLowering aligns the loads and stores it coerces such a value
/// through by the first alloca that walk reaches; promoting the slot would
/// make the walk reach another, which can be aligned more than the address
/// is.
static bool feedsCoercedAddress(cir::AllocaOp alloca) {
  llvm::SmallVector<mlir::Value> worklist;
  llvm::SmallPtrSet<mlir::Value, 8> seen;
  auto users = alloca->getUsers(); // debug-uses: only its loads count
  for (mlir::Operation *user : users)
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user);
        load && load.getAddr() == alloca.getResult())
      worklist.push_back(load.getResult());
  while (!worklist.empty()) {
    mlir::Value value = worklist.pop_back_val();
    if (!seen.insert(value).second)
      continue;
    auto uses = value.getUses(); // debug-uses: casts, strides, loads, stores
    for (mlir::OpOperand &use : uses) {
      mlir::Operation *user = use.getOwner();
      if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
        worklist.push_back(cast.getResult());
      } else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
        if (stride.getBase() == value)
          worklist.push_back(stride.getResult());
      } else if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (load.getAddr() != value)
          continue;
        if (!isPromotedBeforeABI(load.getType()))
          return true;
        worklist.push_back(load.getResult());
      } else if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == value &&
            !isPromotedBeforeABI(store.getValue().getType()))
          return true;
      } else if (mlir::isa<cir::CopyOp>(user)) {
        return true;
      }
    }
  }
  return false;
}

//===----------------------------------------------------------------------===//
// The function
//===----------------------------------------------------------------------===//

/// The size in bits of `variable`, an LLVM dialect local variable, from its
/// type; 0 when it is not known.
static uint64_t variableSizeInBits(mlir::Attribute variable) {
  auto local =
      mlir::dyn_cast_or_null<mlir::LLVM::DILocalVariableAttr>(variable);
  if (!local)
    return 0;
  mlir::Attribute type = local.getType();
  while (type) {
    if (auto basic = mlir::dyn_cast<mlir::LLVM::DIBasicTypeAttr>(type))
      return basic.getSizeInBits();
    if (auto composite = mlir::dyn_cast<mlir::LLVM::DICompositeTypeAttr>(type))
      return composite.getSizeInBits();
    auto derived = mlir::dyn_cast<mlir::LLVM::DIDerivedTypeAttr>(type);
    if (!derived)
      return 0;
    if (derived.getSizeInBits())
      return derived.getSizeInBits();
    type = derived.getBaseType();
  }
  return 0;
}

/// Whether `loc` has a call-site frame: code the CIR inliner moved, whose
/// variables are the callee's.
static bool hasCallSite(mlir::Location loc) {
  if (mlir::isa<mlir::CallSiteLoc>(loc))
    return true;
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc))
    return llvm::any_of(fused.getLocations(), hasCallSite);
  if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc))
    return hasCallSite(name.getChildLoc());
  return false;
}

/// The loop or switch a `cir.break` leaves, or the loop a `cir.continue`
/// continues; null if there is none.
static mlir::Operation *getExitTarget(mlir::Operation *term) {
  bool isBreak = mlir::isa<cir::BreakOp>(term);
  for (mlir::Operation *op = term->getParentOp(); op; op = op->getParentOp()) {
    if (mlir::isa<cir::LoopOpInterface>(op))
      return op;
    if (isBreak && mlir::isa<cir::SwitchOp>(op))
      return op;
    if (mlir::isa<cir::FuncOp>(op))
      return nullptr;
  }
  return nullptr;
}

/// Whether `term`, a `cir.break` or `cir.continue`, leaves no op other than
/// the one it targets: the target's model can carry a value along it.
static bool isDirectExit(mlir::Operation *term, mlir::Operation *target) {
  mlir::Operation *parent = term->getParentOp();
  if (parent == target)
    return true;
  // A break in a case of a flat switch leaves the case and the switch.
  return mlir::isa<cir::CaseOp>(parent) && parent->getParentOp() == target;
}

/// The yields that end the top-level blocks of `region`.
static void collectYields(mlir::Region &region,
                          llvm::SmallVectorImpl<mlir::Operation *> &yields) {
  for (mlir::Block &block : region)
    if (mlir::isa<cir::YieldOp>(block.getTerminator()))
      yields.push_back(block.getTerminator());
}

/// Facts about the function that every slot's promotion reads.
struct FunctionInfo {
  /// For each loop and switch, the breaks that leave it; for each loop, the
  /// continues that continue it.
  llvm::DenseMap<mlir::Operation *, llvm::SmallVector<mlir::Operation *, 2>>
      breaks, continues;

  explicit FunctionInfo(cir::FuncOp func) {
    func.walk([&](mlir::Operation *op) {
      if (!mlir::isa<cir::BreakOp, cir::ContinueOp>(op))
        return;
      mlir::Operation *target = getExitTarget(op);
      if (!target)
        return;
      (mlir::isa<cir::BreakOp>(op) ? breaks : continues)[target].push_back(op);
    });
  }
};

//===----------------------------------------------------------------------===//
// One slot
//===----------------------------------------------------------------------===//

struct PhiNode;

/// The value of a slot at a point, before it is materialized.
struct Def {
  enum Kind : uint8_t { None, Undef, Val, Phi, CopyLoad };
  Kind kind = None;
  void *ptr = nullptr;

  static Def undef() { return {Undef, nullptr}; }
  static Def value(mlir::Value v) { return {Val, v.getAsOpaquePointer()}; }
  static Def phi(PhiNode *p) { return {Phi, p}; }
  static Def copyLoad(cir::CopyOp copy) {
    return {CopyLoad, copy.getOperation()};
  }

  bool isNone() const { return kind == None; }
  mlir::Value getValue() const {
    return mlir::Value::getFromOpaquePointer(ptr);
  }
  PhiNode *getPhi() const { return static_cast<PhiNode *>(ptr); }
  cir::CopyOp getCopy() const {
    return mlir::cast<cir::CopyOp>(static_cast<mlir::Operation *>(ptr));
  }
  bool operator==(const Def &o) const { return kind == o.kind && ptr == o.ptr; }
  bool operator!=(const Def &o) const { return !(*this == o); }
};

/// A join of a slot's values.
struct PhiNode {
  enum Kind {
    /// A block with predecessors: a new block argument.
    BlockArg,
    /// The end of a structured op: a new result of the op.
    OpResult,
    /// The entry of a region entered from another region of its op (a loop's
    /// regions, a switch case after a fallthrough): a new region argument.
    RegionArg,
  };
  struct Incoming {
    /// The terminator the value comes from, or null for the op's own entry
    /// (the value just before the op: the region entry from the parent, or a
    /// skip past the op).
    mlir::Operation *from = nullptr;
    /// For a branch, the successor the value goes to.
    unsigned successor = 0;
    /// Whether the op's model can carry the value from `from`.
    bool carried = true;
    Def def;
  };

  Kind kind;
  mlir::Block *block = nullptr;
  mlir::Operation *op = nullptr;
  mlir::Region *region = nullptr;
  llvm::SmallVector<Incoming, 4> incoming;
  /// The value the join turned out to be, if it was trivial.
  Def replacement;
  /// The joins that take this one as an input.
  llvm::SmallVector<PhiNode *, 2> users;
  mlir::Value materialized;
};

class SlotPromoter {
public:
  SlotPromoter(cir::AllocaOp alloca, const FunctionInfo &info,
               const mlir::DataLayout &dataLayout, bool opResults)
      : alloca(alloca), slot(alloca.getResult()),
        elemType(alloca.getAllocaType()), slotRegion(alloca->getParentRegion()),
        info(info), dataLayout(dataLayout), opResults(opResults) {}

  /// Computes the value of the slot at each of its loads. Refusal::None when
  /// the slot can be promoted.
  Refusal analyze();

  /// Rewrites the function. Only after analyze() returned Refusal::None.
  void promote();

  unsigned getNumBlockArguments() const { return numBlockArguments; }
  unsigned getNumOpResults() const { return numOpResults; }
  /// The op that made analyze() refuse the slot, if one did.
  mlir::Operation *getRefusalOp() const { return refusalOp; }
  /// A use of the slot by `op` is not the analysis's: the bitcast of a fill
  /// that a store next to it stands for.
  void ignoreUser(mlir::Operation *op) { ignoredUser = op; }

private:
  Refusal collectUses();
  mlir::Operation *findUnmodeledParent(mlir::Operation *op);

  // The value of the slot just before `op`, at the entry of `block`, at the
  // entry of `region`, and just after `op`, which holds a store of the slot.
  // Each sets `refusal` and returns Def() when the value cannot be computed.
  Def readBefore(mlir::Operation *op);
  Def readBlockEntry(mlir::Block *block);
  Def readRegionEntry(mlir::Region *region);
  Def readExit(mlir::Operation *op);

  Def readLoopRegionEntry(cir::LoopOpInterface loop, mlir::Region *region);
  Def readCaseEntry(cir::CaseOp caseOp);
  Def readExceptionalEntry(mlir::Operation *op, mlir::Region *protectedRegion);

  using Incoming = PhiNode::Incoming;
  Def join(PhiNode *phi, llvm::ArrayRef<Incoming> preds);
  Def tryRemoveTrivial(PhiNode *phi);
  Def resolve(Def def) const;
  bool isVisibleIn(Def def, mlir::Region *region) const;
  bool joinIsVisible(const PhiNode *phi, Def def) const;

  mlir::Value materialize(Def def);
  void emitDebugValue(mlir::OpBuilder &builder, mlir::Value value);

  Def fail(Refusal why, mlir::Operation *at = nullptr) {
    if (refusal == Refusal::None) {
      refusal = why;
      refusalOp = at;
    }
    return Def();
  }

  cir::AllocaOp alloca;
  mlir::Value slot;
  mlir::Type elemType;
  mlir::Region *slotRegion;
  mlir::Operation *ignoredUser = nullptr;
  const FunctionInfo &info;
  const mlir::DataLayout &dataLayout;
  /// Whether a join at the end of a `cir.if`, `cir.scope` or `cir.ternary`
  /// may become a new result of the op.
  bool opResults;

  Refusal refusal = Refusal::None;
  mlir::Operation *refusalOp = nullptr;
  unsigned depth = 0;

  llvm::SmallVector<cir::LoadOp> loads;
  llvm::SmallVector<cir::StoreOp> stores;
  llvm::SmallVector<cir::CopyOp> copiesFrom, copiesInto;
  llvm::SmallVector<mlir::Operation *> markers;
  /// The ops of each block that change the slot: stores, copies into it, and
  /// the ops that hold one of those, in block order.
  llvm::DenseMap<mlir::Block *, llvm::SmallVector<mlir::Operation *, 2>> defOps;
  /// The regions that hold a store or a copy into the slot.
  llvm::SmallPtrSet<mlir::Region *, 8> storeRegions;

  llvm::DenseMap<mlir::Block *, Def> blockEntryDefs;
  llvm::DenseMap<mlir::Region *, Def> regionEntryDefs;
  llvm::DenseMap<mlir::Operation *, Def> exitDefs;
  std::deque<PhiNode> phis;

  /// The value at each load and at each copy out of the slot.
  llvm::SmallVector<std::pair<mlir::Operation *, Def>> reads;
  llvm::DenseMap<mlir::Operation *, Def> readDefs;

  // Materialization.
  mlir::Value defaultValue;
  llvm::DenseMap<mlir::Operation *, mlir::Value> copyLoads;
  /// The variables the slot holds, each with its expression and the
  /// location of its values.
  struct DebugVariable {
    mlir::Attribute variable;
    mlir::Attribute expression;
    mlir::Location loc;
  };
  llvm::SmallVector<DebugVariable, 1> debugVariables;
  /// The results of the ops given a new result, by the new op's results.
  llvm::DenseMap<mlir::Value, mlir::Value> replacedResults;
  llvm::SmallVector<mlir::Operation *> replacedOps;
  unsigned numBlockArguments = 0;
  unsigned numOpResults = 0;
};

/// Whether a join at the end of `op` can be a new result of `op`: the ops
/// whose yields pass their results.
static bool canTakeResult(mlir::Operation *op) {
  return mlir::isa<cir::IfOp, cir::ScopeOp, cir::TernaryOp>(op);
}

/// Makes a copy of `op` that has one more result, of `type`, and the same
/// operands, attributes, properties and regions, and gives the uses of
/// `op`'s results to the copy. `op` stays, with empty regions, for the
/// caller to erase. Returns the copy.
static mlir::Operation *addResult(mlir::Operation *op, mlir::Type type) {
  mlir::OperationState state(op->getLoc(), op->getName());
  state.addOperands(op->getOperands());
  for (mlir::NamedAttribute attr : op->getDiscardableAttrs())
    state.addAttribute(attr.getName(), attr.getValue());
  state.propertiesAttr = op->getPropertiesAsAttribute();
  state.addTypes(op->getResultTypes());
  state.addTypes(type);
  for (mlir::Region &region : op->getRegions())
    state.addRegion()->takeBody(region);
  mlir::OpBuilder builder(op);
  mlir::Operation *newOp = builder.create(state);
  for (auto [from, to] : llvm::zip(op->getResults(), newOp->getResults()))
    from.replaceAllUsesWith(to);
  return newOp;
}

/// The first op from `op` up to the slot's region whose control flow is not
/// modeled, or null.
mlir::Operation *SlotPromoter::findUnmodeledParent(mlir::Operation *op) {
  for (mlir::Operation *cur = op; cur->getParentRegion() != slotRegion;) {
    mlir::Region *region = cur->getParentRegion();
    mlir::Operation *parent = region->getParentOp();
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(parent)) {
      if (region != &scope.getScopeRegion())
        return parent;
    } else if (!mlir::isa<cir::IfOp, cir::TernaryOp, cir::LoopOpInterface,
                          cir::SwitchOp, cir::CaseOp, cir::TryOp,
                          cir::CleanupScopeOp, cir::CallOp, cir::DynamicCastOp,
                          cir::LocalStaticInitOp>(parent)) {
      return parent;
    }
    cur = parent;
  }
  return nullptr;
}

Refusal SlotPromoter::collectUses() {
  auto typeSize = dataLayout.getTypeSize(elemType);
  auto uses = slot.getUses(); // debug-uses: debug users become markers
  for (mlir::OpOperand &use : uses) {
    mlir::Operation *user = use.getOwner();
    if (user == ignoredUser)
      continue;
    auto refuse = [&](Refusal why) {
      refusalOp = user;
      return why;
    };
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (load.getIsVolatile() || load.getMemOrder() ||
          load.getType() != elemType)
        return refuse(Refusal::Use);
      loads.push_back(load);
    } else if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store.getAddr() != slot || store.getValue() == slot ||
          store.getIsVolatile() || store.getMemOrder() ||
          store.getValue().getType() != elemType)
        return refuse(Refusal::Use);
      stores.push_back(store);
    } else if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
      if (copy.getIsVolatile() || copy.getSrc() == copy.getDst())
        return refuse(Refusal::Use);
      auto other = copy.getSrc() == slot ? copy.getDst() : copy.getSrc();
      if (mlir::cast<cir::PointerType>(other.getType()).getPointee() !=
              elemType ||
          copy.getLength(dataLayout) != typeSize)
        return refuse(Refusal::Use);
      (copy.getSrc() == slot ? copiesFrom : copiesInto).push_back(copy);
    } else if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp,
                         cir::DebugDeclareOp, cir::DebugValueOp>(user)) {
      markers.push_back(user);
    } else {
      return refuse(Refusal::Use);
    }
    if (mlir::Operation *unmodeled = findUnmodeledParent(user)) {
      refusalOp = unmodeled;
      return Refusal::RegionOp;
    }
  }

  // The ops that change the slot, by block, and the regions holding them.
  auto addDef = [&](mlir::Operation *op) {
    for (mlir::Operation *cur = op;; cur = cur->getParentOp()) {
      auto &list = defOps[cur->getBlock()];
      if (!llvm::is_contained(list, cur))
        list.push_back(cur);
      storeRegions.insert(cur->getParentRegion());
      if (cur->getParentRegion() == slotRegion)
        break;
    }
  };
  for (cir::StoreOp store : stores)
    addDef(store);
  for (cir::CopyOp copy : copiesInto)
    addDef(copy);
  for (auto &[block, list] : defOps)
    llvm::sort(list, [](mlir::Operation *a, mlir::Operation *b) {
      return a->isBeforeInBlock(b);
    });
  return Refusal::None;
}

Def SlotPromoter::resolve(Def def) const {
  while (def.kind == Def::Phi && !def.getPhi()->replacement.isNone())
    def = def.getPhi()->replacement;
  return def;
}

/// Whether the value `def` stands for can be used anywhere in `region` that
/// it reaches.
bool SlotPromoter::isVisibleIn(Def def, mlir::Region *region) const {
  auto opVisible = [&](mlir::Operation *op) {
    // A result of `op` is visible after it in its region and the regions
    // below, not inside `op` itself.
    return op->getParentRegion()->isAncestor(region) &&
           !op->isAncestor(region->getParentOp());
  };
  switch (def.kind) {
  case Def::None:
    return false;
  case Def::Undef:
    return true;
  case Def::Val: {
    mlir::Value v = def.getValue();
    if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(v))
      return arg.getOwner()->getParent()->isAncestor(region);
    return opVisible(v.getDefiningOp());
  }
  case Def::CopyLoad:
    return opVisible(def.getCopy());
  case Def::Phi: {
    PhiNode *phi = def.getPhi();
    switch (phi->kind) {
    case PhiNode::BlockArg:
      return phi->block->getParent()->isAncestor(region);
    case PhiNode::OpResult:
      return opVisible(phi->op);
    case PhiNode::RegionArg:
      return phi->region->isAncestor(region);
    }
  }
  }
  llvm_unreachable("unknown def");
}

/// Whether `def` can stand for the join `phi`: whether it is visible where
/// the join is.
bool SlotPromoter::joinIsVisible(const PhiNode *phi, Def def) const {
  switch (phi->kind) {
  case PhiNode::BlockArg:
    return isVisibleIn(def, phi->block->getParent());
  case PhiNode::OpResult:
    return isVisibleIn(def, phi->op->getParentRegion());
  case PhiNode::RegionArg:
    return isVisibleIn(def, phi->region);
  }
  llvm_unreachable("unknown join");
}

Def SlotPromoter::tryRemoveTrivial(PhiNode *phi) {
  Def same;
  for (Incoming &in : phi->incoming) {
    Def def = resolve(in.def);
    if (def == Def::phi(phi) || def == same)
      continue;
    if (!same.isNone())
      return Def::phi(phi);
    same = def;
  }
  // No input: a join no path reaches.
  if (same.isNone())
    same = Def::undef();
  if (!joinIsVisible(phi, same))
    return Def::phi(phi);
  phi->replacement = same;
  for (PhiNode *user : phi->users)
    if (user != phi && user->replacement.isNone())
      tryRemoveTrivial(user);
  return same;
}

Def SlotPromoter::join(PhiNode *phi, llvm::ArrayRef<Incoming> preds) {
  for (const Incoming &in : preds) {
    if (in.def.isNone())
      return Def();
    Def def = resolve(in.def);
    if (def.kind == Def::Phi)
      def.getPhi()->users.push_back(phi);
    phi->incoming.push_back(in);
  }
  return tryRemoveTrivial(phi);
}

Def SlotPromoter::readBefore(mlir::Operation *op) {
  if (refusal != Refusal::None)
    return Def();
  // Braun et al.'s reads recurse once per join they cross; a slot whose reads
  // go deeper than this is left in memory rather than risk the stack.
  if (depth > 1024)
    return fail(Refusal::Depth, op);
  struct DepthGuard {
    unsigned &d;
    DepthGuard(unsigned &d) : d(d) { ++d; }
    ~DepthGuard() { --d; }
  } guard(depth);

  mlir::Block *block = op->getBlock();
  auto it = defOps.find(block);
  if (it != defOps.end()) {
    // The last op before `op` that changes the slot.
    auto &list = it->second;
    auto end = llvm::partition_point(
        list, [&](mlir::Operation *def) { return def->isBeforeInBlock(op); });
    if (end != list.begin()) {
      mlir::Operation *last = *std::prev(end);
      if (auto store = mlir::dyn_cast<cir::StoreOp>(last))
        return Def::value(store.getValue());
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(last))
        return Def::copyLoad(copy);
      return readExit(last);
    }
  }
  return readBlockEntry(block);
}

Def SlotPromoter::readBlockEntry(mlir::Block *block) {
  if (auto it = blockEntryDefs.find(block); it != blockEntryDefs.end())
    return resolve(it->second);
  mlir::Region *region = block->getParent();
  Def result;
  if (block == &region->front()) {
    result = region == slotRegion ? Def::undef() : readRegionEntry(region);
  } else {
    llvm::SmallVector<Incoming, 4> preds;
    for (auto it = block->pred_begin(), e = block->pred_end(); it != e; ++it) {
      mlir::Block *pred = *it;
      // Only branches that forward their operands to the successor's
      // arguments.
      mlir::Operation *branch = pred->getTerminator();
      if (!mlir::isa<cir::BrOp, cir::BrCondOp>(branch))
        return fail(Refusal::RegionOp, branch);
      Incoming in;
      in.from = branch;
      in.successor = it.getSuccessorIndex();
      preds.push_back(in);
    }
    phis.push_back(PhiNode{PhiNode::BlockArg});
    PhiNode *phi = &phis.back();
    phi->block = block;
    blockEntryDefs[block] = Def::phi(phi);
    for (Incoming &in : preds)
      in.def = readBefore(in.from);
    result = join(phi, preds);
  }
  if (result.isNone())
    return Def();
  blockEntryDefs[block] = result;
  return result;
}

/// The try region in which a call marked `cir.share_synthetic_cleanup` may
/// run the cleanup of `op`, a call or dynamic cast: the region of the `cir.try`
/// nearest around `op`, if it holds such a call. Null otherwise.
static mlir::Region *sharedCleanupRegion(mlir::Operation *op) {
  auto tryOp = op->getParentOfType<cir::TryOp>();
  if (!tryOp)
    return nullptr;
  mlir::Region &tryRegion = tryOp.getTryRegion();
  bool shared = false;
  tryRegion.walk([&](mlir::Operation *inner) {
    if (inner != op && inner->hasAttr("cir.share_synthetic_cleanup")) {
      shared = true;
      return mlir::WalkResult::interrupt();
    }
    return mlir::WalkResult::advance();
  });
  return shared ? &tryRegion : nullptr;
}

Def SlotPromoter::readExceptionalEntry(mlir::Operation *op,
                                       mlir::Region *protectedRegion) {
  // The handler is entered from whichever throwing op in the protected region
  // threw; the value there is the value at the op's entry only if nothing in
  // the region changes the slot.
  if (protectedRegion && storeRegions.contains(protectedRegion))
    return fail(Refusal::Exception, op);
  return readBefore(op);
}

Def SlotPromoter::readCaseEntry(cir::CaseOp caseOp) {
  auto switchOp = mlir::cast<cir::SwitchOp>(caseOp->getParentOp());
  // The switch enters the case directly, or the case before falls through
  // into it.
  llvm::SmallVector<Incoming, 4> preds;
  preds.push_back(Incoming{});
  // The case before, past any debug op (-g) between the cases, which
  // isFlatSwitch accepts.
  mlir::Operation *prev = caseOp->getPrevNode(); // debug-ops: skipped below
  while (prev && cir::isDebugOp(prev))
    prev = prev->getPrevNode(); // debug-ops: skipped
  if (prev) {
    llvm::SmallVector<mlir::Operation *, 2> yields;
    collectYields(mlir::cast<cir::CaseOp>(prev).getCaseRegion(), yields);
    for (mlir::Operation *yield : yields) {
      Incoming in;
      in.from = yield;
      preds.push_back(in);
    }
  }
  phis.push_back(PhiNode{PhiNode::RegionArg});
  PhiNode *phi = &phis.back();
  phi->region = &caseOp.getCaseRegion();
  regionEntryDefs[phi->region] = Def::phi(phi);
  for (Incoming &in : preds)
    in.def = in.from ? readBefore(in.from) : readBefore(switchOp);
  return join(phi, preds);
}

Def SlotPromoter::readLoopRegionEntry(cir::LoopOpInterface loop,
                                      mlir::Region *region) {
  mlir::Operation *loopOp = loop.getOperation();
  // A loop without a store of the slot leaves it as it found it.
  if (!llvm::any_of(loopOp->getRegions(),
                    [&](mlir::Region &r) { return storeRegions.contains(&r); }))
    return readBefore(loopOp);

  llvm::SmallVector<Incoming, 4> preds;
  auto addYields = [&](mlir::Region &from) {
    llvm::SmallVector<mlir::Operation *, 2> yields;
    collectYields(from, yields);
    for (mlir::Operation *yield : yields) {
      Incoming in;
      in.from = yield;
      preds.push_back(in);
    }
  };
  auto addContinues = [&] {
    auto it = info.continues.find(loopOp);
    if (it == info.continues.end())
      return;
    for (mlir::Operation *cont : it->second) {
      Incoming in;
      in.from = cont;
      in.carried = isDirectExit(cont, loopOp);
      preds.push_back(in);
    }
  };
  auto addCondition = [&] {
    Incoming in;
    in.from = loop.getCond().front().getTerminator();
    preds.push_back(in);
  };

  mlir::Region *step = loop.maybeGetStep();
  if (region == &loop.getEntry())
    preds.push_back(Incoming{});
  if (mlir::isa<cir::DoWhileOp>(loopOp)) {
    if (region == &loop.getBody()) {
      addCondition();
    } else {
      addYields(loop.getBody());
      addContinues();
    }
  } else if (region == &loop.getCond()) {
    if (step) {
      addYields(*step);
    } else {
      addYields(loop.getBody());
      addContinues();
    }
  } else if (region == &loop.getBody()) {
    addCondition();
  } else {
    assert(region == step && "a loop region");
    addYields(loop.getBody());
    addContinues();
  }

  phis.push_back(PhiNode{PhiNode::RegionArg});
  PhiNode *phi = &phis.back();
  phi->region = region;
  regionEntryDefs[region] = Def::phi(phi);
  for (Incoming &in : preds)
    in.def = in.from ? readBefore(in.from) : readBefore(loopOp);
  return join(phi, preds);
}

Def SlotPromoter::readRegionEntry(mlir::Region *region) {
  if (auto it = regionEntryDefs.find(region); it != regionEntryDefs.end())
    return resolve(it->second);
  mlir::Operation *op = region->getParentOp();
  Def result;
  if (mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp, cir::LocalStaticInitOp,
                cir::SwitchOp>(op)) {
    // Entered from the op's own entry only. (A scope's cleanup region never
    // gets here: findUnmodeledParent refused it.)
    result = readBefore(op);
  } else if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
    result = region == &tryOp.getTryRegion()
                 ? readBefore(op)
                 : readExceptionalEntry(op, &tryOp.getTryRegion());
  } else if (auto cleanupScope = mlir::dyn_cast<cir::CleanupScopeOp>(op)) {
    result = region == &cleanupScope.getBody()
                 ? readBefore(op)
                 : readExceptionalEntry(op, &cleanupScope.getBody());
  } else if (mlir::isa<cir::CallOp, cir::DynamicCastOp>(op)) {
    // The cleanup runs when the op itself throws, and, in a `cir.try` with a
    // call marked `cir.share_synthetic_cleanup`, when that call throws: it
    // shares the try's first cleanup (FlattenCFG gives them one landing pad).
    // The slot then has the value at whichever of them threw.
    result = readExceptionalEntry(op, sharedCleanupRegion(op));
  } else if (auto loop = mlir::dyn_cast<cir::LoopOpInterface>(op)) {
    result = readLoopRegionEntry(loop, region);
  } else if (auto caseOp = mlir::dyn_cast<cir::CaseOp>(op)) {
    result = readCaseEntry(caseOp);
  } else {
    return fail(Refusal::RegionOp, op);
  }
  if (result.isNone())
    return Def();
  regionEntryDefs[region] = result;
  return result;
}

Def SlotPromoter::readExit(mlir::Operation *op) {
  if (auto it = exitDefs.find(op); it != exitDefs.end())
    return resolve(it->second);

  // Stores in the cleanup of a throwing op are seen only by the handlers the
  // exception unwinds to; past the op the slot is what it was before it.
  if (mlir::isa<cir::CallOp, cir::DynamicCastOp>(op)) {
    Def result = readBefore(op);
    if (!result.isNone())
      exitDefs[op] = result;
    return result;
  }

  llvm::SmallVector<Incoming, 4> preds;
  auto addYields = [&](mlir::Region &region) {
    llvm::SmallVector<mlir::Operation *, 2> yields;
    collectYields(region, yields);
    for (mlir::Operation *yield : yields) {
      Incoming in;
      in.from = yield;
      preds.push_back(in);
    }
  };
  auto addBreaks = [&] {
    auto it = info.breaks.find(op);
    if (it == info.breaks.end())
      return;
    for (mlir::Operation *brk : it->second) {
      Incoming in;
      in.from = brk;
      in.carried = isDirectExit(brk, op);
      preds.push_back(in);
    }
  };
  auto addSkip = [&] { preds.push_back(Incoming{}); };

  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
    if (!scope.getCleanupRegion().empty())
      return fail(Refusal::RegionOp, op);
    addYields(scope.getScopeRegion());
  } else if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
    addYields(ifOp.getThenRegion());
    if (ifOp.getElseRegion().empty())
      addSkip();
    else
      addYields(ifOp.getElseRegion());
  } else if (auto ternary = mlir::dyn_cast<cir::TernaryOp>(op)) {
    addYields(ternary.getTrueRegion());
    addYields(ternary.getFalseRegion());
  } else if (auto init = mlir::dyn_cast<cir::LocalStaticInitOp>(op)) {
    addSkip();
    addYields(init.getInit());
  } else if (auto loop = mlir::dyn_cast<cir::LoopOpInterface>(op)) {
    Incoming in;
    in.from = loop.getCond().front().getTerminator();
    preds.push_back(in);
    addBreaks();
  } else if (auto switchOp = mlir::dyn_cast<cir::SwitchOp>(op)) {
    llvm::SmallVector<cir::CaseOp> cases;
    for (mlir::Operation &nested : switchOp.getBody().front())
      if (auto caseOp = mlir::dyn_cast<cir::CaseOp>(nested))
        cases.push_back(caseOp);
    if (llvm::none_of(cases, [](cir::CaseOp c) {
          return c.getKind() == cir::CaseOpKind::Default;
        }))
      addSkip();
    if (!cases.empty())
      addYields(cases.back().getCaseRegion());
    addBreaks();
  } else if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
    // A handler ended by cir.resume unwinds further instead.
    addYields(tryOp.getTryRegion());
    for (mlir::Region &handler : tryOp.getHandlerRegions())
      addYields(handler);
  } else if (auto cleanupScope = mlir::dyn_cast<cir::CleanupScopeOp>(op)) {
    // The cleanup region runs only while unwinding.
    addYields(cleanupScope.getBody());
  } else {
    return fail(Refusal::RegionOp, op);
  }

  phis.push_back(PhiNode{PhiNode::OpResult});
  PhiNode *phi = &phis.back();
  phi->op = op;
  exitDefs[op] = Def::phi(phi);
  for (Incoming &in : preds)
    in.def = in.from ? readBefore(in.from) : readBefore(op);
  Def result = join(phi, preds);
  if (result.isNone())
    return Def();
  exitDefs[op] = result;
  return result;
}

Refusal SlotPromoter::analyze() {
  if (Refusal why = collectUses(); why != Refusal::None)
    return why;
  for (cir::LoadOp load : loads)
    reads.push_back({load, readBefore(load)});
  for (cir::CopyOp copy : copiesFrom)
    reads.push_back({copy, readBefore(copy)});
  if (refusal != Refusal::None)
    return refusal;

  // Every join the reads end up at must be one this pass makes.
  llvm::SmallVector<PhiNode *> worklist;
  llvm::SmallPtrSet<PhiNode *, 8> seen;
  for (auto &[op, def] : reads) {
    def = resolve(def);
    readDefs[op] = def;
    if (def.kind == Def::Phi && seen.insert(def.getPhi()).second)
      worklist.push_back(def.getPhi());
  }
  while (!worklist.empty()) {
    PhiNode *phi = worklist.pop_back_val();
    for (Incoming &in : phi->incoming) {
      if (!in.carried) {
        refusalOp = in.from;
        return Refusal::MultiLevelExit;
      }
      Def def = resolve(in.def);
      if (def.kind == Def::Phi && seen.insert(def.getPhi()).second)
        worklist.push_back(def.getPhi());
    }
    switch (phi->kind) {
    case PhiNode::BlockArg:
      break;
    case PhiNode::OpResult:
      if (opResults && canTakeResult(phi->op))
        break;
      refusalOp = phi->op;
      return Refusal::ExitValue;
    case PhiNode::RegionArg:
      refusalOp = phi->region->getParentOp();
      return mlir::isa<cir::CaseOp>(refusalOp) ? Refusal::CaseEntry
                                               : Refusal::LoopCarried;
    }
  }
  return Refusal::None;
}

void SlotPromoter::emitDebugValue(mlir::OpBuilder &builder, mlir::Value value) {
  for (const DebugVariable &debug : debugVariables)
    cir::DebugValueOp::create(builder, debug.loc, value, debug.variable,
                              debug.expression);
}

mlir::Value SlotPromoter::materialize(Def def) {
  def = resolve(def);
  switch (def.kind) {
  case Def::None:
    llvm_unreachable("materializing an unknown value");
  case Def::Undef:
    if (!defaultValue) {
      mlir::OpBuilder builder(alloca->getBlock(), alloca->getBlock()->begin());
      defaultValue = cir::ConstantOp::create(builder, alloca.getLoc(),
                                             cir::UndefAttr::get(elemType));
    }
    return defaultValue;
  case Def::Val: {
    // A result of an op that took a new result is now the copy's.
    mlir::Value value = def.getValue();
    for (auto it = replacedResults.find(value); it != replacedResults.end();
         it = replacedResults.find(value))
      value = it->second;
    // A store of a value loaded from the slot itself stores what the load
    // read, and the load goes away.
    if (auto load = value.getDefiningOp<cir::LoadOp>())
      if (auto it = readDefs.find(load); it != readDefs.end())
        return materialize(it->second);
    return value;
  }
  case Def::CopyLoad: {
    cir::CopyOp copy = def.getCopy();
    mlir::Value &loaded = copyLoads[copy];
    if (!loaded) {
      mlir::OpBuilder builder(copy);
      loaded = cir::LoadOp::create(
          builder, copy.getLoc(), elemType, copy.getSrc(), /*isDeref=*/false,
          /*is_volatile=*/false,
          /*is_nontemporal=*/false, copy.getSrcAlignmentAttr(),
          cir::SyncScopeKindAttr(), cir::MemOrderAttr(), cir::TBAAAttr());
      emitDebugValue(builder, loaded);
    }
    return loaded;
  }
  case Def::Phi:
    assert(def.getPhi()->materialized && "a join without its value");
    return def.getPhi()->materialized;
  }
  llvm_unreachable("unknown def");
}

void SlotPromoter::promote() {
  // Every variable the slot holds, as DeclareRecordedLocals would declare
  // them, and each declaration on it. A value is the variable only where its
  // expression selects no more than a fragment of the slot's bytes: one that
  // reads through the slot (a reference binding's DW_OP_deref) or offsets
  // into it (a structured binding's DW_OP_plus_uconst) gets no value.
  auto addVariable = [&](mlir::Attribute variable, mlir::Attribute expression,
                         mlir::Location loc) {
    if (!variable)
      return;
    auto known =
        mlir::dyn_cast_or_null<mlir::LLVM::DIExpressionAttr>(expression);
    if (known)
      for (mlir::LLVM::DIExpressionElemAttr element : known.getOperations())
        if (element.getOpcode() != llvm::dwarf::DW_OP_LLVM_fragment)
          return;
    // A variable smaller than the slot, at its start (a structured binding's
    // first): the slot's value is not it.
    if (!known || known.getOperations().empty())
      if (uint64_t size = variableSizeInBits(variable);
          size && size < dataLayout.getTypeSizeInBits(elemType))
        return;
    if (llvm::any_of(debugVariables, [&](const DebugVariable &debug) {
          return debug.variable == variable;
        }))
      return;
    debugVariables.push_back({variable, expression, loc});
  };
  if (!hasCallSite(alloca.getLoc())) {
    if (auto loc =
            alloca->getAttrOfType<mlir::LocationAttr>("cir.debug_local_loc"))
      addVariable(alloca->getAttr("cir.debug_local"),
                  alloca->getAttr("cir.debug_local_expr"), loc);
    if (auto more =
            alloca->getAttrOfType<mlir::ArrayAttr>("cir.debug_more_locals"))
      for (auto entry : more.getAsRange<mlir::ArrayAttr>())
        if (auto loc = mlir::dyn_cast<mlir::LocationAttr>(entry[1]))
          addVariable(entry[0],
                      mlir::isa<mlir::UnitAttr>(entry[2]) ? mlir::Attribute()
                                                          : entry[2],
                      loc);
  }
  // The markers are in use-list order, the last made first.
  for (mlir::Operation *marker : llvm::reverse(markers))
    if (auto declare = mlir::dyn_cast<cir::DebugDeclareOp>(marker))
      addVariable(declare.getVarInfo(), declare.getLocationExprAttr(),
                  declare.getLoc());

  // New block arguments first, so that every join has its value before any
  // input refers to it.
  llvm::SmallVector<PhiNode *> joins;
  llvm::SmallPtrSet<PhiNode *, 8> seen;
  llvm::SmallVector<PhiNode *> worklist;
  for (auto &[op, def] : reads)
    if (def.kind == Def::Phi && seen.insert(def.getPhi()).second)
      worklist.push_back(def.getPhi());
  while (!worklist.empty()) {
    PhiNode *phi = worklist.pop_back_val();
    joins.push_back(phi);
    for (Incoming &in : phi->incoming) {
      Def def = resolve(in.def);
      if (def.kind == Def::Phi && seen.insert(def.getPhi()).second)
        worklist.push_back(def.getPhi());
    }
  }
  for (PhiNode *phi : joins) {
    if (phi->kind == PhiNode::BlockArg) {
      phi->materialized = phi->block->addArgument(elemType, alloca.getLoc());
      mlir::OpBuilder builder(phi->block, phi->block->begin());
      emitDebugValue(builder, phi->materialized);
      ++numBlockArguments;
      continue;
    }
    assert(phi->kind == PhiNode::OpResult && canTakeResult(phi->op) &&
           "only block arguments and results of if, scope and ternary");
    mlir::Operation *oldOp = phi->op;
    llvm::SmallVector<mlir::Value> oldResults(oldOp->getResults());
    mlir::Operation *newOp = addResult(oldOp, elemType);
    for (auto [from, to] : llvm::zip(oldResults, newOp->getResults()))
      replacedResults[from] = to;
    // Erased at the end, so that no new op takes its place in memory while
    // `replacedResults` names its results.
    replacedOps.push_back(oldOp);
    phi->op = newOp;
    phi->materialized = newOp->getResults().back();
    mlir::OpBuilder builder(newOp->getContext());
    builder.setInsertionPointAfter(newOp);
    emitDebugValue(builder, phi->materialized);
    ++numOpResults;
  }
  for (PhiNode *phi : joins) {
    for (Incoming &in : phi->incoming) {
      mlir::Value value = materialize(in.def);
      if (phi->kind == PhiNode::BlockArg) {
        mlir::cast<mlir::BranchOpInterface>(in.from)
            .getSuccessorOperands(in.successor)
            .append(value);
      } else if (in.from) {
        mlir::cast<cir::YieldOp>(in.from).getArgsMutable().append(value);
      } else {
        // An if without an else passes the value from before it: the else
        // region it now needs yields it.
        auto ifOp = mlir::cast<cir::IfOp>(phi->op);
        assert(ifOp.getElseRegion().empty() && "a skip edge past an else");
        mlir::Block *block = new mlir::Block();
        ifOp.getElseRegion().push_back(block);
        mlir::OpBuilder builder(block, block->end());
        cir::YieldOp::create(builder, ifOp.getLoc(), mlir::ValueRange(value));
      }
    }
  }

  // The variables take each stored value where it is stored.
  if (!debugVariables.empty()) {
    for (cir::StoreOp store : stores) {
      mlir::OpBuilder builder(store);
      builder.setInsertionPointAfter(store);
      emitDebugValue(builder, store.getValue());
    }
  }

  for (auto &[op, def] : reads) {
    mlir::Value value = materialize(def);
    if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
      load.getResult().replaceAllUsesWith(value);
      continue;
    }
    auto copy = mlir::cast<cir::CopyOp>(op);
    mlir::OpBuilder builder(copy);
    cir::StoreOp::create(builder, copy.getLoc(), value, copy.getDst(),
                         /*isVolatile=*/false, /*is_nontemporal=*/false,
                         copy.getDstAlignmentAttr(), cir::SyncScopeKindAttr(),
                         cir::MemOrderAttr(), cir::TBAAAttr());
  }

  for (auto &[op, def] : reads)
    op->erase();
  for (cir::StoreOp store : stores)
    store->erase();
  for (cir::CopyOp copy : copiesInto)
    copy->erase();
  for (mlir::Operation *marker : markers) {
    // A pointer variable that held the slot's address is optimized out from
    // here: its record stays, with a poison value.
    // The poison goes at the start of the function, out of the code that
    // region-shape checks look at.
    if (auto debugValue = mlir::dyn_cast<cir::DebugValueOp>(marker)) {
      debugValue.getValueMutable().assign(
          cir::poisonAtEntry(debugValue, slot.getType()));
      continue;
    }
    marker->erase();
  }
  for (mlir::Operation *op : replacedOps) {
    assert(op->use_empty() && // debug-uses: RAUW moved debug uses too
           "a replaced op keeps a use");
    op->erase();
  }
  assert(slot.use_empty() && // debug-uses: markers were rewritten too
         "a promoted slot keeps a use");
  alloca->erase();
  if (defaultValue && cir::hasNoNonDebugUses(defaultValue))
    cir::eraseWithDebugUses(defaultValue.getDefiningOp());
}

} // namespace

//===----------------------------------------------------------------------===//
// Entry points
//===----------------------------------------------------------------------===//

const char *cir::PromoteStructuredLocalsCounts::getRefusalName(Refusal why) {
  switch (why) {
  case Refusal::None:
    return "promoted";
  case Refusal::Type:
    return "type";
  case Refusal::Placement:
    return "placement";
  case Refusal::Use:
    return "use";
  case Refusal::RegionOp:
    return "region-op";
  case Refusal::ExitValue:
    return "exit-value";
  case Refusal::LoopCarried:
    return "loop-carried";
  case Refusal::CaseEntry:
    return "case-entry";
  case Refusal::MultiLevelExit:
    return "multi-level-exit";
  case Refusal::Exception:
    return "exception";
  case Refusal::Depth:
    return "depth";
  case Refusal::Function:
    return "function";
  case Refusal::NumRefusals:
    break;
  }
  llvm_unreachable("unknown refusal");
}

/// Why `alloca` is not a candidate at all, or Refusal::None.
static Refusal
getCandidateRefusal(cir::AllocaOp alloca,
                    const PromoteStructuredLocalsOptions &options) {
  if (alloca.getDynAllocSize())
    return Refusal::Placement;
  // The slot's region must start a fresh slot each time it is entered, and
  // the alloca must be in its entry block, so that an undefined value at the
  // region's entry is right.
  mlir::Operation *owner = alloca->getParentOp();
  if (!owner->hasTrait<mlir::OpTrait::AutomaticAllocationScope>() ||
      alloca->getBlock() != &alloca->getParentRegion()->front())
    return Refusal::Placement;
  if (options.abiSafeTypesOnly) {
    if (!isPromotedBeforeABI(alloca.getAllocaType()) ||
        holdsConvertedArgument(alloca) || feedsCoercedAddress(alloca))
      return Refusal::Type;
  } else if (alloca.getPromotableSlots().empty()) {
    return Refusal::Type;
  }
  return Refusal::None;
}

namespace {
/// A zero fill of -ftrivial-auto-var-init that CIRGen writes with a memset,
/// and the store of the zero value that stands for it while the slot is
/// analyzed.
struct ZeroFill {
  cir::StoreOp store;
  mlir::Operation *memset = nullptr;
  mlir::Operation *cast = nullptr;
};
} // namespace

/// Adds, just before the zero fill that a memset writes into `alloca`, a
/// store of the zero value of the local's type, as CIRGen writes the fill of
/// a scalar. Empty when `alloca` has no such fill.
static std::optional<ZeroFill> addZeroFillStore(cir::AllocaOp alloca) {
  auto uses = alloca->getUses(); // debug-uses: only the fill counts
  for (mlir::OpOperand &use : uses) {
    cir::AutoVarInitWrite fill = cir::getAutoVarInit(use);
    if (!fill || !fill.isMemSet() || fill.fillByte != 0)
      continue;
    cir::CIRBaseBuilderTy builder(*alloca.getContext());
    builder.setInsertionPoint(fill.write);
    mlir::Location loc = fill.write->getLoc();
    mlir::Value zero = builder.getConstant(
        loc, builder.getZeroInitAttr(alloca.getAllocaType()));
    auto store = cir::StoreOp::create(
        builder, loc, zero, alloca.getResult(), /*isVolatile=*/false,
        /*is_nontemporal=*/false,
        fill.write->getAttrOfType<mlir::IntegerAttr>("cir.dst_align"),
        cir::SyncScopeKindAttr(), cir::MemOrderAttr(), cir::TBAAAttr());
    store->setAttr("cir.auto_init", mlir::UnitAttr::get(alloca.getContext()));
    return ZeroFill{store, fill.write, fill.cast};
  }
  return std::nullopt;
}

// Defined here, not as cir::promoteStructuredLocals, so that its calls find
// this file's helpers rather than namesakes in namespace cir.
static void promoteFunction(cir::FuncOp func,
                            const PromoteStructuredLocalsOptions &options,
                            PromoteStructuredLocalsCounts *counts) {
  if (func.isDeclaration())
    return;
  auto count = [&](Refusal why, uint64_t n = 1) {
    if (counts)
      counts->slots[static_cast<unsigned>(why)] += n;
  };
  llvm::SmallVector<cir::AllocaOp> allocas;
  func.walk([&](cir::AllocaOp alloca) { allocas.push_back(alloca); });
  if (allocas.empty())
    return;
  bool bitIntABI =
      options.abiSafeTypesOnly &&
      (func->hasAttr("cir.bitint_args") || func->hasAttr("cir.ret.bitint"));
  // A coroutine's locals that live across a suspend are its frame's, which
  // the coroutine lowering lays out from the slots.
  mlir::Operation *unmodeled = bitIntABI || func.getCoroutine()
                                   ? func.getOperation()
                                   : cir::findUnmodeledControlFlow(func);
  if (unmodeled) {
    count(Refusal::Function, allocas.size());
    if (options.remarks)
      func.emitRemark("not promoted: function at ") << unmodeled->getName();
    return;
  }

  mlir::DataLayout dataLayout = mlir::DataLayout::closest(func.getOperation());
  llvm::SmallVector<cir::AllocaOp> worklist;
  for (cir::AllocaOp alloca : allocas) {
    Refusal why = getCandidateRefusal(alloca, options);
    if (why == Refusal::None)
      worklist.push_back(alloca);
    else
      count(why);
  }
  if (worklist.empty())
    return;
  // With -cir-structured-mem2reg-auto-var-init, a store of the zero value
  // stands for the zero fill that a memset writes into a scalar, and the
  // analysis does not see the memset's bitcast. The memset goes only with a
  // promoted slot. A record, an array or a vector keeps its memset: as a
  // value, it may reach memory later through a store that writes only its
  // members, not its padding.
  llvm::DenseMap<mlir::Operation *, ZeroFill> zeroFills;
  if (clAutoVarInit)
    for (cir::AllocaOp alloca : worklist)
      if (isPromotedBeforeABI(alloca.getAllocaType()))
        if (std::optional<ZeroFill> fill = addZeroFillStore(alloca))
          zeroFills[alloca] = *fill;
  // Promotion adds block arguments and erases loads and stores; the breaks
  // and continues stay where they are.
  FunctionInfo info(func);
  // Promoting one slot can make another promotable: a slot that held its
  // address is gone. So the slots are tried again until none is promoted.
  llvm::DenseMap<mlir::Operation *, std::pair<Refusal, std::string>>
      lastRefusal;
  bool changed = true;
  while (changed && !worklist.empty()) {
    changed = false;
    llvm::SmallVector<cir::AllocaOp> remaining;
    for (cir::AllocaOp alloca : worklist) {
      SlotPromoter promoter(alloca, info, dataLayout, options.opResults);
      auto fill = zeroFills.find(alloca);
      if (fill != zeroFills.end())
        promoter.ignoreUser(fill->second.cast);
      Refusal why = promoter.analyze();
      if (why != Refusal::None) {
        std::string at;
        if (options.remarks && promoter.getRefusalOp())
          at = promoter.getRefusalOp()->getName().getStringRef().str();
        lastRefusal[alloca] = {why, std::move(at)};
        remaining.push_back(alloca);
        continue;
      }
      if (fill != zeroFills.end()) {
        fill->second.memset->erase();
        cir::eraseWithDebugUses(fill->second.cast);
        zeroFills.erase(fill);
        if (counts)
          ++counts->autoVarInitFills;
      }
      promoter.promote();
      if (counts) {
        counts->newBlockArguments += promoter.getNumBlockArguments();
        counts->newOpResults += promoter.getNumOpResults();
      }
      count(Refusal::None);
      changed = true;
    }
    worklist = std::move(remaining);
  }
  // A slot left in memory keeps its memset.
  for (auto &[alloca, fill] : zeroFills) {
    mlir::Value zero = fill.store.getValue();
    fill.store.erase();
    if (cir::hasNoNonDebugUses(zero))
      cir::eraseWithDebugUses(zero.getDefiningOp());
  }
  for (cir::AllocaOp alloca : worklist) {
    auto &[why, at] = lastRefusal[alloca];
    count(why);
    if (options.remarks) {
      auto diag = alloca.emitRemark("'")
                  << alloca.getName() << "' not promoted: "
                  << PromoteStructuredLocalsCounts::getRefusalName(why);
      if (!at.empty())
        diag << " at " << at;
    }
  }
}

namespace {

/// Whether `op` runs after `store` whenever it runs: the block that holds
/// `store` holds an ancestor of `op` at a later point. The stored value is
/// then defined at `op`.
bool runsAfterInBlock(mlir::Operation *op, mlir::Operation *store) {
  mlir::Operation *ancestor = store->getBlock()->findAncestorOpInBlock(*op);
  return ancestor && ancestor != store && store->isBeforeInBlock(ancestor);
}

bool hasUnstructuredFlow(cir::FuncOp func) {
  if (func.getCoroutine())
    return true;
  return func
      .walk([](mlir::Operation *op) {
        return mlir::isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp,
                         cir::BlockAddressOp>(op)
                   ? mlir::WalkResult::interrupt()
                   : mlir::WalkResult::advance();
      })
      .wasInterrupted();
}

/// The zero of `type`, or null if it has none.
mlir::TypedAttr getZeroOf(mlir::Type type) {
  if (mlir::isa<cir::IntType>(type))
    return cir::IntAttr::get(type, 0);
  if (mlir::isa<cir::BoolType>(type))
    return cir::BoolAttr::get(type.getContext(), false);
  if (cir::isAnyFloatingPointType(type))
    return cir::FPAttr::getZero(type);
  if (mlir::isa<cir::PointerType>(type))
    return cir::ConstPtrAttr::get(type, int64_t(0));
  if (mlir::isa<cir::RecordType, cir::ArrayType, cir::ComplexType,
                cir::VectorType>(type))
    return cir::ZeroAttr::get(type);
  return {};
}

/// Whether `fill`, the auto-init fill of a record local, sets every byte of
/// it to zero.
bool isZeroFill(const cir::AutoVarInitWrite &fill) {
  if (fill.isMemSet())
    return fill.fillByte == 0;
  auto constant = fill.value.getDefiningOp<cir::ConstantOp>();
  return constant && mlir::isa<cir::ZeroAttr>(constant.getValue());
}

/// Erases `fill`, the bitcast and debug uses its memset writes through, and
/// the constants only it used.
void eraseFill(const cir::AutoVarInitWrite &fill) {
  llvm::SetVector<mlir::Operation *> constants;
  for (mlir::Value operand : fill.write->getOperands())
    if (auto constant = operand.getDefiningOp<cir::ConstantOp>())
      constants.insert(constant);
  fill.write->erase();
  if (fill.cast) {
    for (mlir::Operation *user : llvm::make_early_inc_range(
             fill.cast->getUsers())) // debug-uses: dropped with the local
      user->erase();
    fill.cast->erase();
  }
  for (mlir::Operation *constant : constants)
    if (constant->use_empty()) // debug-uses: a debug op keeps the constant
      constant->erase();
}

mlir::Value addressRoot(mlir::Value address);
bool mayWriteBetween(mlir::Operation *from, mlir::Operation *to,
                     mlir::Value root);

/// Forwards the store into the record local `slot` to its readers and drops
/// the local, if its address has one whole, non-volatile, non-atomic store
/// and otherwise only whole loads, member addresses that only loads use,
/// copies out of it, lifetime markers and debug uses, and every reader runs
/// after the store. Returns whether it did.
///
/// With `readFill`, the address may also have one auto-init fill
/// (cir::getAutoVarInit), which is the local's initial value. The store must
/// then run after the fill, in the fill's block. A reader that runs after
/// the store in the store's block reads the stored value; one whose ancestor
/// in the fill's block runs after the fill and before the store's ancestor
/// there reads the fill, and the fill must be zero; any other reader keeps
/// the local, so each reader reads one value on every path. A local in a
/// loop body is filled again each iteration at its declaration, and a reader
/// that a jump can reach without passing the declaration has no ancestor in
/// the fill's block. Without a store, every reader reads the fill. Sets
/// `withFill` when the local had a fill.
///
/// Unions stay: `cir.extract_member` does not read one. So does a local that
/// holds a block argument: CallConvLowering coerces a record argument through
/// the slot its entry block stores it into. A call's record result is
/// forwarded only to member loads: CallConvLowering passes the address a
/// call's result is stored to as the call's return slot, and a whole value
/// that reaches a store, a copy, a return or another call's argument (which
/// the structured inliner turns into a store into the callee's parameter
/// slot) could make it pick an address defined after the call or one the
/// callee can see.
bool forwardRecordStore(cir::AllocaOp slot, bool readFill, bool &withFill) {
  withFill = false;
  auto recordType = mlir::dyn_cast<cir::RecordType>(slot.getAllocaType());
  if (!recordType || recordType.isUnion())
    return false;
  cir::StoreOp store;
  cir::AutoVarInitWrite fill;
  llvm::SmallVector<mlir::Operation *> readers;
  llvm::SetVector<mlir::Operation *> markers;
  llvm::SmallVector<cir::GetMemberOp> members;
  // Debug uses are dropped with the local.
  for (mlir::OpOperand &use : slot.getResult().getUses()) { // debug-uses: ok
    mlir::Operation *user = use.getOwner();
    if (cir::isDebugOp(user) ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) {
      markers.insert(user);
      continue;
    }
    if (readFill) {
      if (cir::AutoVarInitWrite write = cir::getAutoVarInit(use)) {
        if (fill)
          return false;
        fill = write;
        continue;
      }
    }
    if (auto s = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store || s.getValue() == slot.getResult() || s.getIsVolatile() ||
          s.getMemOrder())
        return false;
      store = s;
      continue;
    }
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (load.getIsVolatile() || load.getMemOrder())
        return false;
      readers.push_back(user);
      continue;
    }
    if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
      if (copy.getSrc() != slot.getResult() ||
          copy.getDst() == slot.getResult() || copy.getIsVolatile() ||
          copy.getDst().getType() != slot.getResult().getType())
        return false;
      readers.push_back(user);
      continue;
    }
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(user)) {
      for (mlir::Operation *memberUser :
           member->getUsers()) { // debug-uses: dropped as markers
        if (cir::isDebugOp(memberUser)) {
          markers.insert(memberUser);
          continue;
        }
        auto load = mlir::dyn_cast<cir::LoadOp>(memberUser);
        if (!load || load.getIsVolatile() || load.getMemOrder())
          return false;
        readers.push_back(memberUser);
      }
      members.push_back(member);
      continue;
    }
    return false;
  }
  if (!store && !fill)
    return false;
  if (store) {
    if (store.getValue().getType() != slot.getAllocaType())
      return false;
    mlir::Value stored = store.getValue();
    while (auto cast = stored.getDefiningOp<cir::CastOp>())
      stored = cast.getSrc();
    if (mlir::isa<mlir::BlockArgument>(stored))
      return false;
  }
  // The store's ancestor in the fill's block, which must run after the fill.
  mlir::Operation *storeAnchor = nullptr;
  if (fill && store) {
    storeAnchor = fill.write->getBlock()->findAncestorOpInBlock(*store);
    if (!storeAnchor || !fill.write->isBeforeInBlock(storeAnchor))
      return false;
  }
  llvm::SmallVector<mlir::Operation *> storedReaders;
  llvm::SmallVector<mlir::Operation *> fillReaders;
  for (mlir::Operation *reader : readers) {
    if (store && runsAfterInBlock(reader, store)) {
      storedReaders.push_back(reader);
      continue;
    }
    if (!fill)
      return false;
    mlir::Operation *anchor =
        fill.write->getBlock()->findAncestorOpInBlock(*reader);
    if (!anchor || !fill.write->isBeforeInBlock(anchor) ||
        (storeAnchor && !anchor->isBeforeInBlock(storeAnchor)))
      return false;
    fillReaders.push_back(reader);
  }
  if (!fillReaders.empty()) {
    if (!isZeroFill(fill))
      return false;
    for (mlir::Operation *reader : fillReaders)
      if (auto load = mlir::dyn_cast<cir::LoadOp>(reader);
          load && !getZeroOf(load.getType()))
        return false;
  }
  if (store && mlir::isa_and_nonnull<cir::CallOp, cir::TryCallOp>(
                   store.getValue().getDefiningOp()))
    for (mlir::Operation *reader : storedReaders) {
      auto load = mlir::dyn_cast<cir::LoadOp>(reader);
      if (!load || load.getAddr() == slot.getResult())
        return false;
    }
  // CallConvLowering coerces a by-value record that is a load by loading
  // again from the load's address where the record is used (`findAddr`), as
  // a call's argument or a return. A stored value that is a load therefore
  // forwards only if nothing between the load and each whole reader, and
  // each use of a whole load, may write memory, as forward-copies-whole
  // requires of a copy's source. A whole reader is a copy out, a whole load,
  // or a member read of record, array or member function pointer type. The
  // first two: record copies (-clangir-record-copies) turn the member's
  // extract into a load of the member through the load's address. The last:
  // CallConvLowering loads a member function pointer again where it is used
  // and never stores it there first (isMovedLoadKeptByCallConvLowering). A
  // member read of another scalar is not loaded again and may cross a write.
  if (store) {
    mlir::Value stored = store.getValue();
    while (auto cast = stored.getDefiningOp<cir::CastOp>())
      stored = cast.getSrc();
    if (auto source = stored.getDefiningOp<cir::LoadOp>()) {
      // The store itself writes only the local, which goes.
      mlir::Value root = addressRoot(source.getAddr());
      bool checked = false;
      for (mlir::Operation *reader : storedReaders) {
        auto load = mlir::dyn_cast<cir::LoadOp>(reader);
        if (load && load.getAddr() != slot.getResult() &&
            !mlir::isa<cir::RecordType, cir::ArrayType>(load.getType()) &&
            cir::isMovedLoadKeptByCallConvLowering(load.getType()))
          continue;
        if (!checked && mayWriteBetween(source, store, root))
          return false;
        checked = true;
        if (mayWriteBetween(store, reader, root))
          return false;
        if (load)
          for (mlir::Operation *user : load->getUsers()) // debug-uses: skipped
            if (!cir::isDebugOp(user) && mayWriteBetween(store, user, root))
              return false;
      }
    }
  }
  auto replaceReader = [&](mlir::Operation *reader, mlir::Value value) {
    mlir::OpBuilder builder(reader);
    if (auto copy = mlir::dyn_cast<cir::CopyOp>(reader)) {
      if (!value) {
        // A copy of the fill writes every byte of the destination, padding
        // included; a store of #cir.zero writes only the members.
        mlir::Location loc = copy.getLoc();
        mlir::MLIRContext *context = copy.getContext();
        auto voidPtr = cir::PointerType::get(
            cir::VoidType::get(context),
            mlir::cast<cir::PointerType>(copy.getDst().getType())
                .getAddrSpace());
        mlir::Value dst = cir::CastOp::create(
            builder, loc, voidPtr, cir::CastKind::bitcast, copy.getDst());
        auto u64 = cir::IntType::get(context, 64, /*isSigned=*/false);
        auto s32 = cir::IntType::get(context, 32, /*isSigned=*/true);
        mlir::Value len = cir::ConstantOp::create(
            builder, loc,
            cir::IntAttr::get(
                u64, mlir::DataLayout::closest(copy).getTypeSize(recordType)));
        mlir::Value zero =
            cir::ConstantOp::create(builder, loc, cir::IntAttr::get(s32, 0));
        auto memset = cir::MemSetOp::create(builder, loc, dst, zero, len);
        uint64_t align = copy.getDstAlignment().value_or(
            mlir::DataLayout::closest(copy).getTypeABIAlignment(recordType));
        memset->setAttr("cir.dst_align", builder.getI64IntegerAttr(align));
        copy.erase();
        return;
      }
      cir::StoreOp::create(builder, copy.getLoc(), value, copy.getDst(),
                           /*isVolatile=*/false, /*is_nontemporal=*/false,
                           copy.getDstAlignmentAttr(), cir::SyncScopeKindAttr(),
                           cir::MemOrderAttr(), cir::TBAAAttr());
      copy.erase();
      return;
    }
    auto load = mlir::cast<cir::LoadOp>(reader);
    mlir::Value replacement;
    if (!value)
      replacement = cir::ConstantOp::create(builder, load.getLoc(),
                                            getZeroOf(load.getType()));
    else if (auto member = load.getAddr().getDefiningOp<cir::GetMemberOp>())
      replacement = cir::ExtractMemberOp::create(
          builder, load.getLoc(), load.getType(), value, member.getIndex());
    else
      replacement = value;
    load.getResult().replaceAllUsesWith(replacement);
    load.erase();
  };
  for (mlir::Operation *reader : storedReaders)
    replaceReader(reader, store.getValue());
  for (mlir::Operation *reader : fillReaders)
    replaceReader(reader, mlir::Value());
  for (mlir::Operation *marker : markers)
    marker->erase();
  for (cir::GetMemberOp member : members)
    member.erase();
  if (store)
    store.erase();
  if (fill) {
    eraseFill(fill);
    withFill = true;
  }
  slot.erase();
  return true;
}

/// Whether a `cir.scope` in `func` has a cleanup region with ops in it.
static bool hasScopeCleanup(cir::FuncOp func) {
  return func
      .walk([](cir::ScopeOp scope) {
        return scope.getCleanupRegion().empty() ? mlir::WalkResult::advance()
                                                : mlir::WalkResult::interrupt();
      })
      .wasInterrupted();
}

/// Forwards record stores until no local changes: a copy into another local
/// becomes a whole store there, which can forward in turn. Adds to
/// `withFill` the forwarded locals whose auto-init fill went with them.
unsigned forwardRecordStores(cir::FuncOp func, bool readFill,
                             uint64_t &withFill) {
  // The order checks read block order only. A case nested in another case's
  // region, as in Duff's device, is entered past the ops before it. The
  // optional cleanup region of a `cir.scope`, which runs when the scope is
  // left, is not modeled either: a function with one is skipped, as member
  // forwarding skips it. CIRGen never fills that region.
  if (func.isDeclaration() || hasUnstructuredFlow(func) ||
      cir::findUnmodeledControlFlow(func) || hasScopeCleanup(func))
    return 0;
  unsigned forwarded = 0;
  for (bool changed = true; changed;) {
    changed = false;
    llvm::SmallVector<cir::AllocaOp> slots;
    func.walk([&](cir::AllocaOp slot) { slots.push_back(slot); });
    for (cir::AllocaOp slot : slots) {
      bool hadFill = false;
      if (forwardRecordStore(slot, readFill, hadFill)) {
        ++forwarded;
        withFill += hadFill;
        changed = true;
      }
    }
  }
  return forwarded;
}

/// The bytes of a record local that an address derived from it names.
struct ByteRange {
  uint64_t offset = 0;
  uint64_t size = 0;
  bool overlaps(const ByteRange &other) const {
    return offset < other.offset + other.size && other.offset < offset + size;
  }
  bool operator==(const ByteRange &other) const {
    return offset == other.offset && size == other.size;
  }
};

/// Whether an exception that unwinds from `op` leaves the function: no
/// `cir.try` that holds `op` in its try region has a handler that can
/// return to the normal path, one that does not end in `cir.resume`. An
/// exception raised in a handler propagates past that handler's own
/// `cir.try`.
bool unwindsOutOfFunction(mlir::Operation *op, mlir::Operation *func) {
  for (; op && op != func; op = op->getParentOp()) {
    mlir::Region *region = op->getParentRegion();
    auto tryOp = mlir::dyn_cast<cir::TryOp>(region->getParentOp());
    if (!tryOp || region != &tryOp.getTryRegion())
      continue;
    for (mlir::Region &handler : tryOp.getHandlerRegions())
      if (!handler.hasOneBlock() ||
          !mlir::isa<cir::ResumeOp>(
              handler.front().getTerminator())) // debug-ops: a terminator
        return false;
  }
  return true;
}

/// Whether control that enters `region` only leaves the function by
/// unwinding: the cleanup region of a call, or a handler of a `cir.try`
/// that ends in `cir.resume`, when the exception then leaves the function.
/// Code there reaches no later load.
bool isUnwindOnly(mlir::Region *region, mlir::Operation *func) {
  mlir::Operation *parent = region->getParentOp();
  if (auto call = mlir::dyn_cast<cir::CallOp>(parent))
    return region == &call.getCleanup() && unwindsOutOfFunction(call, func);
  if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent))
    return region != &tryOp.getTryRegion() && region->hasOneBlock() &&
           mlir::isa<cir::ResumeOp>(
               region->front().getTerminator()) && // debug-ops: a terminator
           unwindsOutOfFunction(tryOp, func);
  return false;
}

/// The value of a bool that folds to a constant: a `cir.const`, or the
/// negation of one.
std::optional<bool> constantBool(mlir::Value value) {
  if (auto constant = value.getDefiningOp<cir::ConstantOp>())
    if (auto attr = mlir::dyn_cast<cir::BoolAttr>(constant.getValue()))
      return attr.getValue();
  if (auto unary = value.getDefiningOp<cir::UnaryOp>())
    if (unary.getKind() == cir::UnaryOpKind::Not)
      if (std::optional<bool> input = constantBool(unary.getInput()))
        return !*input;
  return std::nullopt;
}

/// Whether `region` is an arm of a `cir.if` whose condition is a constant
/// that selects the other arm, such as the destructor call of a named
/// return value under a flag that mem2reg has made constant.
bool isDeadArm(mlir::Region *region) {
  auto ifOp = mlir::dyn_cast<cir::IfOp>(region->getParentOp());
  if (!ifOp)
    return false;
  std::optional<bool> condition = constantBool(ifOp.getCondition());
  if (!condition)
    return false;
  return region == &ifOp.getThenRegion() ? !*condition : *condition;
}

bool isInDeadArm(mlir::Operation *op, mlir::Operation *func) {
  for (mlir::Region *region = op->getParentRegion();
       region && region->getParentOp() != func;
       region = region->getParentOp()->getParentRegion())
    if (isDeadArm(region))
      return true;
  return false;
}

bool isOnUnwindPath(mlir::Operation *op, mlir::Operation *func) {
  for (mlir::Region *region = op->getParentRegion();
       region && region->getParentOp() != func;
       region = region->getParentOp()->getParentRegion())
    if (isUnwindOnly(region, func))
      return true;
  return false;
}

/// Whether every byte of a value of `type` belongs to a member, with no union
/// in it: then a load and a store of the whole value move every byte a
/// `cir.copy` of it moves.
bool coversAllBytes(mlir::Type type, const mlir::DataLayout &dataLayout) {
  if (auto record = mlir::dyn_cast<cir::RecordType>(type)) {
    if (record.isUnion() || record.isIncomplete())
      return false;
    uint64_t end = 0;
    for (auto [i, member] : llvm::enumerate(record.getMembers())) {
      if (record.getElementOffset(dataLayout, i) != end ||
          !coversAllBytes(member, dataLayout))
        return false;
      end += dataLayout.getTypeSize(member).getFixedValue();
    }
    return end == dataLayout.getTypeSize(type).getFixedValue();
  }
  if (auto array = mlir::dyn_cast<cir::ArrayType>(type))
    return coversAllBytes(array.getElementType(), dataLayout);
  if (mlir::isa<cir::PointerType, cir::BoolType>(type))
    return true;
  unsigned width = 0;
  if (auto intType = mlir::dyn_cast<cir::IntType>(type))
    width = intType.getWidth();
  else if (auto fpType = mlir::dyn_cast<cir::FPTypeInterface>(type))
    width = fpType.getWidth();
  return width && dataLayout.getTypeSize(type).getFixedValue() * 8 == width;
}

/// Whether forward-copies-whole may give a whole read of a record of `type`
/// the value of a copy's source: a struct of at most 16 bytes whose members
/// cover every byte, which the record facts CIRGen writes on the module
/// (`cir.record_abi`) say a call passes by value. CallConvLowering passes a
/// record argument through the address the argument was loaded from: by
/// that address itself when the record goes in memory (more than 16 bytes
/// on AArch64, or not trivial for the purposes of calls), which would hand
/// the callee the source, and by loading from it at the call when it goes
/// in registers. A member function pointer, an unnamed record after CXXABI
/// lowering, is never forwarded: CallConvLowering loads it again at the call
/// without storing it there first (isMovedLoadKeptByCallConvLowering).
bool wholeReadForwardable(mlir::Type type, mlir::ModuleOp module,
                          const mlir::DataLayout &dataLayout) {
  auto record = mlir::dyn_cast<cir::RecordType>(type);
  if (!record || !cir::isMovedLoadKeptByCallConvLowering(type) ||
      dataLayout.getTypeSize(type).getFixedValue() > 16 ||
      !coversAllBytes(type, dataLayout))
    return false;
  auto facts = module ? module->getAttrOfType<mlir::DictionaryAttr>(
                            cir::CIRDialect::getRecordABIFactsAttrName())
                      : mlir::DictionaryAttr();
  if (!facts)
    return false;
  // Bit 0: passed by the address of a temporary; bit 2: destroyed in the
  // callee. A record the facts do not name is passed by value.
  auto bits = facts.getAs<mlir::IntegerAttr>(record.getName());
  return !bits || (bits.getInt() & 5) == 0;
}

/// The value an address is computed from through member addresses and
/// casts.
mlir::Value addressRoot(mlir::Value address) {
  while (mlir::Operation *def = address.getDefiningOp()) {
    if (!mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::CastOp>(def))
      break;
    address = def->getOperand(0);
  }
  return address;
}

/// Whether `op`, or an op nested in it, may write memory. An op whose
/// effects are not known, such as a call without memory facts, counts as a
/// write. Lifetime markers count only when they mark `root`.
bool mayWriteMemory(mlir::Operation *op, mlir::Value root) {
  mlir::WalkResult result = op->walk([&](mlir::Operation *nested) {
    // Debug ops, and terminators that only pass control, write nothing.
    if (cir::isDebugOp(nested) ||
        mlir::isa<cir::ConditionOp, cir::YieldOp, cir::ContinueOp,
                  cir::BreakOp>(nested))
      return mlir::WalkResult::advance();
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(nested))
      return addressRoot(nested->getOperand(0)) == root
                 ? mlir::WalkResult::interrupt()
                 : mlir::WalkResult::advance();
    if (auto effects = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(nested)) {
      llvm::SmallVector<mlir::MemoryEffects::EffectInstance> list;
      effects.getEffects(list);
      for (const mlir::MemoryEffects::EffectInstance &effect : list)
        if (mlir::isa<mlir::MemoryEffects::Write, mlir::MemoryEffects::Free>(
                effect.getEffect()))
          return mlir::WalkResult::interrupt();
      return mlir::WalkResult::advance();
    }
    if (nested->hasTrait<mlir::OpTrait::HasRecursiveMemoryEffects>())
      return mlir::WalkResult::advance();
    return mlir::WalkResult::interrupt();
  });
  return result.wasInterrupted();
}

/// Whether an op that runs after `from` and before `to` may write memory
/// (see mayWriteMemory). `from` reaches `to` out through `cir.scope` ops
/// with one block, as reachesThroughScopes checks; the ops looked at are the
/// rest of `from`'s block and of each such scope's block, the ops between
/// the two in the block that holds both, the ops before `to` and before
/// each of its ancestors below that block, and all of each such ancestor
/// that is not a `cir.scope` or a `cir.cleanup.scope` body.
bool mayWriteBetween(mlir::Operation *from, mlir::Operation *to,
                     mlir::Value root) {
  mlir::Operation *fromTop = from;
  while (!fromTop->getParentRegion()->isAncestor(to->getParentRegion())) {
    for (mlir::Operation *op = fromTop->getNextNode(); op; // debug-ops: skipped
         op = op->getNextNode()) // debug-ops: skipped by mayWriteMemory
      if (mayWriteMemory(op, root))
        return true;
    fromTop = fromTop->getParentOp();
  }
  mlir::Operation *toTop =
      fromTop->getParentRegion()->findAncestorOpInRegion(*to);
  if (!toTop || toTop->getBlock() != fromTop->getBlock() ||
      !fromTop->isBeforeInBlock(toTop))
    return true;
  for (mlir::Operation *op = fromTop->getNextNode(); // debug-ops: skipped
       op != toTop; op = op->getNextNode())          // debug-ops: skipped
    if (mayWriteMemory(op, root))
      return true;
  for (mlir::Operation *inner = to; inner != toTop;
       inner = inner->getParentOp()) {
    for (mlir::Operation *op = inner->getPrevNode(); op; // debug-ops: skipped
         op = op->getPrevNode()) // debug-ops: skipped by mayWriteMemory
      if (mayWriteMemory(op, root))
        return true;
    // Only a `cir.scope`, or a `cir.cleanup.scope` body, runs its block once
    // from its start. Any other op around the read can run more of its own
    // ops between the copy and the read: a loop's later iterations and its
    // condition and step, a try body before a handler, a body before its
    // cleanup, a case that falls through. All of it counts.
    mlir::Operation *parent = inner->getParentOp();
    auto cleanupScope = mlir::dyn_cast<cir::CleanupScopeOp>(parent);
    bool runsOnceFromStart =
        mlir::isa<cir::ScopeOp>(parent) ||
        (cleanupScope && inner->getParentRegion() == &cleanupScope.getBody());
    if (!runsOnceFromStart)
      for (mlir::Region &region : parent->getRegions())
        for (mlir::Block &block : region)
          for (mlir::Operation &op : block) // debug-ops: skipped
            if (mayWriteMemory(&op, root))
              return true;
  }
  return false;
}

/// Forwards the member stores of one record local to the later loads of the
/// same member (`forward-members`).
///
/// The local qualifies only when its address, and every member address
/// derived from it through `cir.get_member` and `cir.base_class_addr`, is
/// used only as the address of loads and stores, as the base of further
/// member addresses, as either side of a `cir.copy`, by lifetime markers and
/// by debug uses. The other uses allowed are calls that never run, in the
/// arm of a `cir.if` whose condition is a constant that selects the other
/// arm (a named return value's destructor under its flag), and calls on a
/// path that only leaves the function by unwinding, such as the destructor
/// of a returned object in the cleanup of a throwing call: the cleanup of a
/// call, or a `cir.try` handler that ends in `cir.resume`, when no `cir.try`
/// around it has a handler that can return to the normal path. Control
/// there never comes back to the normal path, so such a call, and what it
/// may capture, reaches no load the pass forwards: it forwards no load on
/// such a path.
/// No other address can then point into the local, so a call or a store
/// through another pointer cannot write it, and only the writes found here
/// can change its bytes.
///
/// A `return_slot` local is the `sret` the callee writes the result to
/// after CallConvLowering. Treating it as unaliased rests on `sret` being
/// `noalias`, as classic CodeGen marks it and LLVM's passes assume: a
/// reference argument that names the object being initialized (`T t =
/// f(t);`) is not seen as writing the slot, here as there.
///
/// A scalar load of a member takes the value of the last store to exactly
/// the same bytes, with the same type, when that store runs before the load
/// on every path and no write between them touches a byte of the member.
/// The search goes back from the load through its block and then up through
/// its ancestors. A `cir.scope` it steps over is searched from its end, and
/// leaving one, or a `cir.cleanup.scope` body, upwards is free: their body
/// runs from its start whenever control passes them. Any other op with a
/// region (`cir.if`, `cir.ternary`, a loop, `cir.switch`, `cir.try`, a
/// cleanup) that holds a write to a byte of the member stops the search,
/// whether it is stepped over or left upwards, which covers loop back edges
/// and handlers. The stored value leaves each `cir.scope` between its
/// definition and the load as a new result of the scope.
///
/// With forward-copies-whole, a whole read of the local or of a member
/// record, a record `cir.load` or a `cir.copy` out of it, whose bytes a
/// `cir.copy` wrote last, reads the copy's source instead, where the read
/// runs: a load of the source's record there, and for a copy out a store of
/// that value. It needs the source address at the read, no op between the
/// copy and the read that may write memory (wholeReadForwardable and
/// mayWriteBetween), so the source still holds the bytes the copy wrote.
class MemberForwarder {
public:
  MemberForwarder(cir::AllocaOp slot, cir::FuncOp func,
                  const mlir::DataLayout &dataLayout, bool forwardCopies,
                  bool forwardWhole)
      : slot(slot), func(func), dataLayout(dataLayout),
        forwardCopies(forwardCopies), forwardWhole(forwardWhole) {}

  /// Collects the local's member addresses, writes and scalar loads.
  /// Returns false when the local does not qualify.
  bool collect() {
    slotSize = dataLayout.getTypeSize(slot.getAllocaType()).getFixedValue();
    llvm::SmallVector<mlir::Operation *> chain;
    if (!collectUses(slot.getResult(), ByteRange{0, slotSize}, chain))
      return false;
    for (auto &[op, range] : writes)
      for (mlir::Operation *parent = op->getParentOp();
           parent && parent != func.getOperation();
           parent = parent->getParentOp())
        containedWrites[parent].push_back(op);
    return true;
  }

  /// Forwards each load it can. Returns how many it forwarded; adds the
  /// results it gave `cir.scope` ops to `newOpResults`.
  unsigned forward(uint64_t &newOpResults, uint64_t &fromCopies,
                   uint64_t &fromWhole) {
    unsigned forwarded = 0;
    // The last write each load finds: forwarding a load changes no write.
    llvm::SmallVector<LastWrite> lasts;
    lasts.reserve(loads.size());
    for (MemberLoad &member : loads)
      lasts.push_back(findStore(member.load, member.range,
                                member.load.getType(), member.chain));
    bool ontoTemporaries = willBeUnread(lasts);
    for (auto [member, last] : llvm::zip_equal(loads, lasts)) {
      cir::LoadOp load = member.load;
      mlir::Value stored;
      if (last.found == Found::Store)
        stored = last.store.getValue();
      else if (last.found == Found::Copy &&
               reachesThroughScopes(last.copy, load) &&
               (ontoTemporaries || !isCopyOnlyTemporary(last.copy.getSrc())))
        stored = loadFromSource(last.copy, member);
      if (!stored)
        continue;
      mlir::Value value = visibleAt(stored, load, newOpResults);
      if (!value)
        continue;
      load.getResult().replaceAllUsesWith(value); // debug-uses: take value
      load.erase();
      member.load = {};
      ++forwarded;
      if (last.found == Found::Copy)
        ++fromCopies;
    }
    for (WholeRead &read : wholeReads)
      if (forwardWholeRead(read)) {
        read.op = nullptr;
        ++forwarded;
        ++fromWhole;
      }
    return forwarded;
  }

  /// With forward-copies, erases the local once forward() left nothing that
  /// reads it: its writes, lifetime markers, debug uses and member
  /// addresses go with it. Returns whether it did.
  bool eraseIfUnread() {
    if (!forwardCopies || readsLeft)
      return false;
    for (const MemberLoad &member : loads)
      if (member.load)
        return false;
    for (const WholeRead &read : wholeReads)
      if (read.op)
        return false;
    llvm::SmallVector<mlir::Operation *> order;
    llvm::SmallVector<mlir::Value> work{slot.getResult()};
    while (!work.empty()) {
      mlir::Value address = work.pop_back_val();
      for (mlir::Operation *user : address.getUsers()) { // debug-uses: erased
        if (mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::CastOp>(
                user)) {
          work.push_back(user->getResult(0));
          order.push_back(user);
          continue;
        }
        if (mlir::isa<cir::StoreOp, cir::CopyOp, cir::MemSetOp,
                      cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
            cir::isDebugOp(user)) {
          order.push_back(user);
          continue;
        }
        return false;
      }
    }
    // Users first: an address goes after every op that used it, debug
    // users included.
    llvm::SmallPtrSet<mlir::Operation *, 16> erased;
    for (mlir::Operation *op : llvm::reverse(order)) {
      if (!erased.insert(op).second)
        continue;
      if (op->use_empty()) // debug-uses: its debug users went first
        op->erase();
    }
    if (!slot->use_empty()) // debug-uses: its debug users went first
      return false;
    slot.erase();
    return true;
  }

private:
  enum class Found { Nothing, Clobber, Store, Copy };
  struct LastWrite {
    Found found = Found::Nothing;
    cir::StoreOp store;
    cir::CopyOp copy;
  };

  /// A local whose only uses are one copy that fills it from other than an
  /// argument, copies out of it, lifetime markers and debug ops: a temporary
  /// that only passes a record on. A read forwarded onto one that an
  /// argument fills can go on to the argument.
  static bool isCopyOnlyTemporary(mlir::Value source) {
    if (!source.getDefiningOp<cir::AllocaOp>())
      return false;
    cir::CopyOp fill;
    for (mlir::Operation *user : source.getUsers()) { // debug-uses: allowed
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
        if (copy.getSrc() == source && copy.getDst() != source)
          continue;
        if (copy.getDst() == source && copy.getSrc() != source && !fill) {
          fill = copy;
          continue;
        }
      }
      if (cir::isDebugOp(user) ||
          mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;
      return false;
    }
    if (!fill)
      return false;
    mlir::Value from = fill.getSrc();
    while (mlir::Operation *def = from.getDefiningOp()) {
      if (!mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::CastOp>(def))
        return true;
      from = def->getOperand(0);
    }
    return false;
  }

  /// Whether forward() will leave the local with nothing that reads it, so
  /// that eraseIfUnread() takes it, given the last write each load finds:
  /// each stored value, and each copy, reaches its load the way visibleAt
  /// threads it. A load forwarded onto a copy-only temporary reads that
  /// temporary member by member instead of the local, which removes no
  /// memory traffic and leaves LLVM's SROA to split the temporary into
  /// member stores where it would have kept one copy; it pays only when the
  /// local then goes.
  bool willBeUnread(llvm::ArrayRef<LastWrite> lasts) const {
    if (!forwardCopies || readsLeft || !wholeReads.empty())
      return false;
    for (auto [member, last] : llvm::zip_equal(loads, lasts))
      if (!(last.found == Found::Store &&
            reachesThroughScopes(
                cir::StoreOp(last.store).getValue().getParentRegion(),
                member.load)) &&
          !(last.found == Found::Copy &&
            reachesThroughScopes(last.copy, member.load)))
        return false;
    return true;
  }
  /// A scalar load of a member, with the bytes it reads and the member
  /// addresses (`cir.get_member`, `cir.base_class_addr`) from the local to
  /// it.
  struct MemberLoad {
    cir::LoadOp load;
    ByteRange range;
    llvm::SmallVector<mlir::Operation *> chain;
  };
  /// A whole read (forward-copies-whole): a record load, or a copy out, of
  /// the bytes `range`, with the member addresses from the local to it.
  struct WholeRead {
    mlir::Operation *op;
    ByteRange range;
    llvm::SmallVector<mlir::Operation *> chain;
  };

  bool collectUses(mlir::Value address, ByteRange range,
                   llvm::SmallVector<mlir::Operation *> &chain) {
    for (mlir::OpOperand &use : address.getUses()) { // debug-uses: skipped
      mlir::Operation *user = use.getOwner();
      if (cir::isDebugOp(user))
        continue;
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user)) {
        addWrite(user, range);
        continue;
      }
      if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        bool plain = !load.getIsVolatile() && !load.getMemOrder() &&
                     !isOnUnwindPath(user, func.getOperation());
        // A member function pointer stays: forwarding moves a load of the
        // source to the copy or the store, and CallConvLowering loads it
        // again at the call (isMovedLoadKeptByCallConvLowering).
        if (plain &&
            !mlir::isa<cir::RecordType, cir::ArrayType>(load.getType()) &&
            cir::isMovedLoadKeptByCallConvLowering(load.getType()))
          loads.push_back({load, range, chain});
        else if (plain && forwardWhole &&
                 mlir::isa<cir::RecordType>(load.getType()))
          wholeReads.push_back({user, range, chain});
        else
          readsLeft = true;
        continue;
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getValue() == address)
          return false;
        addWrite(user, range);
        continue;
      }
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(user)) {
        if (copy.getDst() == address) {
          addWrite(user, range);
          copyChains[copy] = chain;
        }
        if (copy.getSrc() == address) {
          if (forwardWhole && copy.getDst() != address &&
              !copy.getIsVolatile() &&
              addressRoot(copy.getDst()) != slot.getResult() &&
              !isOnUnwindPath(user, func.getOperation()))
            wholeReads.push_back({user, range, chain});
          else
            readsLeft = true;
        }
        continue;
      }
      if (auto member = mlir::dyn_cast<cir::GetMemberOp>(user)) {
        auto record = mlir::dyn_cast<cir::RecordType>(
            mlir::cast<cir::PointerType>(member.getAddr().getType())
                .getPointee());
        if (!record)
          return false;
        uint64_t offset =
            record.getElementOffset(dataLayout, member.getIndex());
        uint64_t size =
            dataLayout
                .getTypeSize(
                    mlir::cast<cir::PointerType>(member.getType()).getPointee())
                .getFixedValue();
        chain.push_back(user);
        bool ok = collectUses(member.getResult(),
                              ByteRange{range.offset + offset, size}, chain);
        chain.pop_back();
        if (!ok)
          return false;
        continue;
      }
      if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(user)) {
        uint64_t offset = base.getOffset().getZExtValue();
        uint64_t size =
            dataLayout
                .getTypeSize(
                    mlir::cast<cir::PointerType>(base.getType()).getPointee())
                .getFixedValue();
        chain.push_back(user);
        bool ok = collectUses(base.getResult(),
                              ByteRange{range.offset + offset, size}, chain);
        chain.pop_back();
        if (!ok)
          return false;
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
        if (cast.getKind() == cir::CastKind::bitcast &&
            collectMemsets(cast.getResult(), range))
          continue;
        return false;
      }
      // A `cir.scope` that yields the address, as a this-returning
      // constructor inlined into one does under ARM's C++ ABI: the scope's
      // result is the same address.
      if (auto yield = mlir::dyn_cast<cir::YieldOp>(user)) {
        auto scope = mlir::dyn_cast<cir::ScopeOp>(yield->getParentOp());
        readsLeft = true;
        if (scope && use.getOperandNumber() < scope->getNumResults() &&
            collectUses(scope->getResult(use.getOperandNumber()), range, chain))
          continue;
        return false;
      }
      if (mlir::isa<cir::CallOp>(user)) {
        readsLeft = true;
        if (isInDeadArm(user, func.getOperation()))
          continue;
        if (isOnUnwindPath(user, func.getOperation()))
          continue;
      }
      return false;
    }
    return true;
  }

  /// The uses of `address`, a bitcast of a member chain covering `range`,
  /// when each sets bytes from its start with a `cir.libc.memset` of a
  /// constant length that stays inside `range`, as -ftrivial-auto-var-init
  /// does: each memset is a write of the bytes it sets.
  bool collectMemsets(mlir::Value address, ByteRange range) {
    for (mlir::OpOperand &use : address.getUses()) { // debug-uses: skipped
      mlir::Operation *user = use.getOwner();
      if (cir::isDebugOp(user))
        continue;
      auto memset = mlir::dyn_cast<cir::MemSetOp>(user);
      if (!memset || memset.getDst() != address)
        return false;
      auto length = memset.getLen().getDefiningOp<cir::ConstantOp>();
      auto attr =
          length ? mlir::dyn_cast<cir::IntAttr>(length.getValue()) : nullptr;
      if (!attr || attr.getValue().getActiveBits() > 64 ||
          attr.getValue().getZExtValue() > range.size)
        return false;
      addWrite(user, ByteRange{range.offset, attr.getValue().getZExtValue()});
    }
    return true;
  }

  void addWrite(mlir::Operation *op, ByteRange range) {
    auto [it, inserted] = writes.try_emplace(op, range);
    if (!inserted) {
      uint64_t begin = std::min(it->second.offset, range.offset);
      uint64_t end = std::max(it->second.offset + it->second.size,
                              range.offset + range.size);
      it->second = ByteRange{begin, end - begin};
    }
  }

  bool writesOverlapping(mlir::Operation *op, const ByteRange &range) const {
    if (auto it = writes.find(op);
        it != writes.end() && it->second.overlaps(range))
      return true;
    auto contained = containedWrites.find(op);
    if (contained == containedWrites.end())
      return false;
    return llvm::any_of(contained->second, [&](mlir::Operation *write) {
      return writes.find(write)->second.overlaps(range);
    });
  }

  /// The last write to a byte of `range` among the ops of `block` before
  /// `end`.
  LastWrite lastWriteIn(mlir::Block &block, mlir::Block::iterator end,
                        const ByteRange &range, mlir::Type type,
                        llvm::ArrayRef<mlir::Operation *> chain) {
    for (auto it = end; it != block.begin();) {
      mlir::Operation &op = *--it;
      // Nothing is stored in this instance of the local before it.
      if (&op == slot.getOperation())
        return {Found::Clobber, {}, {}};
      auto write = writes.find(&op);
      if (write != writes.end() && write->second.overlaps(range)) {
        auto store = mlir::dyn_cast<cir::StoreOp>(op);
        if (store && write->second == range &&
            store.getValue().getType() == type && !store.getIsVolatile() &&
            !store.getMemOrder())
          return {Found::Store, store, {}};
        if (auto copy = mlir::dyn_cast<cir::CopyOp>(op);
            copy && forwardableCopy(copy, write->second, range, chain))
          return {Found::Copy, {}, copy};
        return {Found::Clobber, {}, {}};
      }
      if (!op.getNumRegions() || !writesOverlapping(&op, range))
        continue;
      if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
        mlir::Region &body = scope.getScopeRegion();
        if (body.hasOneBlock()) {
          LastWrite inner =
              lastWriteIn(body.front(), body.front().end(), range, type, chain);
          if (inner.found != Found::Nothing)
            return inner;
          continue;
        }
      }
      return {Found::Clobber, {}, {}};
    }
    return {};
  }

  /// Whether `copy`, which writes `written` of the local, can give the load
  /// of `range` through `chain` its value: forward-copies is on, the copy is
  /// not volatile, `range` lies inside `written`, the copy's destination is
  /// a member address the load's own chain starts with, and its source does
  /// not point into the local.
  bool forwardableCopy(cir::CopyOp copy, const ByteRange &written,
                       const ByteRange &range,
                       llvm::ArrayRef<mlir::Operation *> chain) {
    if (!forwardCopies || copy.getIsVolatile())
      return false;
    if (range.offset < written.offset ||
        range.offset + range.size > written.offset + written.size)
      return false;
    auto it = copyChains.find(copy);
    if (it == copyChains.end() || it->second.size() > chain.size())
      return false;
    for (auto [mine, theirs] : llvm::zip(it->second, chain))
      if (!sameMember(mine, theirs))
        return false;
    mlir::Value source = copy.getSrc();
    while (mlir::Operation *def = source.getDefiningOp()) {
      if (!mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::CastOp>(def))
        break;
      source = def->getOperand(0);
    }
    if (source == slot.getResult())
      return false;
    // An address a region op yields may be the local's: not followed.
    if (source.getDefiningOp() && source.getDefiningOp()->getNumRegions())
      return false;
    return true;
  }

  /// Whether a value defined beside `op` can reach `user` the way
  /// visibleAt threads it: out through `cir.scope` ops with one block.
  static bool reachesThroughScopes(mlir::Operation *op, mlir::Operation *user) {
    return reachesThroughScopes(op->getParentRegion(), user);
  }

  /// The same for a value defined in `region`.
  static bool reachesThroughScopes(mlir::Region *region,
                                   mlir::Operation *user) {
    while (!region->isAncestor(user->getParentRegion())) {
      auto scope = mlir::dyn_cast<cir::ScopeOp>(region->getParentOp());
      if (!scope || !scope.getScopeRegion().hasOneBlock() ||
          !mlir::isa<cir::YieldOp>(
              scope.getScopeRegion()
                  .front()
                  .getTerminator())) // debug-ops: a terminator is not one
        return false;
      region = scope->getParentRegion();
    }
    return true;
  }

  static bool sameMember(mlir::Operation *a, mlir::Operation *b) {
    if (auto x = mlir::dyn_cast<cir::GetMemberOp>(a)) {
      auto y = mlir::dyn_cast<cir::GetMemberOp>(b);
      return y && x.getIndex() == y.getIndex() && x.getType() == y.getType();
    }
    auto x = mlir::cast<cir::BaseClassAddrOp>(a);
    auto y = mlir::dyn_cast<cir::BaseClassAddrOp>(b);
    return y && x.getOffset() == y.getOffset() && x.getType() == y.getType();
  }

  /// A load of `member`'s bytes from the source of `copy`, right after the
  /// copy: the member addresses of the load's chain past the copy's
  /// destination, rebuilt on the source. The copy read those bytes there, so
  /// the value is the one it wrote. One load per copy and member.
  mlir::Value loadFromSource(cir::CopyOp copy, MemberLoad &member) {
    llvm::ArrayRef<mlir::Operation *> rest =
        llvm::ArrayRef(member.chain).drop_front(copyChains[copy].size());
    // The key is the copy, the member path past its destination and the
    // load's type, which is uniqued: printing a record type into the key
    // costs its whole nested definition on every load.
    CopyLoadKey key{copy, {}, member.load.getType().getAsOpaquePointer()};
    for (mlir::Operation *op : rest) {
      if (auto get = mlir::dyn_cast<cir::GetMemberOp>(op))
        key.path.push_back(get.getIndex());
      else
        key.path.push_back(~static_cast<uint64_t>(
            mlir::cast<cir::BaseClassAddrOp>(op).getOffset().getZExtValue()));
    }
    auto cached = copyLoads.find(key);
    if (cached != copyLoads.end())
      return cached->second;
    mlir::OpBuilder builder(copy);
    builder.setInsertionPointAfter(copy);
    mlir::Value address = copy.getSrc();
    for (mlir::Operation *op : rest) {
      mlir::IRMapping map;
      map.map(op->getOperand(0), address);
      address = builder.clone(*op, map)->getResult(0);
    }
    mlir::IRMapping map;
    map.map(member.load.getAddr(), address);
    auto load = mlir::cast<cir::LoadOp>(builder.clone(*member.load, map));
    // The source's alignment, as the copy states it, at the member's offset.
    uint64_t align = copy.getSrcAlignment().value_or(
        dataLayout.getTypeABIAlignment(copy.getType().getPointee()));
    uint64_t offset = member.range.offset - writes.find(copy)->second.offset;
    if (offset)
      align = std::min<uint64_t>(align, offset & -offset);
    if (std::optional<uint64_t> own = load.getAlignment())
      align = std::min(align, *own);
    load.setAlignment(align);
    copyLoads[std::move(key)] = load.getResult();
    return load.getResult();
  }

  /// Gives a whole read the value of the copy that wrote its bytes last, read
  /// from the copy's source where the read runs. Returns whether it did.
  bool forwardWholeRead(WholeRead &read) {
    mlir::Operation *op = read.op;
    auto load = mlir::dyn_cast<cir::LoadOp>(op);
    auto copyOut = mlir::dyn_cast<cir::CopyOp>(op);
    mlir::Type type = load ? load.getType() : copyOut.getType().getPointee();
    if (!wholeReadForwardable(type, func->getParentOfType<mlir::ModuleOp>(),
                              dataLayout))
      return false;
    LastWrite last = findStore(op, read.range, type, read.chain);
    if (last.found != Found::Copy || !reachesThroughScopes(last.copy, op))
      return false;
    // CallConvLowering finds a function's return slot through the load a
    // `cir.return` returns: a return keeps reading the slot.
    if (load && llvm::any_of(load->getUsers(), // debug-uses: not returns
                             [](mlir::Operation *user) {
                               return mlir::isa<cir::ReturnOp>(user);
                             }))
      return false;
    mlir::Value source = last.copy.getSrc();
    if (!source.getParentRegion()->isAncestor(op->getParentRegion()))
      return false;
    mlir::Value root = addressRoot(source);
    if (mayWriteBetween(last.copy, op, root))
      return false;
    // CallConvLowering coerces a by-value record argument that is a load by
    // loading again from the load's address at the call, so the source must
    // still hold the copy's bytes at each use of the load too.
    if (load)
      for (mlir::Operation *user : load->getUsers()) // debug-uses: skipped
        if (!cir::isDebugOp(user) && mayWriteBetween(last.copy, user, root))
          return false;
    mlir::OpBuilder builder(op);
    mlir::Value address = source;
    for (mlir::Operation *member :
         llvm::ArrayRef(read.chain).drop_front(copyChains[last.copy].size())) {
      mlir::IRMapping map;
      map.map(member->getOperand(0), address);
      address = builder.clone(*member, map)->getResult(0);
    }
    // The source's alignment, as the copy states it, at the read's offset.
    uint64_t align = last.copy.getSrcAlignment().value_or(
        dataLayout.getTypeABIAlignment(last.copy.getType().getPointee()));
    uint64_t offset = read.range.offset - writes.find(last.copy)->second.offset;
    if (offset)
      align = std::min<uint64_t>(align, offset & -offset);
    if (load) {
      if (std::optional<uint64_t> own = load.getAlignment())
        align = std::min(align, *own);
    } else if (std::optional<uint64_t> own = copyOut.getSrcAlignment()) {
      align = std::min(align, *own);
    }
    auto value = cir::LoadOp::create(
        builder, op->getLoc(), type, address, /*isDeref=*/false,
        /*is_volatile=*/false, /*is_nontemporal=*/false,
        builder.getI64IntegerAttr(align), cir::SyncScopeKindAttr(),
        cir::MemOrderAttr(), cir::TBAAAttr());
    if (load) {
      load.getResult().replaceAllUsesWith(value); // debug-uses: take value
      load.erase();
      return true;
    }
    cir::StoreOp::create(builder, op->getLoc(), value, copyOut.getDst(),
                         /*isVolatile=*/false, /*is_nontemporal=*/false,
                         copyOut.getDstAlignmentAttr(),
                         cir::SyncScopeKindAttr(), cir::MemOrderAttr(),
                         cir::TBAAAttr());
    copyOut.erase();
    return true;
  }

  LastWrite findStore(mlir::Operation *read, const ByteRange &range,
                      mlir::Type type,
                      llvm::ArrayRef<mlir::Operation *> chain) {
    mlir::Operation *cur = read;
    while (true) {
      mlir::Block *block = cur->getBlock();
      LastWrite last =
          lastWriteIn(*block, mlir::Block::iterator(cur), range, type, chain);
      if (last.found == Found::Store || last.found == Found::Copy)
        return last;
      if (last.found == Found::Clobber)
        return {};
      mlir::Operation *parent = block->getParentOp();
      if (!parent || parent == func.getOperation())
        return {};
      auto cleanupScope = mlir::dyn_cast<cir::CleanupScopeOp>(parent);
      bool runsFromStart =
          mlir::isa<cir::ScopeOp>(parent) ||
          (cleanupScope && block->getParent() == &cleanupScope.getBody());
      if (!runsFromStart && writesOverlapping(parent, range))
        return {};
      cur = parent;
    }
  }

  /// `value` as visible at `user`: the value itself, or the result it leaves
  /// each enclosing `cir.scope` through, from its definition out to a region
  /// that holds `user`. Null when it would have to leave another op.
  mlir::Value visibleAt(mlir::Value value, mlir::Operation *user,
                        uint64_t &newOpResults) {
    while (!value.getParentRegion()->isAncestor(user->getParentRegion())) {
      auto scope =
          mlir::dyn_cast<cir::ScopeOp>(value.getParentRegion()->getParentOp());
      if (!scope || !scope.getScopeRegion().hasOneBlock())
        return {};
      mlir::Block &body = scope.getScopeRegion().front();
      auto yield = mlir::dyn_cast<cir::YieldOp>(
          body.getTerminator()); // debug-ops: a terminator is not one
      if (!yield)
        return {};
      std::optional<unsigned> index;
      for (auto [i, operand] : llvm::enumerate(yield->getOperands()))
        if (operand == value) {
          index = i;
          break;
        }
      mlir::Operation *scopeOp = scope.getOperation();
      if (!index) {
        index = scopeOp->getNumResults();
        mlir::Operation *newOp = addResult(scopeOp, value.getType());
        yield->insertOperands(yield->getNumOperands(), value);
        if (auto it = containedWrites.find(scopeOp);
            it != containedWrites.end()) {
          auto moved = std::move(it->second);
          containedWrites.erase(it);
          containedWrites[newOp] = std::move(moved);
        }
        scopeOp->erase();
        scopeOp = newOp;
        ++newOpResults;
      }
      value = scopeOp->getResult(*index);
    }
    return value;
  }

  cir::AllocaOp slot;
  cir::FuncOp func;
  const mlir::DataLayout &dataLayout;
  uint64_t slotSize = 0;
  llvm::DenseMap<mlir::Operation *, ByteRange> writes;
  llvm::DenseMap<mlir::Operation *, llvm::SmallVector<mlir::Operation *>>
      containedWrites;
  llvm::SmallVector<MemberLoad> loads;
  llvm::SmallVector<WholeRead> wholeReads;
  bool forwardCopies;
  bool forwardWhole;
  /// The local is read other than by the loads in `loads` and the reads in
  /// `wholeReads`: a load the pass does not forward, a copy out of it, a
  /// call or a scope result.
  bool readsLeft = false;
  llvm::DenseMap<mlir::Operation *, llvm::SmallVector<mlir::Operation *>>
      copyChains;
  /// A load forwarded from a copy's source: the copy, the member path past
  /// its destination (member indices; a base class offset as its
  /// complement) and the load's type.
  struct CopyLoadKey {
    mlir::Operation *copy;
    llvm::SmallVector<uint64_t, 4> path;
    const void *type;
    bool operator<(const CopyLoadKey &other) const {
      return std::tie(copy, path, type) <
             std::tie(other.copy, other.path, other.type);
    }
  };
  std::map<CopyLoadKey, mlir::Value> copyLoads;
};

/// Forwards member stores to member loads in each record local that
/// qualifies (see MemberForwarder).
unsigned forwardMemberStores(cir::FuncOp func, uint64_t &newOpResults,
                             bool forwardCopies, bool forwardWhole,
                             uint64_t &fromCopies, uint64_t &fromWhole,
                             uint64_t &erasedLocals) {
  // The order checks read block order only. A case nested in another case's
  // region, as in Duff's device, is entered past the ops before it.
  // The order checks also take a `cir.scope` to run its region once from its
  // start and nothing after it. Its optional cleanup region, which runs when
  // the scope is left, is not modeled: a function with one is skipped.
  // CIRGen never fills that region (`cir::ScopeOp::build` leaves it empty).
  if (func.isDeclaration() || hasUnstructuredFlow(func) ||
      cir::findUnmodeledControlFlow(func) || hasScopeCleanup(func))
    return 0;
  mlir::DataLayout dataLayout = mlir::DataLayout::closest(func.getOperation());
  unsigned forwarded = 0;
  // With forward-copies-whole, a local copied on into a temporary gets the
  // temporary's loads only once that temporary is done: locals are taken
  // last first, and again while a round changes something, at most 4
  // rounds.
  unsigned rounds = forwardWhole ? 4 : 1;
  for (unsigned round = 0; round < rounds; ++round) {
    llvm::SmallVector<cir::AllocaOp> slots;
    func.walk([&](cir::AllocaOp slot) {
      if (mlir::isa<cir::RecordType>(slot.getAllocaType()) && !slot.isDynamic())
        slots.push_back(slot);
    });
    if (forwardWhole)
      std::reverse(slots.begin(), slots.end());
    bool changed = false;
    for (cir::AllocaOp slot : slots) {
      MemberForwarder forwarder(slot, func, dataLayout, forwardCopies,
                                forwardWhole);
      if (!forwarder.collect())
        continue;
      unsigned now = forwarder.forward(newOpResults, fromCopies, fromWhole);
      forwarded += now;
      bool erased = forwarder.eraseIfUnread();
      if (erased)
        ++erasedLocals;
      changed |= now || erased;
    }
    if (!changed)
      break;
  }
  return forwarded;
}

/// The scalar members of `type`, a struct whose members are scalars or such
/// structs, as the member indices from the top: false for any other type.
bool scalarLeaves(mlir::Type type,
                  llvm::SmallVectorImpl<llvm::SmallVector<unsigned>> &leaves,
                  llvm::SmallVector<unsigned> &path) {
  auto record = mlir::dyn_cast<cir::RecordType>(type);
  if (!record || record.isUnion() || record.isIncomplete())
    return false;
  for (auto [i, member] : llvm::enumerate(record.getMembers())) {
    path.push_back(i);
    bool ok = true;
    if (mlir::isa<cir::RecordType>(member))
      ok = scalarLeaves(member, leaves, path);
    else if (mlir::isa<cir::IntType, cir::BoolType, cir::PointerType,
                       cir::FPTypeInterface>(member))
      leaves.push_back(path);
    else
      ok = false;
    path.pop_back();
    if (!ok)
      return false;
  }
  return true;
}

/// Whether a local's address, or a member address or cast of it, is an
/// operand of a call.
bool addressGoesToCall(mlir::Value address) {
  for (mlir::Operation *user : address.getUsers()) { // debug-uses: not calls
    if (mlir::isa<cir::CallOp>(user))
      return true;
    if (mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::CastOp>(user) &&
        addressGoesToCall(user->getResult(0)))
      return true;
  }
  return false;
}

/// Splits a `cir.copy` from an argument into a local whose address goes to a
/// call into loads of the source's scalar members and stores of them into
/// the local, where the copy runs (`split-copies`). The record is a struct
/// of at most 16 bytes whose members, scalars or such structs, cover every
/// byte, so the stores write every byte the copy wrote. The local and the
/// call stay; the argument is then only loaded, which argument promotion
/// takes, as classic CodeGen's two-register return of a small
/// struct leaves it. Returns how many copies it split.
unsigned splitArgumentCopies(cir::FuncOp func) {
  if (func.isDeclaration())
    return 0;
  mlir::DataLayout dataLayout = mlir::DataLayout::closest(func.getOperation());
  llvm::SmallVector<cir::CopyOp> copies;
  func.walk([&](cir::CopyOp copy) { copies.push_back(copy); });
  unsigned split = 0;
  for (cir::CopyOp copy : copies) {
    if (copy.getIsVolatile())
      continue;
    mlir::Value source = addressRoot(copy.getSrc());
    auto argument = mlir::dyn_cast<mlir::BlockArgument>(source);
    if (!argument || argument.getOwner() != &func.getBody().front())
      continue;
    auto local = addressRoot(copy.getDst()).getDefiningOp<cir::AllocaOp>();
    if (!local || local.isDynamic() || !addressGoesToCall(local.getResult()))
      continue;
    mlir::Type type = copy.getType().getPointee();
    if (dataLayout.getTypeSize(type).getFixedValue() > 16 ||
        !coversAllBytes(type, dataLayout))
      continue;
    llvm::SmallVector<llvm::SmallVector<unsigned>> leaves;
    llvm::SmallVector<unsigned> path;
    if (!scalarLeaves(type, leaves, path) || leaves.empty())
      continue;
    mlir::OpBuilder builder(copy);
    mlir::Location loc = copy.getLoc();
    auto memberAddress = [&](mlir::Value base,
                             llvm::ArrayRef<unsigned> indices) {
      mlir::Value address = base;
      mlir::Type at = type;
      for (unsigned index : indices) {
        auto record = mlir::cast<cir::RecordType>(at);
        at = record.getMembers()[index];
        auto pointer = mlir::cast<cir::PointerType>(address.getType());
        address = cir::GetMemberOp::create(
            builder, loc, cir::PointerType::get(at, pointer.getAddrSpace()),
            address, "", index);
      }
      return std::make_pair(address, at);
    };
    auto offsetOf = [&](llvm::ArrayRef<unsigned> indices) {
      uint64_t offset = 0;
      mlir::Type at = type;
      for (unsigned index : indices) {
        auto record = mlir::cast<cir::RecordType>(at);
        offset += record.getElementOffset(dataLayout, index);
        at = record.getMembers()[index];
      }
      return offset;
    };
    uint64_t recordAlign = dataLayout.getTypeABIAlignment(type);
    uint64_t srcAlign = copy.getSrcAlignment().value_or(recordAlign);
    uint64_t dstAlign = copy.getDstAlignment().value_or(recordAlign);
    llvm::SmallVector<std::pair<mlir::Value, uint64_t>> values;
    // A `bool` moves as its byte, as the copy moved it: a load of
    // `!cir.bool` would make a byte other than 0 or 1 one of them.
    auto byteType = cir::IntType::get(copy.getContext(), 8, /*isSigned=*/false);
    auto asByte = [&](mlir::Value address, mlir::Type &leafType) {
      if (!mlir::isa<cir::BoolType>(leafType))
        return address;
      leafType = byteType;
      auto pointer = mlir::cast<cir::PointerType>(address.getType());
      return cir::CastOp::create(
                 builder, loc,
                 cir::PointerType::get(byteType, pointer.getAddrSpace()),
                 cir::CastKind::bitcast, address)
          .getResult();
    };
    for (const auto &leaf : leaves) {
      auto [memberAddr, leafType] = memberAddress(copy.getSrc(), leaf);
      mlir::Value address = asByte(memberAddr, leafType);
      uint64_t offset = offsetOf(leaf);
      auto load = cir::LoadOp::create(
          builder, loc, leafType, address, /*isDeref=*/false,
          /*is_volatile=*/false, /*is_nontemporal=*/false,
          builder.getI64IntegerAttr(
              llvm::commonAlignment(llvm::Align(srcAlign), offset).value()),
          cir::SyncScopeKindAttr(), cir::MemOrderAttr(), cir::TBAAAttr());
      values.push_back({load.getResult(), offset});
    }
    for (auto [leaf, value] : llvm::zip(leaves, values)) {
      auto [memberAddr, leafType] = memberAddress(copy.getDst(), leaf);
      mlir::Value address = asByte(memberAddr, leafType);
      cir::StoreOp::create(
          builder, loc, value.first, address, /*isVolatile=*/false,
          /*is_nontemporal=*/false,
          builder.getI64IntegerAttr(
              llvm::commonAlignment(llvm::Align(dstAlign), value.second)
                  .value()),
          cir::SyncScopeKindAttr(), cir::MemOrderAttr(), cir::TBAAAttr());
    }
    copy.erase();
    ++split;
  }
  return split;
}

/// The type puns of a union local that retypeUnionPun rewrites: the member
/// addresses, which only loads and stores use, and the leading auto-init
/// memset with the bitcast that feeds it, if there is one.
struct UnionPun {
  llvm::SmallVector<cir::GetMemberOp> members;
  cir::CastOp memsetCast;
  cir::MemSetOp memset;
};

bool isConstantInt(mlir::Value value, uint64_t expected) {
  auto constant = value.getDefiningOp<cir::ConstantOp>();
  auto attr =
      constant ? mlir::dyn_cast<cir::IntAttr>(constant.getValue()) : nullptr;
  return attr && attr.getValue().getActiveBits() <= 64 &&
         attr.getValue().getZExtValue() == expected;
}

/// Whether `type` is an integer or floating-point type exactly `bits` bits
/// wide that fills its storage: a `!cir.int<u, 24>` in 32 bits is not.
/// CIRGen gives a `_BitInt(24)` member its 32-bit storage type, as classic
/// CodeGen gives it an i32, so such a member is a whole 32-bit integer.
bool isPunnableMember(mlir::Type type, uint64_t bits,
                      const mlir::DataLayout &dataLayout) {
  unsigned width = 0;
  if (auto intType = mlir::dyn_cast<cir::IntType>(type))
    width = intType.getWidth();
  else if (auto fpType = mlir::dyn_cast<cir::FPTypeInterface>(type))
    width = fpType.getWidth();
  return width == bits && dataLayout.getTypeSizeInBits(type) == bits &&
         dataLayout.getTypeSize(type) * 8 == bits;
}

/// The type puns of `slot`, if it is a union local of 8, 16, 32 or 64 bits
/// whose members are all integer or floating-point types of that width, and
/// every use of it is a lifetime marker, a debug declaration, a member
/// address that only whole, non-volatile, non-atomic loads and stores of the
/// member's type use, or a bitcast whose one user is a `cir.auto_init`
/// memset of zero over the whole local that runs before every member access.
/// Sets `bits` to the union's size.
std::optional<UnionPun> getUnionPun(cir::AllocaOp slot,
                                    const mlir::DataLayout &dataLayout,
                                    uint64_t &bits) {
  auto recordType = mlir::dyn_cast<cir::RecordType>(slot.getAllocaType());
  if (!recordType || !recordType.isUnion() || recordType.isIncomplete() ||
      recordType.getMembers().empty() || slot.getDynAllocSize() ||
      slot.getReturnSlot())
    return std::nullopt;
  bits = dataLayout.getTypeSizeInBits(recordType);
  if (!llvm::is_contained({8u, 16u, 32u, 64u}, bits) ||
      dataLayout.getTypeSize(recordType) * 8 != bits)
    return std::nullopt;
  for (mlir::Type member : recordType.getMembers())
    if (!isPunnableMember(member, bits, dataLayout))
      return std::nullopt;
  UnionPun pun;
  llvm::SmallVector<mlir::Operation *> accesses;
  // A debug declaration follows the local to its new type.
  for (mlir::Operation *user : slot->getUsers()) { // debug-uses: declarations
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp,
                  cir::DebugDeclareOp>(user))
      continue;
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(user)) {
      mlir::Type type = recordType.getMembers()[member.getIndex()];
      for (mlir::Operation *access :
           member->getUsers()) { // debug-uses: a debug use refuses
        if (auto load = mlir::dyn_cast<cir::LoadOp>(access)) {
          if (load.getIsVolatile() || load.getMemOrder() ||
              load.getType() != type)
            return std::nullopt;
        } else if (auto store = mlir::dyn_cast<cir::StoreOp>(access)) {
          if (store.getAddr() != member.getResult() ||
              store.getValue() == member.getResult() || store.getIsVolatile() ||
              store.getMemOrder() || store.getValue().getType() != type)
            return std::nullopt;
        } else {
          return std::nullopt;
        }
        accesses.push_back(access);
      }
      pun.members.push_back(member);
      continue;
    }
    auto cast = mlir::dyn_cast<cir::CastOp>(user);
    if (!cast || pun.memset || cast.getKind() != cir::CastKind::bitcast ||
        !cast.getResult().hasOneUse()) // debug-uses: a debug use refuses
      return std::nullopt;
    auto memset = mlir::dyn_cast<cir::MemSetOp>(
        *cast.getResult().user_begin()); // debug-uses: the one use
    if (!memset || memset.getDst() != cast.getResult() ||
        !memset->hasAttr("cir.auto_init") ||
        !isConstantInt(memset.getVal(), 0) ||
        !isConstantInt(memset.getLen(), bits / 8))
      return std::nullopt;
    pun.memsetCast = cast;
    pun.memset = memset;
  }
  if (pun.memset)
    for (mlir::Operation *access : accesses)
      if (!runsAfterInBlock(access, pun.memset))
        return std::nullopt;
  return pun;
}

/// Gives `slot` the unsigned integer type of `bits` bits: a member load reads
/// the integer and casts it to the member's type, a member store casts its
/// value to the integer, and the auto-init memset becomes an auto-init store
/// of zero. An integer member of the other signedness takes an integral
/// cast; any other member a bitcast, which keeps its bits.
void retypeUnionPun(cir::AllocaOp slot, UnionPun &pun, uint64_t bits) {
  auto intType = cir::IntType::get(slot.getContext(), bits, /*isSigned=*/false);
  mlir::Value addr = slot.getResult();
  slot.setAllocaType(intType);
  addr.setType(cir::PointerType::get(
      intType, mlir::cast<cir::PointerType>(addr.getType()).getAddrSpace()));
  auto castTo = [](mlir::OpBuilder &builder, mlir::Location loc,
                   mlir::Type type, mlir::Value value) -> mlir::Value {
    if (value.getType() == type)
      return value;
    cir::CastKind kind = mlir::isa<cir::IntType>(type) &&
                                 mlir::isa<cir::IntType>(value.getType())
                             ? cir::CastKind::integral
                             : cir::CastKind::bitcast;
    return cir::CastOp::create(builder, loc, type, kind, value);
  };
  for (cir::GetMemberOp member : pun.members) {
    for (mlir::Operation *access : llvm::make_early_inc_range(
             member->getUsers())) { // debug-uses: none (getUnionPun)
      mlir::OpBuilder builder(access);
      if (auto load = mlir::dyn_cast<cir::LoadOp>(access)) {
        auto whole = cir::LoadOp::create(
            builder, load.getLoc(), intType, addr, /*isDeref=*/false,
            /*is_volatile=*/false, /*is_nontemporal=*/false,
            load.getAlignmentAttr(), cir::SyncScopeKindAttr(),
            cir::MemOrderAttr(), cir::TBAAAttr());
        load.getResult().replaceAllUsesWith(
            castTo(builder, load.getLoc(), load.getType(), whole));
        load.erase();
        continue;
      }
      auto store = mlir::cast<cir::StoreOp>(access);
      cir::StoreOp::create(
          builder, store.getLoc(),
          castTo(builder, store.getLoc(), intType, store.getValue()), addr,
          /*isVolatile=*/false, /*is_nontemporal=*/false,
          store.getAlignmentAttr(), cir::SyncScopeKindAttr(),
          cir::MemOrderAttr(), cir::TBAAAttr());
      store.erase();
    }
    member.erase();
  }
  if (!pun.memset)
    return;
  mlir::OpBuilder builder(pun.memset);
  mlir::Location loc = pun.memset.getLoc();
  mlir::Value zero =
      cir::ConstantOp::create(builder, loc, cir::IntAttr::get(intType, 0));
  auto store = cir::StoreOp::create(
      builder, loc, zero, addr, /*isVolatile=*/false,
      /*is_nontemporal=*/false, slot.getAlignmentAttr(),
      cir::SyncScopeKindAttr(), cir::MemOrderAttr(), cir::TBAAAttr());
  store->setAttr("cir.auto_init", mlir::UnitAttr::get(store.getContext()));
  pun.memset.erase();
  pun.memsetCast.erase();
}

/// Retypes the union locals of `func` that only pun (getUnionPun) and
/// returns how many. A function whose control flow the promotion does not
/// model keeps its locals.
unsigned retypeUnionPuns(cir::FuncOp func) {
  if (func.isDeclaration() || hasUnstructuredFlow(func))
    return 0;
  mlir::DataLayout dataLayout = mlir::DataLayout::closest(func.getOperation());
  llvm::SmallVector<cir::AllocaOp> slots;
  func.walk([&](cir::AllocaOp slot) { slots.push_back(slot); });
  unsigned retyped = 0;
  for (cir::AllocaOp slot : slots) {
    uint64_t bits = 0;
    if (std::optional<UnionPun> pun = getUnionPun(slot, dataLayout, bits)) {
      retypeUnionPun(slot, *pun, bits);
      ++retyped;
    }
  }
  return retyped;
}

} // namespace

void cir::promoteStructuredLocals(cir::FuncOp func,
                                  const PromoteStructuredLocalsOptions &options,
                                  PromoteStructuredLocalsCounts *counts) {
  if (clUnionPuns) {
    unsigned retyped = retypeUnionPuns(func);
    if (counts)
      counts->retypedUnionPuns += retyped;
  }
  if (options.forwardRecords) {
    uint64_t withFill = 0;
    uint64_t forwarded = forwardRecordStores(
        func, options.forwardRecordsAutoVarInit || clForwardRecordsAutoVarInit,
        withFill);
    if (counts) {
      counts->forwardedRecords += forwarded;
      counts->forwardedRecordsWithFill += withFill;
    }
  }
  promoteFunction(func, options, counts);
  // After promotion: a member address passed through a local, such as an
  // inlined constructor's `this`, is then an SSA value.
  if (options.forwardMembers || options.forwardCopies ||
      options.forwardCopiesWhole) {
    uint64_t newOpResults = 0, fromCopies = 0, fromWhole = 0, erasedLocals = 0;
    uint64_t forwarded = forwardMemberStores(
        func, newOpResults, options.forwardCopies || options.forwardCopiesWhole,
        options.forwardCopiesWhole, fromCopies, fromWhole, erasedLocals);
    if (counts) {
      counts->forwardedMembers += forwarded - fromCopies - fromWhole;
      counts->forwardedCopies += fromCopies;
      counts->forwardedWhole += fromWhole;
      counts->erasedLocals += erasedLocals;
      counts->newOpResults += newOpResults;
    }
  }
  if (options.splitCopies) {
    unsigned split = splitArgumentCopies(func);
    if (counts)
      counts->splitCopies += split;
  }
}

namespace {

struct StructuredMem2RegPass
    : public impl::StructuredMem2RegBase<StructuredMem2RegPass> {
  using StructuredMem2RegBase::StructuredMem2RegBase;

  void runOnOperation() override {
    PromoteStructuredLocalsOptions options;
    options.abiSafeTypesOnly = abiSafeTypesOnly;
    options.remarks = remarks;
    options.opResults = opResults;
    options.forwardRecords = forwardRecords;
    options.forwardMembers = forwardMembers;
    options.forwardCopies = forwardCopies;
    options.forwardRecordsAutoVarInit = forwardRecordsAutoVarInit;
    options.forwardCopiesWhole = forwardCopiesWhole;
    options.splitCopies = splitCopies;
    PromoteStructuredLocalsCounts counts;
    cir::promoteStructuredLocals(getOperation(), options, &counts);
    auto get = [&](Refusal why) {
      return counts.slots[static_cast<unsigned>(why)];
    };
    numPromoted += get(Refusal::None);
    numForwardedRecords += counts.forwardedRecords;
    numForwardedMembers += counts.forwardedMembers;
    numForwardedRecordsWithFill += counts.forwardedRecordsWithFill;
    numAutoVarInitFills += counts.autoVarInitFills;
    numForwardedCopies += counts.forwardedCopies;
    numForwardedWhole += counts.forwardedWhole;
    numSplitCopies += counts.splitCopies;
    numErasedLocals += counts.erasedLocals;
    numRetypedUnionPuns += counts.retypedUnionPuns;
    numNewBlockArguments += counts.newBlockArguments;
    numNewOpResults += counts.newOpResults;
    numRefusedType += get(Refusal::Type) + get(Refusal::Placement);
    numRefusedUse += get(Refusal::Use);
    numRefusedRegionOp += get(Refusal::RegionOp);
    numRefusedFunction += get(Refusal::Function);
    numRefusedExitValue += get(Refusal::ExitValue);
    numRefusedLoopCarried += get(Refusal::LoopCarried);
    numRefusedCaseEntry += get(Refusal::CaseEntry);
    numRefusedMultiLevelExit += get(Refusal::MultiLevelExit);
    numRefusedException += get(Refusal::Exception);
    numRefusedDepth += get(Refusal::Depth);
    if (get(Refusal::None) == 0 && counts.forwardedRecords == 0 &&
        counts.forwardedMembers == 0 && counts.autoVarInitFills == 0 &&
        counts.forwardedCopies == 0 && counts.forwardedWhole == 0 &&
        counts.erasedLocals == 0 && counts.retypedUnionPuns == 0 &&
        counts.splitCopies == 0)
      markAllAnalysesPreserved();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createStructuredMem2RegPass() {
  return std::make_unique<StructuredMem2RegPass>();
}
