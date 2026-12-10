//===- LowerObjSize.cpp - Lower ClangIR object sizes as LLVM's pre-link ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// LLVM's pre-link pipeline ends with LowerConstantIntrinsics, which folds each
// llvm.objectsize (llvm/lib/Analysis/MemoryBuiltins.cpp, lowerObjectSizeCall
// with MustSucceed) and llvm.is.constant (lowerIsConstantIntrinsic) to a
// constant before the bitcode is written. Link-time IPSCCP then propagates
// those constants into the callees that take them, such as bionic's
// fortified `sprintf` wrapper with its `pass_object_size` argument, and
// InstCombine turns a fortified call whose object size is unknown into the
// unchecked one (FortifiedLibCallSimplifier::isFortifiedCallFoldable).
//
// This pass folds `cir.objsize` and `cir.is_constant` where the answer is
// LLVM's own:
//
// - An exact size where the object and a constant offset into it are
//   proven: an alloca, or a variable LLVM would size (a definition that
//   cannot be interposed), reached through casts, member and element
//   addresses and pointer strides with constant indices.
// - Unknown (-1 in max mode, 0 in min mode) only where LLVM computes
//   nothing either: an address whose offset varies with a loop's induction
//   variable inside that loop, a thread-local variable, or a variable that
//   is a declaration or a definition another may replace. Inlining the
//   function into a caller does not change these answers.
// - Nothing otherwise. A wrong "unknown" would drop a FORTIFY check that
//   classic code keeps, so every other address stays for the lowering. An
//   address based on a pointer argument is one: classic pre-link may inline
//   the function into a caller that passes a sized object.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/CallInterfaces.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_CIRLOWEROBJSIZE
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

/// What the pass decides for one `cir.objsize`.
struct Decision {
  enum Kind { Exact, Unknown, Leave } kind = Leave;
  uint64_t size = 0;
  llvm::StringRef why;

  static Decision exact(uint64_t size) { return {Exact, size, "exact"}; }
  static Decision unknown(llvm::StringRef why) { return {Unknown, 0, why}; }
  static Decision leave(llvm::StringRef why) { return {Leave, 0, why}; }
};

/// The value of a constant integer, as the lowering extends an index of its
/// type to the 64-bit index width (getLLVMIntCast: sign or zero extension).
std::optional<llvm::APInt> constantIndex(Value v) {
  auto constant = v.getDefiningOp<cir::ConstantOp>();
  if (!constant)
    return std::nullopt;
  auto intAttr = dyn_cast<cir::IntAttr>(constant.getValue());
  if (!intAttr)
    return std::nullopt;
  llvm::APInt value = intAttr.getValue();
  auto intType = cast<cir::IntType>(intAttr.getType());
  if (value.getBitWidth() > 64)
    return std::nullopt;
  return intType.isUnsigned() ? value.zext(64) : value.sext(64);
}

/// Whether `op` is nested in `ancestor`'s regions.
bool isNestedIn(Operation *op, Operation *ancestor) {
  for (Operation *parent = op->getParentOp(); parent;
       parent = parent->getParentOp())
    if (parent == ancestor)
      return true;
  return false;
}

/// The `cir.for` whose body holds `op` through `cir.scope` ops only, with no
/// conditional, loop or other region between them.
cir::ForOp enclosingLoopBody(Operation *op) {
  for (Operation *parent = op->getParentOp(); parent;
       parent = parent->getParentOp()) {
    if (auto loop = dyn_cast<cir::ForOp>(parent))
      return loop.getBody().isAncestor(op->getParentRegion()) ? loop : nullptr;
    if (!isa<cir::ScopeOp>(parent))
      return nullptr;
    op = parent;
  }
  return nullptr;
}

/// The step `store` adds to `slot`: a store of the slot's own value plus or
/// minus a nonzero constant (`i++`, `i += 2`).
std::optional<int64_t> selfStep(cir::StoreOp store, Value slot) {
  auto loadsSlot = [&](Value v) {
    auto load = v.getDefiningOp<cir::LoadOp>();
    return load && load.getAddr() == slot && !load.getIsVolatile();
  };
  Operation *def = store.getValue().getDefiningOp();
  if (auto unary = dyn_cast_or_null<cir::UnaryOp>(def)) {
    if (!loadsSlot(unary.getInput()))
      return std::nullopt;
    if (unary.getKind() == cir::UnaryOpKind::Inc)
      return 1;
    if (unary.getKind() == cir::UnaryOpKind::Dec)
      return -1;
    return std::nullopt;
  }
  auto binop = dyn_cast_or_null<cir::BinOp>(def);
  if (!binop || !loadsSlot(binop.getLhs()))
    return std::nullopt;
  std::optional<llvm::APInt> step = constantIndex(binop.getRhs());
  if (!step || step->isZero() || !step->isSignedIntN(32))
    return std::nullopt;
  if (binop.getKind() == cir::BinOpKind::Add)
    return step->getSExtValue();
  if (binop.getKind() == cir::BinOpKind::Sub)
    return -step->getSExtValue();
  return std::nullopt;
}

/// Whether `v` depends on a load of `slot`, as far as `depth` steps back.
/// Past that depth it answers yes.
bool dependsOnSlot(Value v, Value slot, unsigned depth = 0) {
  if (depth > 16)
    return true;
  Operation *def = v.getDefiningOp();
  if (!def)
    return false;
  if (auto load = dyn_cast<cir::LoadOp>(def))
    if (load.getAddr() == slot)
      return true;
  for (Value operand : def->getOperands())
    if (dependsOnSlot(operand, slot, depth + 1))
      return true;
  return false;
}

/// Whether `slot` is the induction variable of `loop` in a way that no
/// simplification in LLVM's pre-link makes it a constant in the body:
///
/// - only loads, stores, lifetime markers and debug ops use the slot; one
///   store before the loop stores a constant, and one store in the loop's
///   step region adds a constant step;
/// - the condition compares a load of the slot with a constant, and holds
///   for the first two values, so the body runs at least twice (LLVM's
///   LoopDeletion and full unrolling of a one-trip loop make it constant);
/// - no pragma asks to unroll the loop (full unrolling at -Oz needs one);
/// - nothing leaves the body early (break, continue, return, goto, throw),
///   and no conditional in the body tests the slot, so no branch gives it
///   one value (GVN's equality propagation).
bool isCountedLoop(cir::ForOp loop, cir::AllocaOp slot) {
  if (slot.getDynAllocSize() || !isa<cir::IntType>(slot.getAllocaType()))
    return false;
  if (DictionaryAttr hints = loop.getLoopHintAttr())
    for (NamedAttribute hint : hints) {
      StringRef name = hint.getName().getValue();
      if (name.contains("unroll") && !name.ends_with("disable"))
        return false;
    }
  Value address = slot.getResult();
  std::optional<llvm::APInt> init;
  std::optional<int64_t> step;
  for (Operation *user :
       address.getUsers()) { // debug-uses: debug ops are skipped below
    if (cir::isDebugOp(user) ||
        isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    if (auto load = dyn_cast<cir::LoadOp>(user)) {
      if (load.getIsVolatile())
        return false;
      continue;
    }
    auto store = dyn_cast<cir::StoreOp>(user);
    if (!store || store.getAddr() != address || store.getIsVolatile())
      return false;
    if (loop.getStep().isAncestor(store->getParentRegion())) {
      if (step)
        return false;
      step = selfStep(store, address);
      if (!step)
        return false;
      continue;
    }
    if (isNestedIn(store, loop) || init)
      return false;
    init = constantIndex(store.getValue());
    Operation *anchor = store->getBlock()->findAncestorOpInBlock(*loop);
    if (!init || !anchor || !store->isBeforeInBlock(anchor))
      return false;
  }
  if (!init || !step)
    return false;

  Operation *terminator =
      loop.getCond().front().getTerminator(); // debug-ops: a terminator
  auto condition = dyn_cast<cir::ConditionOp>(terminator);
  auto cmp = condition ? condition.getCondition().getDefiningOp<cir::CmpOp>()
                       : nullptr;
  if (!cmp)
    return false;
  auto loadsSlot = [&](Value v) {
    auto load = v.getDefiningOp<cir::LoadOp>();
    return load && load.getAddr() == address;
  };
  cir::CmpOpKind kind = cmp.getKind();
  std::optional<llvm::APInt> bound;
  if (loadsSlot(cmp.getLhs())) {
    bound = constantIndex(cmp.getRhs());
  } else if (loadsSlot(cmp.getRhs())) {
    bound = constantIndex(cmp.getLhs());
    switch (kind) {
    case cir::CmpOpKind::lt:
      kind = cir::CmpOpKind::gt;
      break;
    case cir::CmpOpKind::le:
      kind = cir::CmpOpKind::ge;
      break;
    case cir::CmpOpKind::gt:
      kind = cir::CmpOpKind::lt;
      break;
    case cir::CmpOpKind::ge:
      kind = cir::CmpOpKind::le;
      break;
    default:
      break;
    }
  }
  if (!bound)
    return false;
  auto type = cast<cir::IntType>(slot.getAllocaType());
  unsigned width = type.getWidth();
  bool isSigned = type.isSigned();
  llvm::APInt first = init->trunc(width);
  llvm::APInt delta = llvm::APInt(64, *step, /*isSigned=*/true).trunc(width);
  bool overflow = false;
  llvm::APInt second = isSigned ? first.sadd_ov(delta, overflow)
                                : (*step > 0 ? first.uadd_ov(delta, overflow)
                                             : first.usub_ov(-delta, overflow));
  if (overflow || bound->getBitWidth() < width)
    return false;
  llvm::APInt limit = bound->trunc(width);
  auto holds = [&](const llvm::APInt &x) {
    switch (kind) {
    case cir::CmpOpKind::lt:
      return isSigned ? x.slt(limit) : x.ult(limit);
    case cir::CmpOpKind::le:
      return isSigned ? x.sle(limit) : x.ule(limit);
    case cir::CmpOpKind::gt:
      return isSigned ? x.sgt(limit) : x.ugt(limit);
    case cir::CmpOpKind::ge:
      return isSigned ? x.sge(limit) : x.uge(limit);
    case cir::CmpOpKind::ne:
      return x != limit;
    default:
      return false;
    }
  };
  if (!holds(first) || !holds(second))
    return false;

  bool simple = true;
  loop.getBody().walk([&](Operation *op) {
    if (isa<cir::BreakOp, cir::ContinueOp, cir::ReturnOp, cir::GotoOp,
            cir::LabelOp, cir::ThrowOp>(op))
      simple = false;
    else if (auto ifOp = dyn_cast<cir::IfOp>(op))
      simple &= !dependsOnSlot(ifOp.getCondition(), address);
    else if (auto switchOp = dyn_cast<cir::SwitchOp>(op))
      simple &= !dependsOnSlot(switchOp.getCondition(), address);
    else if (auto ternary = dyn_cast<cir::TernaryOp>(op))
      simple &= !dependsOnSlot(ternary.getCond(), address);
    else if (auto select = dyn_cast<cir::SelectOp>(op))
      simple &= !dependsOnSlot(select.getCondition(), address);
    else if (auto brcond = dyn_cast<cir::BrCondOp>(op))
      simple &= !dependsOnSlot(brcond.getCond(), address);
  });
  return simple;
}

/// Whether the index `v` of an address that `user` reads is the induction
/// variable of the counted loop whose body holds `user`, times, plus or
/// minus constants: an index LLVM's GEP keeps as a phi of a varying value,
/// which aggregatePossibleConstantValues cannot bound.
bool isInductionIndex(Value v, Operation *user, unsigned depth = 0) {
  if (depth > 8)
    return false;
  Operation *def = v.getDefiningOp();
  if (!def)
    return false;
  if (auto load = dyn_cast<cir::LoadOp>(def)) {
    auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
    cir::ForOp loop = enclosingLoopBody(user);
    return slot && loop && !load.getIsVolatile() &&
           enclosingLoopBody(load) == loop && isCountedLoop(loop, slot);
  }
  if (auto cast = dyn_cast<cir::CastOp>(def))
    return cast.getKind() == cir::CastKind::integral &&
           isInductionIndex(cast.getSrc(), user, depth + 1);
  if (auto binop = dyn_cast<cir::BinOp>(def)) {
    std::optional<llvm::APInt> rhs = constantIndex(binop.getRhs());
    std::optional<llvm::APInt> lhs = constantIndex(binop.getLhs());
    switch (binop.getKind()) {
    case cir::BinOpKind::Add:
    case cir::BinOpKind::Sub:
      if (rhs)
        return isInductionIndex(binop.getLhs(), user, depth + 1);
      if (lhs)
        return isInductionIndex(binop.getRhs(), user, depth + 1);
      return false;
    case cir::BinOpKind::Mul:
      if (rhs && !rhs->isZero())
        return isInductionIndex(binop.getLhs(), user, depth + 1);
      if (lhs && !lhs->isZero())
        return isInductionIndex(binop.getRhs(), user, depth + 1);
      return false;
    default:
      return false;
    }
  }
  return false;
}

/// What LLVM knows of the size of `global`
/// (ObjectSizeOffsetVisitor::visitGlobalVariable): nothing for an external
/// weak declaration; in min mode, the size of its type; in max mode, the
/// size of its type for a definition no other definition can replace at
/// link or load time, and nothing for a declaration or a replaceable
/// definition. A declaration here is one in every unit that reads it, since
/// the library's units are linked; a definition here may have been a
/// declaration in the unit, where classic code finds no size, which only
/// keeps a check.
enum class VariableSize { Sized, Unknown, Leave };
VariableSize variableSize(cir::GlobalOp global, bool min) {
  if (global.getAddrSpace())
    return VariableSize::Leave;
  if (auto record = dyn_cast<cir::RecordType>(global.getSymType()))
    if (!record.isComplete())
      return VariableSize::Leave;
  if (global.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage)
    return VariableSize::Unknown;
  if (min)
    return VariableSize::Sized;
  if (global.isDeclaration())
    return VariableSize::Unknown;
  switch (global.getLinkage()) {
  case cir::GlobalLinkageKind::ExternalLinkage:
  case cir::GlobalLinkageKind::AvailableExternallyLinkage:
  case cir::GlobalLinkageKind::LinkOnceODRLinkage:
  case cir::GlobalLinkageKind::WeakODRLinkage:
  case cir::GlobalLinkageKind::InternalLinkage:
  case cir::GlobalLinkageKind::PrivateLinkage:
    return VariableSize::Sized;
  case cir::GlobalLinkageKind::LinkOnceAnyLinkage:
  case cir::GlobalLinkageKind::WeakAnyLinkage:
  case cir::GlobalLinkageKind::ExternalWeakLinkage:
  case cir::GlobalLinkageKind::CommonLinkage:
    return VariableSize::Unknown;
  }
  return VariableSize::Leave;
}

/// Whether a function carries `name` among its extra attributes.
bool hasExtra(cir::FuncOp func, StringRef name) {
  auto extra = func.getExtraAttrs();
  return extra && extra->getElements().get(name);
}

/// Whether a loop body runs to its end, as far as classic pre-link can
/// tell: if it may not, classic may run it once with a constant index (a
/// body ending in a noreturn call, a trap or an infinite loop), so the
/// index is not an induction variable there.
struct Completion {
  explicit Completion(SymbolTable &symbols) : symbols(symbols) {}
  SymbolTable &symbols;
  /// The answer for a callee at a depth: a callee's answer depends on how
  /// many calls deep its own callees are looked at.
  llvm::DenseMap<std::pair<Operation *, unsigned>, bool> returns;
  llvm::LLVMContext context;

  /// Whether nothing in `region` ends execution or may never finish: no
  /// throw, unreachable, trap or other noreturn intrinsic, no loop, goto or
  /// label, no indirect call, and each direct callee is a declaration not
  /// marked noreturn (classic sees no body to learn otherwise from) and not
  /// one of the library functions LLVM marks noreturn by name, or a
  /// definition whose body passes the same test, two calls deep.
  bool completes(Region &region, unsigned depth) {
    bool ok = true;
    region.walk([&](Operation *op) {
      if (isa<cir::ThrowOp, cir::UnreachableOp, cir::LoopOpInterface,
              cir::GotoOp, cir::LabelOp, cir::IndirectBrOp>(op)) {
        ok = false;
      } else if (auto intrinsic = dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
        llvm::Intrinsic::ID id = llvm::Intrinsic::lookupIntrinsicID(
            ("llvm." + intrinsic.getIntrinsicName()).str());
        ok &= id != llvm::Intrinsic::not_intrinsic &&
              !llvm::Intrinsic::getFnAttributes(context, id)
                   .hasAttribute(llvm::Attribute::NoReturn);
      } else if (auto call = dyn_cast<cir::CallOp>(op)) {
        ok &= callReturns(call, depth);
      } else if (isa<CallOpInterface>(op)) {
        ok = false;
      }
      return ok ? WalkResult::advance() : WalkResult::interrupt();
    });
    return ok;
  }

  bool callReturns(cir::CallOp call, unsigned depth) {
    if (call.isIndirect())
      return false;
    if (auto extra = call.getExtraAttrs();
        extra && extra->getElements().get("noreturn"))
      return false;
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getAttr());
    if (!callee || hasExtra(callee, "noreturn"))
      return false;
    // The library functions LLVM's pre-link marks noreturn by name
    // (inferNonMandatoryLibFuncAttrs), whatever their declaration says.
    if (llvm::is_contained({"abort", "_ZSt9terminatev", "__cxa_throw"},
                           callee.getSymName()))
      return false;
    if (callee.isDeclaration())
      return true;
    if (depth >= 2)
      return false;
    std::pair<Operation *, unsigned> key{callee, depth};
    if (auto it = returns.find(key); it != returns.end())
      return it->second;
    // The look-up inserts into `returns`, so no iterator is held across it.
    // Recursion ends at the depth limit above: a callee is looked into one
    // call deeper each time.
    bool result = completes(callee.getBody(), depth + 1);
    returns[key] = result;
    return result;
  }
};

struct CIRLowerObjSizePass
    : public impl::CIRLowerObjSizeBase<CIRLowerObjSizePass> {
  using CIRLowerObjSizeBase::CIRLowerObjSizeBase;

  std::optional<cir::CIRDataLayout> dataLayout;
  std::optional<SymbolTable> symbols;
  // Shared, not copied, when the pass is cloned: it holds a context.
  std::shared_ptr<Completion> completion;

  /// An unknown size for an induction index, if classic pre-link has one
  /// too: only at -Oz (`minsize`), where full unrolling needs a pragma,
  /// and only for a loop body that runs to its end.
  Decision inductionIndex(cir::ObjSizeOp op) {
    if (!hasExtra(op->getParentOfType<cir::FuncOp>(), "minsize"))
      return Decision::leave("induction index without minsize");
    cir::ForOp loop = enclosingLoopBody(op);
    if (!completion->completes(loop.getBody(), 0) ||
        !completion->completes(loop.getStep(), 0))
      return Decision::leave("loop body that may not complete");
    return Decision::unknown("induction index");
  }

  uint64_t allocSize(Type type) {
    return dataLayout->getTypeAllocSize(type).getFixedValue();
  }

  /// The byte size LLVM gives an element of a pointer stride or element
  /// address of `type` (void and function types address bytes).
  std::optional<uint64_t> elementSize(Type type) {
    if (isa<cir::VoidType, cir::FuncType>(type))
      return 1;
    if (auto record = dyn_cast<cir::RecordType>(type))
      if (!record.isComplete())
        return std::nullopt;
    return allocSize(type);
  }

  Decision decide(cir::ObjSizeOp op) {
    if (op.getDynamic())
      return Decision::leave("dynamic");
    llvm::APInt offset(64, 0);
    bool overflow = false;
    auto addOffset = [&](const llvm::APInt &delta) {
      offset = offset.sadd_ov(delta, overflow);
      return !overflow;
    };
    Value address = op.getPtr();
    for (unsigned steps = 0; steps < 64; ++steps) {
      if (auto argument = dyn_cast<BlockArgument>(address)) {
        Block *owner = argument.getOwner();
        // A pointer argument has no size in LLVM, but classic pre-link may
        // inline this function into a caller that passes a sized object,
        // and a link-time optimizer may inline this copy there later. Folding
        // it to unknown here would drop that check, so it stays.
        if (owner->isEntryBlock() && isa<cir::FuncOp>(owner->getParentOp()))
          return Decision::leave("argument");
        return Decision::leave("block argument");
      }
      Operation *def = address.getDefiningOp();
      if (auto cast = dyn_cast<cir::CastOp>(def)) {
        if (cast.getKind() != cir::CastKind::bitcast &&
            cast.getKind() != cir::CastKind::array_to_ptrdecay)
          return Decision::leave("cast");
        address = cast.getSrc();
        continue;
      }
      if (auto member = dyn_cast<cir::GetMemberOp>(def)) {
        auto record =
            dyn_cast<cir::RecordType>(member.getAddrTy().getPointee());
        if (!record || !record.isComplete())
          return Decision::leave("member of an incomplete record");
        uint64_t delta =
            record.getElementOffset(dataLayout->layout, member.getIndex());
        if (!addOffset(llvm::APInt(64, delta)))
          return Decision::leave("overflow");
        address = member.getAddr();
        continue;
      }
      if (auto element = dyn_cast<cir::GetElementOp>(def)) {
        std::optional<uint64_t> size = elementSize(element.getElementType());
        if (!size)
          return Decision::leave("element size");
        if (std::optional<llvm::APInt> index =
                constantIndex(element.getIndex())) {
          if (!addOffset(index->smul_ov(llvm::APInt(64, *size), overflow)) ||
              overflow)
            return Decision::leave("overflow");
          address = element.getBase();
          continue;
        }
        if (isInductionIndex(element.getIndex(), op))
          return inductionIndex(op);
        return Decision::leave("variable index");
      }
      if (auto stride = dyn_cast<cir::PtrStrideOp>(def)) {
        std::optional<uint64_t> size = elementSize(stride.getElementType());
        if (!size)
          return Decision::leave("element size");
        if (std::optional<llvm::APInt> index =
                constantIndex(stride.getStride())) {
          if (!addOffset(index->smul_ov(llvm::APInt(64, *size), overflow)) ||
              overflow)
            return Decision::leave("overflow");
          address = stride.getBase();
          continue;
        }
        if (isInductionIndex(stride.getStride(), op))
          return inductionIndex(op);
        return Decision::leave("variable index");
      }
      if (auto base = dyn_cast<cir::BaseClassAddrOp>(def)) {
        if (!addOffset(llvm::APInt(64, base.getOffset().getZExtValue())))
          return Decision::leave("overflow");
        address = base.getDerivedAddr();
        continue;
      }
      if (auto derived = dyn_cast<cir::DerivedClassAddrOp>(def)) {
        if (!addOffset(-llvm::APInt(64, derived.getOffset().getZExtValue())))
          return Decision::leave("overflow");
        address = derived.getBaseAddr();
        continue;
      }
      std::optional<uint64_t> size;
      if (auto alloca = dyn_cast<cir::AllocaOp>(def)) {
        if (alloca.getDynAllocSize())
          return Decision::leave("dynamic alloca");
        Type type = alloca.getAllocaType();
        if (auto record = dyn_cast<cir::RecordType>(type))
          if (!record.isComplete())
            return Decision::leave("incomplete record");
        size = allocSize(type);
      } else if (auto get = dyn_cast<cir::GetGlobalOp>(def)) {
        // A thread-local address is a call of llvm.threadlocal.address,
        // which LLVM does not size.
        if (get.getTls())
          return Decision::unknown("thread-local variable");
        auto global = symbols->lookup<cir::GlobalOp>(get.getName());
        if (!global)
          return Decision::leave("not a variable");
        switch (variableSize(global, op.getMin())) {
        case VariableSize::Leave:
          return Decision::leave("variable in an address space");
        case VariableSize::Unknown:
          return Decision::unknown("variable without a definite size");
        case VariableSize::Sized:
          break;
        }
        size = allocSize(global.getSymType());
      } else if (auto constant = dyn_cast<cir::ConstantOp>(def)) {
        // The address of a variable as a constant, such as a string
        // literal: LLVM sees the variable itself.
        auto view = dyn_cast<cir::GlobalViewAttr>(constant.getValue());
        if (!view || (view.getIndices() && !view.getIndices().empty()))
          return Decision::leave("constant");
        auto global =
            symbols->lookup<cir::GlobalOp>(view.getSymbol().getAttr());
        if (!global || global.getTlsModel())
          return Decision::leave("constant");
        switch (variableSize(global, op.getMin())) {
        case VariableSize::Leave:
          return Decision::leave("variable in an address space");
        case VariableSize::Unknown:
          return Decision::unknown("variable without a definite size");
        case VariableSize::Sized:
          break;
        }
        size = allocSize(global.getSymType());
      } else {
        return Decision::leave(def->getName().getStringRef());
      }
      // Before the start, InstCombine's exact mode gives zero bytes, but
      // max mode gives unknown when the offset only becomes constant later.
      if (offset.isNegative())
        return Decision::leave("negative offset");
      // Past the end, zero bytes (getSizeWithOverflow).
      uint64_t at = offset.getZExtValue();
      return Decision::exact(at > *size ? 0 : *size - at);
    }
    return Decision::leave("too many steps");
  }

  void runOnOperation() override {
    ModuleOp module = getOperation();
    dataLayout.emplace(module);
    symbols.emplace(module);
    completion = std::make_shared<Completion>(*symbols);
    llvm::SmallVector<cir::ObjSizeOp> sizes;
    llvm::SmallVector<cir::IsConstantOp> constants;
    module.walk([&](Operation *op) {
      if (auto size = dyn_cast<cir::ObjSizeOp>(op))
        sizes.push_back(size);
      else if (auto constant = dyn_cast<cir::IsConstantOp>(op))
        constants.push_back(constant);
    });
    bool changed = false;
    for (cir::ObjSizeOp op : sizes) {
      Decision decision = decide(op);
      if (remarks)
        op.emitRemark() << "objsize " << (op.getMin() ? "min" : "max") << ": "
                        << (decision.kind == Decision::Exact
                                ? "exact " + std::to_string(decision.size)
                            : decision.kind == Decision::Unknown
                                ? ("unknown (" + decision.why + ")").str()
                                : ("left (" + decision.why + ")").str());
      if (decision.kind == Decision::Leave) {
        ++numLeft;
        continue;
      }
      auto type = cast<cir::IntType>(op.getType());
      llvm::APInt value =
          decision.kind == Decision::Exact
              ? llvm::APInt(type.getWidth(), decision.size)
              : (op.getMin() ? llvm::APInt::getZero(type.getWidth())
                             : llvm::APInt::getAllOnes(type.getWidth()));
      if (decision.kind == Decision::Exact &&
          !llvm::isUIntN(type.getWidth(), decision.size)) {
        ++numLeft;
        continue;
      }
      OpBuilder builder(op);
      auto constant = cir::ConstantOp::create(builder, op.getLoc(),
                                              cir::IntAttr::get(type, value));
      op.replaceAllUsesWith(constant.getResult());
      op.erase();
      changed = true;
      if (decision.kind == Decision::Exact)
        ++numExact;
      else
        ++numUnknown;
    }
    for (cir::IsConstantOp op : constants) {
      // lowerIsConstantIntrinsic: true for a manifest constant. Anything
      // else may still become one in LLVM's pre-link, so it stays.
      auto constant = op.getVal().getDefiningOp<cir::ConstantOp>();
      if (!constant ||
          !isa<cir::IntAttr, cir::FPAttr, cir::BoolAttr>(constant.getValue()))
        continue;
      OpBuilder builder(op);
      auto result = cir::ConstantOp::create(
          builder, op.getLoc(),
          cir::BoolAttr::get(op.getContext(), cast<cir::BoolType>(op.getType()),
                             true));
      op.replaceAllUsesWith(result.getResult());
      op.erase();
      changed = true;
      ++numIsConstant;
    }
    if (!changed)
      markAllAnalysesPreserved();
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createCIRLowerObjSizePass() {
  return std::make_unique<CIRLowerObjSizePass>();
}
