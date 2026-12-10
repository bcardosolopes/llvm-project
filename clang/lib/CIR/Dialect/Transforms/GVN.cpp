//===- GVN.cpp - Value numbering on structured ClangIR --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Value numbering for one structured ClangIR function, in the compile before
// the object is written (slot (a)).
//
// The walk follows the dominance tree of every region and enters nested
// regions in place, so an op anywhere under `cir.if`, `cir.scope`, a loop or
// `cir.try` sees the values of the code that dominates it. Three tables are
// scoped to that walk:
//
// - ops without memory effects (and calls with `side_effect(const)`), keyed
//   by the op, as MLIR's CSE does;
// - loads, keyed by address and type, which also hold what the latest store
//   to that address wrote;
// - other read-only ops and `side_effect(pure)` calls.
//
// Memory is EarlyCSE's scheme with one change: instead of one generation
// counter, every write goes into a log, and an entry from the load table is
// used only if no write logged since it may alias its location. The alias
// model is per unit and syntactic: an address is an object (a local, a
// global, an argument, or unknown) and a path of record fields and constant
// indices. Distinct locals and globals are disjoint, a local is disjoint from
// what the arguments point to, a local whose address never leaves the
// function is disjoint from every unknown pointer and every call, and two
// paths that pick different fields of one record are disjoint. Unions,
// casts and base or derived class addresses forget the path.
//
// The regions of `cir.if` and `cir.ternary` and the bodies of `cir.scope`,
// `cir.try` and `cir.cleanup.scope` start from the state before their op.
// Loops, switches and cases start from that state minus everything the
// whole op may write; after any region op, everything it may write is
// logged. Values defined in a region are dropped when the walk leaves it.
// Handlers, cleanups and the regions of ops the walk does not model are left
// as they are: FlattenCFG copies and compares cleanups.
//
// Nothing moves: a later op takes an earlier value, so no op is hoisted
// across a `cir.try` or a cleanup.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/GVN.h"
#include "LoopAnalysis.h"
#include "PassDetail.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/OperationSupport.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/MovedLoads.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/ScopedHashTable.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/RecyclingAllocator.h"
#include <memory>
#include <vector>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRGVN
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// Equal ops, as MLIR's CSE compares them: same name, operands, attributes,
/// properties and result types; locations do not count.
struct OpInfo : public llvm::DenseMapInfo<Operation *> {
  static unsigned getHashValue(const Operation *opC) {
    return OperationEquivalence::computeHash(
        const_cast<Operation *>(opC),
        /*hashOperands=*/OperationEquivalence::directHashValue,
        /*hashResults=*/OperationEquivalence::ignoreHashValue,
        OperationEquivalence::IgnoreLocations);
  }
  static bool isEqual(const Operation *lhsC, const Operation *rhsC) {
    auto *lhs = const_cast<Operation *>(lhsC);
    auto *rhs = const_cast<Operation *>(rhsC);
    if (lhs == rhs)
      return true;
    if (lhs == getTombstoneKey() || lhs == getEmptyKey() ||
        rhs == getTombstoneKey() || rhs == getEmptyKey())
      return false;
    return OperationEquivalence::isEquivalentTo(
        lhs, rhs, OperationEquivalence::IgnoreLocations);
  }
};

/// A load's key: its address and the type it reads.
struct LoadKey {
  Value addr;
  Type type;
};

struct LoadKeyInfo {
  static LoadKey getEmptyKey() {
    return {llvm::DenseMapInfo<Value>::getEmptyKey(), Type()};
  }
  static LoadKey getTombstoneKey() {
    return {llvm::DenseMapInfo<Value>::getTombstoneKey(), Type()};
  }
  static unsigned getHashValue(const LoadKey &k) {
    return llvm::hash_combine(llvm::DenseMapInfo<Value>::getHashValue(k.addr),
                              k.type.getAsOpaquePointer());
  }
  static bool isEqual(const LoadKey &a, const LoadKey &b) {
    return a.addr == b.addr && a.type == b.type;
  }
};

/// A value the load table offers: what a load read, or what a store wrote,
/// and the log length when it did.
struct Avail {
  Value value;
  unsigned since = 0;
  bool fromStore = false;
};

/// An earlier read-only op and the log length when it ran.
struct ReadAvail {
  Operation *op = nullptr;
  unsigned since = 0;
};

/// One step from a pointer to a pointer into the same object.
struct Step {
  /// A record field; an element of an array type, inside its bounds; a
  /// constant stride, only straight from the object's own address.
  enum Kind : uint8_t { Member, Element, Stride };
  Kind kind;
  int64_t index;
  /// The record a member is picked from, the array type of an element, or
  /// the element type of a stride.
  Type type;
  bool operator==(const Step &o) const {
    return kind == o.kind && index == o.index && type == o.type;
  }
  bool operator!=(const Step &o) const { return !(*this == o); }
};

/// What an address points into.
struct Loc {
  enum Kind : uint8_t { Unknown, Alloca, Global, Arg };
  Kind kind = Unknown;
  /// For an unknown address: whether it may point into a local whose address
  /// does not escape (the walk to its object gave up).
  bool anyLocal = false;
  Operation *alloca = nullptr;
  mlir::StringAttr global;
  Value arg;
  /// Whether `path` says where in the object the address is.
  bool pathKnown = false;
  llvm::SmallVector<Step, 4> path;
};

/// How much a logged write may change.
enum class Reach : uint8_t {
  /// One location.
  Location,
  /// Anything code outside this function can name: globals, what the
  /// arguments point to, unknown pointers and locals whose address
  /// escaped. A call or an unmodeled op that is not handed a local's
  /// address cannot write it.
  Escaped,
  /// Anything, locals included: a block joined from several predecessors,
  /// or a region op whose regions are not modeled.
  Everything,
};

/// A write the log holds, with the type written when it is known.
struct Clobber {
  Reach reach = Reach::Location;
  Loc loc;
  Type type;
};

Clobber everything() { return Clobber{Reach::Everything, {}, {}}; }
Clobber escapedMemory() { return Clobber{Reach::Escaped, {}, {}}; }

/// Everything an op may write.
struct Summary {
  /// Location, if `writes` lists every write; otherwise how far the op may
  /// write beyond them.
  Reach reach = Reach::Location;
  llvm::SmallVector<Clobber, 4> writes;
  bool unbounded() const { return reach != Reach::Location; }
};

/// The region ops whose control flow the walk models; any other op with a
/// non-empty region may write anything.
bool isStructured(Operation *op) {
  return mlir::isa<cir::IfOp, cir::TernaryOp, cir::ScopeOp, cir::WhileOp,
                   cir::DoWhileOp, cir::ForOp, cir::SwitchOp, cir::CaseOp,
                   cir::TryOp, cir::CleanupScopeOp>(op);
}

/// Whether `region` of `op` starts from the state before `op`: it runs once,
/// entered from `op`'s block. Every other region may also be entered from
/// another of `op`'s regions (a loop's next iteration, a case's fallthrough,
/// a handler or a cleanup after a throw or at the end of a scope).
bool startsFromParent(Operation *op, Region &region) {
  if (mlir::isa<cir::IfOp, cir::TernaryOp>(op))
    return true;
  // A scope's cleanup region runs when the scope is left.
  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op))
    return &region == &scope.getScopeRegion();
  if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op))
    return &region == &tryOp.getTryRegion();
  if (auto scope = mlir::dyn_cast<cir::CleanupScopeOp>(op))
    return &region == &scope.getBody();
  return false;
}

/// Whether a value of `type` may replace a load before CallConvLowering: the
/// types every Android ABI passes and returns as they are, in one register
/// of their own size (structured mem2reg's rule). CallConvLowering coerces
/// aggregates, vectors, complex numbers, _BitInt and 128-bit integers, half
/// and long double through memory, and a load it finds is cheaper than a
/// value it must spill.
bool isPromotedBeforeABI(mlir::Type type) {
  if (mlir::isa<cir::BoolType, cir::PointerType, cir::SingleType,
                cir::DoubleType>(type))
    return true;
  if (auto integer = mlir::dyn_cast<cir::IntType>(type))
    return llvm::is_contained({8u, 16u, 32u, 64u}, integer.getWidth());
  return false;
}

/// Whether the pointer `value` reaches, through the loads, casts and pointer
/// strides CallConvLowering's findAlloca walks back through, the address of a
/// memory operation on a type CallConvLowering coerces. That walk aligns the
/// coercion by the first alloca it reaches; a load of the pointer replaced by
/// a stored value would make it reach another one (structured mem2reg's
/// rule for slots).
bool feedsCoercedAddress(Value value) {
  llvm::SmallVector<Value> worklist{value};
  llvm::SmallPtrSet<Value, 8> seen;
  while (!worklist.empty()) {
    Value v = worklist.pop_back_val();
    if (!seen.insert(v).second)
      continue;
    for (OpOperand &use : v.getUses()) {
      Operation *user = use.getOwner();
      if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
        worklist.push_back(cast.getResult());
      } else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
        if (stride.getBase() == v)
          worklist.push_back(stride.getResult());
      } else if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (load.getAddr() != v)
          continue;
        if (!isPromotedBeforeABI(load.getType()))
          return true;
        worklist.push_back(load.getResult());
      } else if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == v &&
            !isPromotedBeforeABI(store.getValue().getType()))
          return true;
      } else if (mlir::isa<cir::CopyOp>(user)) {
        return true;
      }
    }
  }
  return false;
}

/// The ops a whole value of a type CallConvLowering coerces flows through to
/// where CallConvLowering looks for the memory it was loaded from (findAddr
/// and findAlloca in LowerFunction.cpp follow loads and casts).
template <typename Fn> static bool anyValueUser(Value value, Fn &&fn) {
  llvm::SmallVector<Value, 4> worklist{value};
  llvm::SmallPtrSet<Value, 4> seen;
  while (!worklist.empty()) {
    Value v = worklist.pop_back_val();
    if (!seen.insert(v).second)
      continue;
    for (OpOperand &use : v.getUses()) {
      if (auto cast = mlir::dyn_cast<cir::CastOp>(use.getOwner())) {
        worklist.push_back(cast.getResult());
        continue;
      }
      if (fn(use))
        return true;
    }
  }
  return false;
}

/// Whether CallConvLowering may hand a callee the memory `load` reads rather
/// than a copy of the value: a whole record (or another type it coerces)
/// given to a call. An argument passed indirectly, a C++ record not trivial
/// for calls (such as `std::function`) or one too large for registers, gets
/// the address the value was loaded from when the argument is a temporary
/// (findAddr in LowerFunction.cpp). The callee may then write the object: a
/// move constructor moves from it, and the caller still destroys it.
bool handedToCall(cir::LoadOp load) {
  if (isPromotedBeforeABI(load.getType()))
    return false;
  // A value of such a type can only be an argument of a call, never its
  // callee.
  return anyValueUser(load.getResult(), [](OpOperand &use) {
    return mlir::isa<cir::CallOp, cir::TryCallOp>(use.getOwner());
  });
}

/// Whether `load` reads a whole value a function returns: one of a type
/// returned through memory makes the memory it was loaded from the caller's
/// result slot (findAlloca in LowerFunction.cpp, for indirect returns).
bool returned(cir::LoadOp load) {
  if (isPromotedBeforeABI(load.getType()))
    return false;
  return anyValueUser(load.getResult(), [](OpOperand &use) {
    return mlir::isa<cir::ReturnOp>(use.getOwner());
  });
}

/// Address arithmetic that ClangIR does not mark `Pure`: it computes an
/// address from its operands and touches no memory. A base or derived class
/// address adds a constant offset, behind a null check unless `nonnull`; the
/// flag is an attribute, so a checked and an unchecked one never number
/// alike.
bool isAddressOp(Operation *op) {
  return mlir::isa<cir::GetElementOp, cir::BaseClassAddrOp,
                   cir::DerivedClassAddrOp>(op);
}

/// Pure, deterministic, non-convergent, non-trapping, register-only LLVM
/// intrinsics safe for GVN value numbering and zero-clobber summarization.
/// Explicitly excludes time/SM-varying registers (`clock*`, `globaltimer`,
/// `warpid`, `smid`, `rdtsc`, `rdrand`), convergent/sync ops (`barrier*`,
/// `shfl*`, `vote*`, `mfence`), and anything with pointer operands or results.
struct PureIntrinsicCache {
  std::unique_ptr<llvm::LLVMContext> ctx;
  llvm::StringMap<bool> tablegenPure;
};

static bool isFloatOrFloatVec(Type t) {
  if (auto vec = mlir::dyn_cast<cir::VectorType>(t))
    t = vec.getElementType();
  return mlir::isa<cir::SingleType, cir::DoubleType, cir::FP16Type,
                   cir::BF16Type, cir::LongDoubleType>(t);
}

/// True when `op` is a pure, non-convergent, non-preemption-varying
/// `cir.call_llvm_intrinsic` safe to value-number across dominating uses.
/// Applies the explicit denylist (hardware timers, GPU PC/shader/LDS queries,
/// GPU sync/warp ops, and SSA/EH/debug/experimental metadata intrinsics)
/// BEFORE delegating to `cir::loopopt::isPureLLVMIntrinsic` or querying LLVM
/// TableGen's `IntrNoMem` attributes for non-speculative dominating GVN.
bool isPureLLVMIntrinsic(Operation *op, PureIntrinsicCache &cache,
                         bool inStrictFPFunc) {
  auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op);
  if (!intr || intr->getNumResults() == 0 ||
      cir::loopopt::hasStrictFPConstraints(intr))
    return false;
  if (inStrictFPFunc &&
      (llvm::any_of(intr->getOperandTypes(), isFloatOrFloatVec) ||
       llvm::any_of(intr->getResultTypes(), isFloatOrFloatVec)))
    return false;
  llvm::StringRef name = intr.getIntrinsicName();
  // Explicit denylist checked BEFORE `cir::loopopt::isPureLLVMIntrinsic` and
  // TableGen: hardware clocks, GPU PC/shader/LDS state, sync/warp ops, and
  // SSA/EH/debug/experimental metadata intrinsics.
  if (name.starts_with("nvvm.barrier") || name.starts_with("nvvm.bar.") ||
      name.starts_with("nvvm.membar.") || name.starts_with("nvvm.fence.") ||
      name.starts_with("nvvm.mbarrier.") ||
      name.starts_with("nvvm.cp.async.") || name.starts_with("nvvm.atomic.") ||
      name.starts_with("nvvm.shfl.") || name.starts_with("nvvm.vote.") ||
      name.starts_with("nvvm.match.") || name.starts_with("nvvm.redux.") ||
      name.starts_with("nvvm.wgmma.") || name.starts_with("nvvm.tcgen05.") ||
      name.starts_with("nvvm.cluster.") || name == "nvvm.elect.sync" ||
      name.starts_with("amdgcn.s.") || name == "amdgcn.ps.live" ||
      name == "amdgcn.dead" || name == "amdgcn.lds.param.load" ||
      name == "ppc.mftbu" || name == "ppc.mftb" || name.starts_with("eh.") ||
      name.starts_with("seh.") || name.starts_with("coro.") ||
      name.starts_with("dbg.") || name.starts_with("experimental.") ||
      name == "ssa.copy" || name == "is.constant" || name == "annotation" ||
      name == "var.annotation" || name == "ptr.annotation")
    return false;
  if (cir::loopopt::isPureLLVMIntrinsic(op))
    return true;
  // Reject any remaining GPU sregs not on the architectural allowlist in
  // `cir::loopopt::isPureLLVMIntrinsic` (`smid`, `warpid`, `clock*`, etc.).
  if (name.starts_with("nvvm.read.ptx.sreg."))
    return false;
  auto isScalarOrVec = [](Type t) {
    if (auto vec = mlir::dyn_cast<cir::VectorType>(t))
      t = vec.getElementType();
    return mlir::isa<cir::IntType, cir::BoolType, cir::SingleType,
                     cir::DoubleType, cir::FP16Type, cir::BF16Type,
                     cir::LongDoubleType>(t);
  };
  auto isIntOrBool = [](Type t) {
    if (auto vec = mlir::dyn_cast<cir::VectorType>(t))
      t = vec.getElementType();
    return mlir::isa<cir::IntType, cir::BoolType>(t);
  };
  auto isPureResultType = [&](Type t) {
    if (isScalarOrVec(t))
      return true;
    // Allow `{int, bool}` records returned by `*.with.overflow`.
    if (auto rec = mlir::dyn_cast<cir::RecordType>(t))
      return rec.isComplete() && rec.getMembers().size() == 2 &&
             llvm::all_of(rec.getMembers(), isIntOrBool);
    return false;
  };
  if (!llvm::all_of(intr->getOperandTypes(), isScalarOrVec) ||
      !llvm::all_of(intr->getResultTypes(), isPureResultType))
    return false;
  auto it = cache.tablegenPure.find(name);
  if (it != cache.tablegenPure.end())
    return it->second;
  bool pure = false;
  llvm::Intrinsic::ID id =
      llvm::Intrinsic::lookupIntrinsicID(("llvm." + name).str());
  if (id != llvm::Intrinsic::not_intrinsic) {
    if (!cache.ctx)
      cache.ctx = std::make_unique<llvm::LLVMContext>();
    llvm::AttributeSet fn = llvm::Intrinsic::getFnAttributes(*cache.ctx, id);
    pure = !fn.hasAttribute(llvm::Attribute::Convergent) &&
           !fn.hasAttribute(llvm::Attribute::NoReturn) &&
           fn.getMemoryEffects() == llvm::MemoryEffects::none() &&
           fn.hasAttribute(llvm::Attribute::NoUnwind) &&
           fn.hasAttribute(llvm::Attribute::WillReturn) &&
           fn.hasAttribute(llvm::Attribute::NoFree) &&
           fn.hasAttribute(llvm::Attribute::NoSync) &&
           fn.hasAttribute(llvm::Attribute::NoCallback);
  }
  cache.tablegenPure.try_emplace(name, pure);
  return pure;
}

/// Whether the walk leaves `region` of `op` as it is: handlers, cleanups and
/// the regions of ops it does not model. FlattenCFG copies cleanups to each
/// landing pad and exit and compares them to share landing pads; a cleanup
/// that took values from outside it broke that lowering (opencv's array
/// cleanups).
bool isLeftAlone(Operation *op, Region &region) {
  if (!isStructured(op))
    return true;
  if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op))
    return &region != &tryOp.getTryRegion();
  if (auto scope = mlir::dyn_cast<cir::CleanupScopeOp>(op))
    return &region != &scope.getBody();
  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op))
    return &region != &scope.getScopeRegion();
  return false;
}

bool hasNonEmptyRegion(Operation *op) {
  return llvm::any_of(op->getRegions(), [](Region &r) { return !r.empty(); });
}

/// A call without memory effects or with only reads, by its `side_effect`.
/// A call that may throw is left to its general effects.
std::optional<cir::SideEffect> callSideEffect(Operation *op) {
  auto call = mlir::dyn_cast<cir::CallOp>(op);
  if (!call || call.getException() || hasNonEmptyRegion(op))
    return std::nullopt;
  return call.getSideEffect();
}

class GVN {
public:
  GVN(cir::FuncOp func, DominanceInfo &dom, bool memory, bool abiSafeTypes,
      unsigned maxScan, bool remarks)
      : func(func), dom(dom), memory(memory), abiSafeTypes(abiSafeTypes),
        maxScan(maxScan), remarks(remarks),
        inStrictFPFunc(cir::loopopt::hasStrictFPFuncAttr(func)),
        module(func->getParentOfType<mlir::ModuleOp>()) {}

  void run() { processRegion(func.getBody()); }

  unsigned numPure = 0, numLoads = 0, numForwarded = 0, numReadOnly = 0;

private:
  using PureAlloc = llvm::RecyclingAllocator<
      llvm::BumpPtrAllocator,
      llvm::ScopedHashTableVal<Operation *, Operation *>>;
  using PureMap =
      llvm::ScopedHashTable<Operation *, Operation *, OpInfo, PureAlloc>;
  using ReadAlloc = llvm::RecyclingAllocator<
      llvm::BumpPtrAllocator, llvm::ScopedHashTableVal<Operation *, ReadAvail>>;
  using ReadMap =
      llvm::ScopedHashTable<Operation *, ReadAvail, OpInfo, ReadAlloc>;
  using LoadAlloc =
      llvm::RecyclingAllocator<llvm::BumpPtrAllocator,
                               llvm::ScopedHashTableVal<LoadKey, Avail>>;
  using LoadMap = llvm::ScopedHashTable<LoadKey, Avail, LoadKeyInfo, LoadAlloc>;

  cir::FuncOp func;
  DominanceInfo &dom;
  bool memory;
  bool abiSafeTypes;
  unsigned maxScan;
  bool remarks;
  bool inStrictFPFunc;
  mlir::ModuleOp module;
  PureIntrinsicCache intrinsicCache;

  PureMap pure;
  ReadMap reads;
  LoadMap loads;
  std::vector<Clobber> log;
  llvm::DenseMap<Value, Loc> locs;
  llvm::DenseMap<Operation *, bool> escaped;
  llvm::DenseMap<Operation *, bool> callerObjects;
  llvm::DenseMap<Operation *, Summary> summaries;
  llvm::DenseMap<mlir::StringAttr, std::pair<bool, bool>> globalKinds;

  //===--------------------------------------------------------------------===//
  // The walk.
  //===--------------------------------------------------------------------===//

  void processRegion(Region &region) {
    if (region.empty())
      return;
    if (region.hasOneBlock()) {
      processBlock(&region.front());
      return;
    }
    walkDomNode(dom.getRootNode(&region));
  }

  /// A block of the dominance tree walk, with the scopes it opened.
  struct DomFrame {
    llvm::DomTreeNodeBase<Block> *node;
    llvm::DomTreeNodeBase<Block>::const_iterator child;
    size_t mark;
    PureMap::ScopeTy pureScope;
    ReadMap::ScopeTy readScope;
    LoadMap::ScopeTy loadScope;
    DomFrame(llvm::DomTreeNodeBase<Block> *node, size_t mark, PureMap &pure,
             ReadMap &reads, LoadMap &loads)
        : node(node), child(node->begin()), mark(mark), pureScope(pure),
          readScope(reads), loadScope(loads) {}
  };

  /// Walks the dominance tree with a stack of its own: a region may have
  /// thousands of blocks.
  void walkDomNode(llvm::DomTreeNodeBase<Block> *root) {
    std::vector<std::unique_ptr<DomFrame>> stack;
    auto enter = [&](llvm::DomTreeNodeBase<Block> *node) {
      stack.push_back(
          std::make_unique<DomFrame>(node, log.size(), pure, reads, loads));
      Block *idom = node->getIDom() ? node->getIDom()->getBlock() : nullptr;
      Block *block = node->getBlock();
      // A block reached from more than its dominator does not see the
      // dominator's memory.
      if (idom && block->getSinglePredecessor() != idom)
        log.push_back(everything());
      processOps(block);
    };
    enter(root);
    while (!stack.empty()) {
      DomFrame &top = *stack.back();
      if (top.child != top.node->end()) {
        enter(*top.child++);
        continue;
      }
      log.resize(top.mark);
      stack.pop_back();
    }
  }

  void processBlock(Block *block) {
    PureMap::ScopeTy pureScope(pure);
    ReadMap::ScopeTy readScope(reads);
    LoadMap::ScopeTy loadScope(loads);
    size_t mark = log.size();
    processOps(block);
    log.resize(mark);
  }

  void processOps(Block *block) {
    for (Operation &op : llvm::make_early_inc_range(*block))
      visit(&op);
  }

  void visit(Operation *op) {
    if (hasNonEmptyRegion(op)) {
      // A copy: the walk below adds the summaries of nested ops.
      Summary summary = summarize(op);
      for (Region &region : op->getRegions()) {
        if (region.empty() || isLeftAlone(op, region))
          continue;
        size_t mark = log.size();
        if (!startsFromParent(op, region))
          append(summary);
        processRegion(region);
        log.resize(mark);
      }
      append(summary);
      return;
    }
    if (numberPure(op))
      return;
    if (memory) {
      if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
        visitLoad(load);
        return;
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
        visitStore(store);
        return;
      }
      if (numberReadOnly(op))
        return;
      append(leafEffects(op));
    }
  }

  /// Whether a result of `op` is used in a region the walk leaves alone:
  /// replacing it would change a handler or a cleanup.
  static bool usedWhereLeftAlone(Operation *op) {
    Region *home = op->getParentRegion();
    for (Operation *user : op->getUsers()) {
      for (Region *region = user->getParentRegion(); region && region != home;
           region = region->getParentRegion()) {
        Operation *parent = region->getParentOp();
        if (parent && isLeftAlone(parent, *region))
          return true;
      }
    }
    return false;
  }

  /// Replaces `op` by `with` unless that changes a handler or a cleanup;
  /// false if it did not.
  bool replace(Operation *op, mlir::ValueRange with) {
    if (usedWhereLeftAlone(op))
      return false;
    // `cir.copy` must not get the same source and destination.
    auto replaced = [&](Value v) {
      if (auto result = mlir::dyn_cast<OpResult>(v);
          result && result.getOwner() == op)
        return with[result.getResultNumber()];
      return v;
    };
    for (Operation *user : op->getUsers())
      if (auto copy = mlir::dyn_cast<cir::CopyOp>(user))
        if (replaced(copy.getSrc()) == replaced(copy.getDst()))
          return false;
    op->replaceAllUsesWith(with);
    op->erase();
    return true;
  }

  //===--------------------------------------------------------------------===//
  // Ops without memory effects.
  //===--------------------------------------------------------------------===//

  /// True when `op` depends on or affects the floating-point environment
  /// (`strictfp` op attributes or a floating-point op inside a `strictfp`
  /// function) and therefore cannot be value-numbered across calls such as
  /// `fesetround`.
  bool isStrictFPUnnumberable(Operation *op) const {
    if (cir::loopopt::hasStrictFPConstraints(op))
      return true;
    if (!inStrictFPFunc)
      return false;
    return llvm::any_of(op->getOperandTypes(), isFloatOrFloatVec) ||
           llvm::any_of(op->getResultTypes(), isFloatOrFloatVec);
  }

  bool isNumberablePure(Operation *op) {
    // A call holds an empty cleanup region.
    if (op->getNumResults() == 0 || hasNonEmptyRegion(op) ||
        op->hasTrait<OpTrait::IsTerminator>() || isStrictFPUnnumberable(op))
      return false;
    // A thread-local address is per thread; keep each one.
    if (auto global = mlir::dyn_cast<cir::GetGlobalOp>(op))
      if (global.getTls())
        return false;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op))
      return call.getCallee() && callSideEffect(op) == cir::SideEffect::Const;
    return isAddressOp(op) || isMemoryEffectFree(op) ||
           isPureLLVMIntrinsic(op, intrinsicCache, inStrictFPFunc);
  }

  /// Numbers `op` if it has no memory effects; true if it did.
  bool numberPure(Operation *op) {
    if (!isNumberablePure(op))
      return false;
    if (Operation *existing = pure.lookup(op)) {
      if (replace(op, existing->getResults()))
        ++numPure;
      return true;
    }
    pure.insert(op, op);
    return true;
  }

  //===--------------------------------------------------------------------===//
  // Loads, stores and read-only ops.
  //===--------------------------------------------------------------------===//

  void visitLoad(cir::LoadOp load) {
    if (load.getIsVolatile() || load.getMemOrder()) {
      // Ordered accesses order what comes after them; another thread sees
      // only what escaped.
      log.push_back(escapedMemory());
      return;
    }
    LoadKey key{load.getAddr(), load.getType()};
    Avail avail = loads.lookup(key);
    if (avail.value && !load.getIsNontemporal() && mayReplace(load, avail) &&
        !clobberedSince(avail.since, locate(key.addr), key.type) &&
        replace(load, avail.value)) {
      ++(avail.fromStore ? numForwarded : numLoads);
      return;
    }
    loads.insert(key, Avail{load.getResult(), unsigned(log.size()), false});
  }

  /// Whether CallConvLowering, which runs later, allows `avail` in place of
  /// `load`.
  bool mayReplace(cir::LoadOp load, const Avail &avail) {
    // CallConvLowering loads a member function pointer again where a call or
    // a return uses it, and does not store it there first; an earlier value
    // would make it read the memory after the writes in between.
    if (!cir::isMovedLoadKeptByCallConvLowering(load.getType()))
      return false;
    if (!abiSafeTypes)
      return true;
    if (!isPromotedBeforeABI(load.getType()))
      return false;
    // An earlier load of the same address leaves findAlloca's walk where it
    // was; a stored value may not.
    return !avail.fromStore || !mlir::isa<cir::PointerType>(load.getType()) ||
           !feedsCoercedAddress(load.getResult());
  }

  void visitStore(cir::StoreOp store) {
    if (store.getIsVolatile() || store.getMemOrder()) {
      log.push_back(escapedMemory());
      log.push_back(Clobber{Reach::Location, locate(store.getAddr()),
                            store.getValue().getType()});
      return;
    }
    Value value = store.getValue();
    log.push_back(
        Clobber{Reach::Location, locate(store.getAddr()), value.getType()});
    loads.insert({store.getAddr(), value.getType()},
                 Avail{value, unsigned(log.size()), true});
  }

  bool isNumberableReadOnly(Operation *op) {
    if (op->getNumResults() == 0 || hasNonEmptyRegion(op) ||
        op->hasTrait<OpTrait::IsTerminator>() || isStrictFPUnnumberable(op))
      return false;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op))
      return call.getCallee() && callSideEffect(op) == cir::SideEffect::Pure;
    if (mlir::isa<cir::GetBitfieldOp>(op))
      return !mlir::cast<cir::GetBitfieldOp>(op).getIsVolatile();
    auto iface = mlir::dyn_cast<MemoryEffectOpInterface>(op);
    if (!iface)
      return false;
    llvm::SmallVector<MemoryEffects::EffectInstance> effects;
    iface.getEffects(effects);
    return !effects.empty() &&
           llvm::all_of(effects, [](const MemoryEffects::EffectInstance &e) {
             return mlir::isa<MemoryEffects::Read>(e.getEffect());
           });
  }

  /// Numbers a read-only op; true if it did. It is reused only when nothing
  /// was written since: what it reads is not modeled.
  bool numberReadOnly(Operation *op) {
    if (!isNumberableReadOnly(op))
      return false;
    ReadAvail avail = reads.lookup(op);
    if (avail.op && log.size() == avail.since &&
        replace(op, avail.op->getResults())) {
      ++numReadOnly;
      return true;
    }
    reads.insert(op, ReadAvail{op, unsigned(log.size())});
    return true;
  }

  //===--------------------------------------------------------------------===//
  // What ops write.
  //===--------------------------------------------------------------------===//

  void append(const Summary &summary) {
    if (summary.reach == Reach::Everything) {
      log.push_back(everything());
      return;
    }
    if (summary.reach == Reach::Escaped)
      log.push_back(escapedMemory());
    log.insert(log.end(), summary.writes.begin(), summary.writes.end());
  }

  /// Widens `s` to `reach`. Writes to named locations stay listed when the
  /// summary only reaches escaped memory: they may be to locals.
  static void widen(Summary &s, Reach reach) {
    if (reach <= s.reach)
      return;
    s.reach = reach;
    if (reach == Reach::Everything)
      s.writes.clear();
  }

  void addWrite(Summary &s, Value addr, Type type) {
    if (s.reach == Reach::Everything)
      return;
    if (!addr || !mlir::isa<cir::PointerType>(addr.getType())) {
      widen(s, Reach::Everything);
      return;
    }
    s.writes.push_back(Clobber{Reach::Location, locate(addr), type});
    if (s.writes.size() > 64)
      widen(s, Reach::Everything);
  }

  static void forgetPath(Clobber &c) {
    c.loc.pathKnown = false;
    c.loc.path.clear();
  }

  void merge(Summary &into, const Summary &from) {
    widen(into, from.reach);
    if (into.reach == Reach::Everything)
      return;
    for (const Clobber &c : from.writes) {
      into.writes.push_back(c);
      if (into.writes.size() > 64) {
        widen(into, Reach::Everything);
        return;
      }
    }
  }

  /// What an op without regions may write.
  Summary leafEffects(Operation *op) {
    Summary s;
    if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (load.getIsVolatile() || load.getMemOrder())
        widen(s, Reach::Escaped);
      return s;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (store.getIsVolatile() || store.getMemOrder())
        widen(s, Reach::Escaped);
      addWrite(s, store.getAddr(), store.getValue().getType());
      return s;
    }
    if (mlir::isa<cir::DebugDeclareOp, cir::DebugValueOp>(op))
      return s;
    // The object's value is undefined before and after its lifetime, as
    // after a write of something unknown.
    if (auto start = mlir::dyn_cast<cir::LifetimeStartOp>(op)) {
      addWrite(s, start.getAddr(), Type());
      return s;
    }
    if (auto end = mlir::dyn_cast<cir::LifetimeEndOp>(op)) {
      addWrite(s, end.getAddr(), Type());
      return s;
    }
    if (std::optional<cir::SideEffect> effect = callSideEffect(op))
      if (*effect != cir::SideEffect::All)
        return s;
    // An atomic operation with a memory order orders what other threads see,
    // as an ordered load or store does.
    if (mlir::isa<cir::AtomicFetchOp, cir::AtomicXchgOp, cir::AtomicCmpXchgOp,
                  cir::AtomicTestAndSetOp, cir::AtomicClearOp,
                  cir::AtomicFenceOp>(op) ||
        op->hasAttr("mem_order"))
      widen(s, Reach::Escaped);
    // A call with an unwind edge, after FlattenCFG: a terminator without
    // MemoryEffectOpInterface, which may write all memory a call may.
    if (mlir::isa<cir::TryCallOp>(op)) {
      widen(s, Reach::Escaped);
      return s;
    }
    if (op->hasTrait<OpTrait::IsTerminator>() &&
        !mlir::isa<MemoryEffectOpInterface>(op))
      return s;
    if (isAddressOp(op) || isMemoryEffectFree(op) ||
        isPureLLVMIntrinsic(op, intrinsicCache, inStrictFPFunc) ||
        mlir::isa<cir::PrefetchOp, cir::AssumeOp, cir::AssumeAlignedOp,
                  cir::AssumeSepStorageOp, cir::AssumeDereferenceableOp>(op))
      return s;
    // Non-side-effect inline asm carrying `cir.asm_readnone` or
    // `cir.asm_readonly` (and no indirect `out` operands) writes and frees no
    // memory, matching LLVM `memory(none)` / `memory(read)` (CIRGenAsm.cpp).
    // The asm itself stays unnumbered so convergent/trapping/fenv behavior is
    // never CSE'd or reordered.
    if (auto asmOp = mlir::dyn_cast<cir::InlineAsmOp>(op))
      if (!asmOp.getSideEffects() &&
          (asmOp->hasAttr("cir.asm_readnone") ||
           asmOp->hasAttr("cir.asm_readonly")) &&
          (asmOp.getAsmOperands().empty() || asmOp.getAsmOperands()[0].empty()))
        return s;
    auto iface = mlir::dyn_cast<MemoryEffectOpInterface>(op);
    if (!iface) {
      if (remarks)
        op->emitRemark("cir-gvn: unmodeled op ") << op->getName();
      // A local the op is not handed escapes, so the op cannot name it.
      widen(s, Reach::Escaped);
      return s;
    }
    llvm::SmallVector<MemoryEffects::EffectInstance> effects;
    iface.getEffects(effects);
    for (const MemoryEffects::EffectInstance &e : effects) {
      if (!mlir::isa<MemoryEffects::Write, MemoryEffects::Free>(e.getEffect()))
        continue;
      if (mlir::isa<SideEffects::AutomaticAllocationScopeResource>(
              e.getResource()))
        continue;
      Value v = e.getValue();
      if (!v || !mlir::isa<cir::PointerType>(v.getType())) {
        widen(s, Reach::Escaped);
        continue;
      }
      addWrite(s, v, Type());
      // A call's effect on an argument covers the whole object it points
      // into, as does freeing it.
      if ((mlir::isa<cir::CallOp>(op) ||
           mlir::isa<MemoryEffects::Free>(e.getEffect())) &&
          !s.writes.empty())
        forgetPath(s.writes.back());
    }
    return s;
  }

  /// What an op with regions may write, all its regions included.
  const Summary &summarize(Operation *op) {
    auto it = summaries.find(op);
    if (it != summaries.end())
      return it->second;
    Summary s;
    if (!isStructured(op)) {
      widen(s, Reach::Everything);
    } else {
      op->walk<WalkOrder::PreOrder>([&](Operation *nested) {
        if (nested == op)
          return WalkResult::advance();
        if (s.reach == Reach::Everything)
          return WalkResult::interrupt();
        if (hasNonEmptyRegion(nested)) {
          if (!isStructured(nested)) {
            widen(s, Reach::Everything);
            return WalkResult::interrupt();
          }
          // Its nested ops come next in this walk.
          return WalkResult::advance();
        }
        merge(s, leafEffects(nested));
        return WalkResult::advance();
      });
    }
    return summaries.try_emplace(op, std::move(s)).first->second;
  }

  //===--------------------------------------------------------------------===//
  // Where addresses point.
  //===--------------------------------------------------------------------===//

  std::optional<int64_t> constantIndex(Value v) {
    auto c = v.getDefiningOp<cir::ConstantOp>();
    if (!c)
      return std::nullopt;
    auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue());
    if (!i)
      return std::nullopt;
    return i.getSInt();
  }

  const Loc &locate(Value addr) {
    auto it = locs.find(addr);
    if (it != locs.end())
      return it->second;
    Loc loc;
    llvm::SmallVector<Step, 4> steps;
    bool known = true;
    bool exhausted = true;
    Value cur = addr;
    for (unsigned depth = 0; depth < 64; ++depth) {
      Operation *def = cur.getDefiningOp();
      if (!def) {
        auto arg = mlir::dyn_cast<BlockArgument>(cur);
        if (arg && arg.getOwner()->isEntryBlock() &&
            arg.getOwner()->getParentOp() == func.getOperation()) {
          loc.kind = Loc::Arg;
          loc.arg = cur;
        }
        exhausted = false;
        break;
      }
      if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
        auto ptrTy = mlir::cast<cir::PointerType>(member.getAddr().getType());
        auto record = mlir::dyn_cast<cir::RecordType>(ptrTy.getPointee());
        if (!record || record.isUnion())
          known = false;
        else
          steps.push_back(
              Step{Step::Member, int64_t(member.getIndex()), record});
        cur = member.getAddr();
        continue;
      }
      if (auto element = mlir::dyn_cast<cir::GetElementOp>(def)) {
        std::optional<int64_t> index = constantIndex(element.getIndex());
        auto baseTy = mlir::cast<cir::PointerType>(element.getBase().getType());
        auto array = mlir::dyn_cast<cir::ArrayType>(baseTy.getPointee());
        if (index && array && *index >= 0 &&
            uint64_t(*index) < uint64_t(array.getSize()))
          steps.push_back(Step{Step::Element, *index, array});
        else
          known = false;
        cur = element.getBase();
        continue;
      }
      if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
        std::optional<int64_t> index = constantIndex(stride.getStride());
        auto ptrTy = mlir::cast<cir::PointerType>(stride.getType());
        if (index)
          steps.push_back(Step{Step::Stride, *index, ptrTy.getPointee()});
        else
          known = false;
        cur = stride.getBase();
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
        if (cast.getKind() != cir::CastKind::bitcast &&
            cast.getKind() != cir::CastKind::array_to_ptrdecay) {
          exhausted = false;
          break;
        }
        known = false;
        cur = cast.getSrc();
        continue;
      }
      if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
        known = false;
        cur = base.getDerivedAddr();
        continue;
      }
      if (auto derived = mlir::dyn_cast<cir::DerivedClassAddrOp>(def)) {
        known = false;
        cur = derived.getBaseAddr();
        continue;
      }
      if (auto aa = mlir::dyn_cast<cir::AssumeAlignedOp>(def)) {
        cur = aa.getPointer();
        continue;
      }
      exhausted = false;
      if (mlir::isa<cir::AllocaOp>(def)) {
        loc.kind = Loc::Alloca;
        loc.alloca = def;
        break;
      }
      if (auto global = mlir::dyn_cast<cir::GetGlobalOp>(def)) {
        if (!global.getTls()) {
          loc.kind = Loc::Global;
          loc.global = global.getNameAttr().getAttr();
        }
        break;
      }
      break;
    }
    // Every op the walk follows is one `escapes` follows too: an address it
    // gave up on may be derived from any local.
    loc.anyLocal = exhausted;
    if (loc.kind != Loc::Unknown) {
      loc.path.assign(steps.rbegin(), steps.rend());
      // A stride from a field or an element may leave it: only a stride
      // from the object's own address keeps the path.
      for (size_t i = 1; i < loc.path.size(); ++i)
        if (loc.path[i].kind == Step::Stride)
          known = false;
      loc.pathKnown = known;
      if (!known)
        loc.path.clear();
    }
    return locs.try_emplace(addr, std::move(loc)).first->second;
  }

  /// Whether the address of a local may be seen by code that does not name
  /// it: stored, passed, returned, or used by an op the walk does not know.
  bool escapes(Operation *alloca) {
    auto it = escaped.find(alloca);
    if (it != escaped.end())
      return it->second;
    bool result = isCallerObject(alloca);
    llvm::SmallVector<Value, 8> worklist{alloca->getResult(0)};
    llvm::SmallPtrSet<Value, 8> seen;
    while (!worklist.empty() && !result) {
      Value v = worklist.pop_back_val();
      if (!seen.insert(v).second)
        continue;
      for (OpOperand &use : v.getUses()) {
        Operation *user = use.getOwner();
        if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
          if (handedToCall(load)) {
            result = true;
            break;
          }
          continue;
        }
        if (mlir::isa<cir::GetBitfieldOp, cir::LifetimeStartOp,
                      cir::LifetimeEndOp, cir::DebugDeclareOp, cir::CmpOp,
                      cir::PrefetchOp, cir::AssumeSepStorageOp,
                      cir::AssumeDereferenceableOp>(user))
          continue;
        if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
          if (use.get() == store.getAddr() && use.get() != store.getValue() &&
              !isIndirectRecord(store.getValue()))
            continue;
          result = true;
          break;
        }
        if (auto set = mlir::dyn_cast<cir::SetBitfieldOp>(user)) {
          if (use.get() == set.getAddr() && use.get() != set.getSrc())
            continue;
          result = true;
          break;
        }
        if (mlir::isa<cir::CopyOp>(user))
          continue;
        if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
          if (use.get() == stride.getBase()) {
            worklist.push_back(stride.getResult());
            continue;
          }
        }
        if (auto element = mlir::dyn_cast<cir::GetElementOp>(user)) {
          if (use.get() == element.getBase()) {
            worklist.push_back(element.getResult());
            continue;
          }
        }
        if (mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp,
                      cir::DerivedClassAddrOp>(user)) {
          worklist.push_back(user->getResult(0));
          continue;
        }
        if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
          if (cast.getKind() == cir::CastKind::bitcast ||
              cast.getKind() == cir::CastKind::array_to_ptrdecay) {
            worklist.push_back(cast.getResult());
            continue;
          }
        }
        if (auto aa = mlir::dyn_cast<cir::AssumeAlignedOp>(user)) {
          if (use.get() == aa.getPointer()) {
            worklist.push_back(aa.getResult());
            continue;
          }
        }
        result = true;
        break;
      }
    }
    escaped[alloca] = result;
    return result;
  }

  /// Whether `value` is a record (or another type CallConvLowering coerces)
  /// that a call returned or the function received. CallConvLowering may
  /// pass the memory it is stored to as the call's result slot, so that the
  /// callee builds the object there and may keep its address (C++17's
  /// guaranteed elision), or make it the caller's temporary.
  bool isIndirectRecord(Value value) {
    if (isPromotedBeforeABI(value.getType()))
      return false;
    if (mlir::isa_and_present<cir::CallOp>(value.getDefiningOp()))
      return true;
    auto arg = mlir::dyn_cast<BlockArgument>(value);
    return arg && arg.getOwner()->isEntryBlock() &&
           arg.getOwner()->getParentOp() == func.getOperation();
  }

  /// Whether CallConvLowering may make `alloca` the caller's memory: the
  /// return slot of a result returned through memory, or any local whose
  /// whole value is returned, which becomes the caller's result slot (the
  /// object being initialized, whose address code the callee calls may hold),
  /// or a local holding a record argument, which becomes the caller's
  /// temporary.
  bool isCallerObject(Operation *alloca) {
    auto it = callerObjects.find(alloca);
    if (it != callerObjects.end())
      return it->second;
    auto allocaOp = mlir::cast<cir::AllocaOp>(alloca);
    bool result = allocaOp.getReturnSlot() &&
                  !isPromotedBeforeABI(allocaOp.getAllocaType());
    for (Operation *user : alloca->getResult(0).getUsers())
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user))
        if (store.getAddr() == alloca->getResult(0) &&
            mlir::isa<BlockArgument>(store.getValue()) &&
            isIndirectRecord(store.getValue()))
          result = true;
    // findAlloca reaches the local through casts and pointer strides.
    if (!result) {
      llvm::SmallVector<Value, 4> worklist{alloca->getResult(0)};
      llvm::SmallPtrSet<Value, 4> seen;
      while (!worklist.empty() && !result) {
        Value v = worklist.pop_back_val();
        if (!seen.insert(v).second)
          continue;
        for (OpOperand &use : v.getUses()) {
          Operation *user = use.getOwner();
          if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
            if (returned(load)) {
              result = true;
              break;
            }
          } else if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
            worklist.push_back(cast.getResult());
          } else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
            if (use.get() == stride.getBase())
              worklist.push_back(stride.getResult());
          }
        }
      }
    }
    callerObjects[alloca] = result;
    return result;
  }

  /// (is a plain global variable, is constant) for a symbol.
  std::pair<bool, bool> globalKind(mlir::StringAttr name) {
    auto it = globalKinds.find(name);
    if (it != globalKinds.end())
      return it->second;
    std::pair<bool, bool> kind{false, false};
    if (module)
      if (auto global = mlir::dyn_cast_if_present<cir::GlobalOp>(
              mlir::SymbolTable::lookupSymbolIn(module, name)))
        kind = {true, global.getConstant()};
    globalKinds[name] = kind;
    return kind;
  }

  bool pathsOverlap(const Loc &a, Type aType, const Loc &b, Type bType) {
    if (!a.pathKnown || !b.pathKnown)
      return true;
    // An access through a stride stays in its element when the path goes on
    // into the element, or when it reads or writes the element type.
    auto inElement = [](const Loc &l, size_t i, Type access) {
      return i + 1 < l.path.size() || access == l.path[i].type;
    };
    size_t n = std::min(a.path.size(), b.path.size());
    for (size_t i = 0; i < n; ++i) {
      const Step &x = a.path[i], &y = b.path[i];
      if (x == y)
        continue;
      if (x.kind != y.kind || x.type != y.type)
        return true;
      // Different fields of one record, different elements of one array
      // (both inside its bounds).
      if (x.kind == Step::Member || x.kind == Step::Element)
        return false;
      // Two strides from one object's address, each access in its element.
      return !(inElement(a, i, aType) && inElement(b, i, bType));
    }
    return true;
  }

  bool mayAlias(const Loc &a, Type aType, const Loc &b, Type bType) {
    if (a.anyLocal || b.anyLocal)
      return true;
    if (a.kind == Loc::Unknown || b.kind == Loc::Unknown) {
      const Loc &known = a.kind == Loc::Unknown ? b : a;
      return !(known.kind == Loc::Alloca && !escapes(known.alloca));
    }
    if (a.kind != b.kind) {
      // A local is none of the globals, and no argument points into it,
      // unless CallConvLowering may make it the caller's memory: the object
      // being initialized can be a global, or what an argument points to.
      if (a.kind == Loc::Alloca || b.kind == Loc::Alloca) {
        const Loc &local = a.kind == Loc::Alloca ? a : b;
        return isCallerObject(local.alloca);
      }
      return true;
    }
    switch (a.kind) {
    case Loc::Alloca:
      if (a.alloca != b.alloca)
        return false;
      break;
    case Loc::Global:
      if (a.global != b.global)
        return !(globalKind(a.global).first && globalKind(b.global).first);
      break;
    case Loc::Arg:
      if (a.arg != b.arg)
        return true;
      break;
    case Loc::Unknown:
      break;
    }
    return pathsOverlap(a, aType, b, bType);
  }

  /// Whether a write logged since `since` may have changed what `loc` holds.
  bool clobberedSince(unsigned since, const Loc &loc, Type type) {
    // A constant global never changes.
    if (loc.kind == Loc::Global && globalKind(loc.global).second)
      return false;
    if (log.size() - since > maxScan)
      return true;
    bool privateLocal = loc.kind == Loc::Alloca && !escapes(loc.alloca);
    for (size_t i = since; i < log.size(); ++i) {
      const Clobber &c = log[i];
      switch (c.reach) {
      case Reach::Everything:
        return true;
      case Reach::Escaped:
        if (!privateLocal)
          return true;
        break;
      case Reach::Location:
        if (mayAlias(c.loc, c.type, loc, type))
          return true;
        break;
      }
    }
    return false;
  }
};

struct CIRGVNPass : public impl::CIRGVNBase<CIRGVNPass> {
  using CIRGVNBase::CIRGVNBase;

  void runOnOperation() override {
    cir::FuncOp func = getOperation();
    if (func.isDeclaration())
      return;
    if (cir::findUnmodeledControlFlow(func)) {
      ++numRefusedFunction;
      return;
    }
    // CallConvLowering coerces _BitInt arguments and results through the
    // locals that hold them.
    bool bitIntABI = abiSafeTypes && (func->hasAttr("cir.bitint_args") ||
                                      func->hasAttr("cir.ret.bitint"));
    DominanceInfo &dom = getAnalysis<DominanceInfo>();
    GVN gvn(func, dom, memory && !bitIntABI, abiSafeTypes, maxClobberScan,
            remarks);
    gvn.run();
    numPure += gvn.numPure;
    numLoads += gvn.numLoads;
    numForwarded += gvn.numForwarded;
    numReadOnly += gvn.numReadOnly;
    if (!gvn.numPure && !gvn.numLoads && !gvn.numForwarded && !gvn.numReadOnly)
      markAllAnalysesPreserved();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRGVNPass() {
  return std::make_unique<CIRGVNPass>();
}
