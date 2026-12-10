//===- RefcountOptAggregates.cpp - cir-refcount-opt's aggregate phase ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// A local aggregate whose shared_ptr members are copied in when it is built,
// and which is then either destroyed without those members being read or
// moved into a longer-lived owner, pays one atomic increment and one atomic
// decrement per member on the path that throws it away:
//
//   for (...) {
//     Field field(proxy, scope, desc);   // copies scope and desc
//     if (field.isSet()) { owner = std::move(field); return; }
//   }                                    // ~Field releases both
//
// The pass makes such members borrow instead of own, per path:
//
//   1. Every call that takes the aggregate (its constructor, the predicate,
//      the move assignment, the destructor) is inlined on structured CIR, so
//      every use of the aggregate is visible. A use that cannot be made
//      visible rejects the aggregate.
//   2. Each shared_ptr member must be built by exactly one copy constructor
//      call, either directly into the member or into a by-value argument that
//      the inlined constructor moves into the member (trivial-ABI shared_ptr:
//      the callee owns and destroys its parameter). That copy becomes a
//      bitwise borrow of the source.
//   3. A forward walk over the structured CIR tracks each member's state. At
//      the first operation that is not pure (see isPure) or that moves a
//      member out, every borrowed member is upgraded in place to an owned
//      reference with the original copy constructor. A member destructor
//      reached while the member is still borrowed is erased; one reached
//      after an upgrade stays.
//
// Why it is sound: from the borrow to the upgrade or the erased destructor
// the code reads memory, writes only local storage that does not hold the
// source, runs no unknown code and no synchronizing operation. So the source
// is neither modified nor destroyed in that window, by this thread or (in a
// race-free program) by any other, and the object stays alive through the
// source's own reference. Destroying a copy that nobody read, while the
// source still owns the object, is unobservable under the shared_ptr
// contract; LLVM cannot do this because the decrement is an acq_rel atomic.
// Exception paths are walked through the enclosing cleanup regions with the
// state at each throwing call; a destructor reached in two different states
// rejects the aggregate.
//
// This is the aggregate phase of cir-refcount-opt (option `aggregates`,
// -fclangir-refcount-opt-agg), run after the pair elimination in
// RefcountOpt.cpp: it reaches the copies the pairs cannot, made into members of
// a local aggregate. Like the rest of the pass it reads callees only through
// CIR attributes -- `cir.refcounted_member` (the shared_ptr family's copy,
// move, assignment, destructor and observer members, std::basic_string's
// destructor, operator delete) and `special_member` -- and record ABI facts
// from the module, so it also runs on cir-link's merged module
// (--passes='cir-refcount-opt{aggregates=true}'), where constructors defined in
// other translation units become visible.
//
//===----------------------------------------------------------------------===//

#include "RefcountOpt.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/Debug.h"

// DEBUG_TYPE is "cir-refcount-opt" (RefcountOpt.h): these counters print with
// the rest of the pass's.
ALWAYS_ENABLED_STATISTIC(NumAggTransformed,
                         "cir-refcount-opt: aggregate — local aggregates whose "
                         "shared_ptr members borrow");
ALWAYS_ENABLED_STATISTIC(NumAggMembersBorrowed,
                         "cir-refcount-opt: aggregate — shared_ptr member "
                         "copies turned into borrows");
ALWAYS_ENABLED_STATISTIC(NumAggDtorsErased,
                         "cir-refcount-opt: aggregate — shared_ptr member "
                         "destructors erased (still borrowed)");
ALWAYS_ENABLED_STATISTIC(NumAggUpgrades,
                         "cir-refcount-opt: aggregate — owned copies "
                         "materialized at upgrade points");
ALWAYS_ENABLED_STATISTIC(NumAggCallsInlined,
                         "cir-refcount-opt: aggregate — calls inlined into "
                         "functions with a transformed aggregate");
// One counter per aggregate reject reason (cir::OptRejectReason RcAgg*); they
// partition the aggregates rejected.
ALWAYS_ENABLED_STATISTIC(NumAggRejectedNotInlinable,
                         "cir-refcount-opt: aggregate rejected — a call taking "
                         "it cannot be inlined");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedUnmodeledUse,
                         "cir-refcount-opt: aggregate rejected — it or a "
                         "member has a use the phase does not model");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedMemberConstruction,
                         "cir-refcount-opt: aggregate rejected — a member is "
                         "not built by exactly one copy");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedMemberState,
                         "cir-refcount-opt: aggregate rejected — a member's "
                         "state differs between paths");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedControlFlow,
                         "cir-refcount-opt: aggregate rejected — it lives "
                         "across a loop, a try or an unreached path");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedSourceInAggregate,
                         "cir-refcount-opt: aggregate rejected — a copy's "
                         "source is part of the aggregate");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedNoMember,
                         "cir-refcount-opt: aggregate rejected — no shared_ptr "
                         "member in use");
ALWAYS_ENABLED_STATISTIC(NumAggRejectedNoBenefit,
                         "cir-refcount-opt: aggregate rejected — every path "
                         "needs an owned copy, so borrowing saves nothing");

using namespace mlir;

static constexpr llvm::StringLiteral kPassName = "cir-refcount-opt";

namespace {

//===----------------------------------------------------------------------===//
// Recognizing shared_ptr members, from cir.refcounted_member only.
//===----------------------------------------------------------------------===//

mlir::Type pointeeOf(mlir::Value v) {
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(v.getType());
  return ptrTy ? ptrTy.getPointee() : mlir::Type{};
}

cir::RefcountedMemberAttr refcountedMember(cir::FuncOp func) {
  return func ? func->getAttrOfType<cir::RefcountedMemberAttr>(
                    cir::RefcountedMemberAttr::getAttrName())
              : cir::RefcountedMemberAttr{};
}

bool hasRole(cir::FuncOp func, cir::RefcountRole role) {
  cir::RefcountedMemberAttr member = refcountedMember(func);
  return member && member.getRole() == role;
}

enum class SPKind {
  None,
  CopyCtor,
  MoveCtor,
  CopyAssign,
  MoveAssign,
  Dtor,
  Accessor,
  // use_count(), unique(), expired(): the result counts the owners, so a
  // borrowed member must own its reference again before one runs.
  CountRead
};

// What the module says about std::shared_ptr. Its record types are the ones
// named by the `special_member` attribute of the shared_ptr family's owner
// members (copy, move, assignment); a member the phase can act on is built by
// one of those, so its type is always among them. A control block's
// destructor, also `destroy` in the family, names a different record and so
// is not a shared_ptr destructor here.
class SharedPtrFacts {
public:
  explicit SharedPtrFacts(mlir::ModuleOp mod) {
    mod.walk([&](cir::FuncOp f) {
      cir::RefcountedMemberAttr member = refcountedMember(f);
      if (!member || member.getFamily() != cir::RefcountFamily::SharedPtr)
        return;
      switch (member.getRole()) {
      case cir::RefcountRole::Copy:
      case cir::RefcountRole::Move:
      case cir::RefcountRole::CopyAssign:
      case cir::RefcountRole::MoveAssign:
        break;
      default:
        return;
      }
      if (auto special = f.getCxxSpecialMember()) {
        if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*special))
          types.insert(ctor.getType());
        else if (auto assign = mlir::dyn_cast<cir::CXXAssignAttr>(*special))
          types.insert(assign.getType());
      }
    });
  }

  bool isSharedPtrType(mlir::Type ty) const { return ty && types.contains(ty); }

  bool hasSharedPtrMember(cir::RecordType rec) const {
    if (!rec || isSharedPtrType(rec))
      return false;
    return llvm::any_of(rec.getMembers(),
                        [&](mlir::Type m) { return isSharedPtrType(m); });
  }

  SPKind classify(cir::CallOp call, mlir::SymbolTable &symTab) const {
    cir::FuncOp callee = call.getDirectCallee(symTab);
    cir::RefcountedMemberAttr member = refcountedMember(callee);
    if (!member || member.getFamily() != cir::RefcountFamily::SharedPtr)
      return SPKind::None;
    switch (member.getRole()) {
    case cir::RefcountRole::Copy:
      return SPKind::CopyCtor;
    case cir::RefcountRole::Move:
      return SPKind::MoveCtor;
    case cir::RefcountRole::CopyAssign:
      return SPKind::CopyAssign;
    case cir::RefcountRole::MoveAssign:
      return SPKind::MoveAssign;
    case cir::RefcountRole::Destroy:
      if (auto special = callee.getCxxSpecialMember())
        if (auto dtor = mlir::dyn_cast<cir::CXXDtorAttr>(*special))
          if (isSharedPtrType(dtor.getType()))
            return SPKind::Dtor;
      return SPKind::None;
    case cir::RefcountRole::Observer:
      if (!call.getArgOperands().empty() &&
          isSharedPtrType(pointeeOf(call.getArgOperands()[0])))
        return SPKind::Accessor;
      return SPKind::None;
    case cir::RefcountRole::CountObserver:
      if (!call.getArgOperands().empty() &&
          isSharedPtrType(pointeeOf(call.getArgOperands()[0])))
        return SPKind::CountRead;
      return SPKind::None;
    default:
      return SPKind::None;
    }
  }

private:
  llvm::DenseSet<mlir::Type> types;
};

bool isNothrowCall(cir::CallOp call, mlir::SymbolTable &symTab) {
  if (call.getNothrowAttr())
    return true;
  if (cir::FuncOp callee = call.getDirectCallee(symTab))
    if (auto extra = callee.getExtraAttrs())
      return extra->getElements().get("nothrow") != nullptr;
  return false;
}

// Strip casts and member/element addressing down to the alloca, if any.
cir::AllocaOp allocaRoot(mlir::Value v) {
  while (v) {
    mlir::Operation *def = v.getDefiningOp();
    if (!def)
      return {};
    if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(def))
      return alloca;
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
      v = member.getAddr();
      continue;
    }
    if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
      v = base->getOperand(0);
      continue;
    }
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() != cir::CastKind::bitcast)
        return {};
      v = cast.getSrc();
      continue;
    }
    if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
      v = stride->getOperand(0);
      continue;
    }
    return {};
  }
  return {};
}

//===----------------------------------------------------------------------===//
// A narrow inliner for structured CIR.
//===----------------------------------------------------------------------===//

constexpr unsigned kMaxInlineOps = 160;
constexpr unsigned kMaxInlinesPerFunction = 96;

bool isRejectedInCallee(mlir::Operation *op) {
  llvm::StringRef name = op->getName().getStringRef();
  static const llvm::StringSet<> rejected = {
      "cir.try",          "cir.cleanup.scope", "cir.throw",
      "cir.resume",       "cir.resume.flat",   "cir.goto",
      "cir.label",        "cir.va_start",      "cir.va_end",
      "cir.va_copy",      "cir.va_arg",        "cir.indirectbr",
      "cir.blockaddress", "cir.await",         "cir.stacksave",
      "cir.stackrestore", "cir.catch_param",   "cir.try_call",
      "cir.eh.setjmp",    "cir.eh.longjmp"};
  if (rejected.contains(name) || name.starts_with("cir.eh."))
    return true;
  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op))
    return alloca.isDynamic();
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return call.getMustTail() || !call.getCalleeAttr();
  return false;
}

// How a record travels by value: 0 for plain bits; otherwise bit 0 (not
// passable in registers), bit 1 (non-trivial destructor), bit 2 (destroyed by
// the callee), read from the module's record ABI facts, which CIRGenAction
// records for fat objects and, under -fclangir-refcount-opt-agg, for the TU's
// own module.
unsigned recordPassingBits(cir::RecordType rec, mlir::ModuleOp mod) {
  if (mod && rec.getName())
    if (auto facts = mod->getAttrOfType<mlir::DictionaryAttr>(
            cir::CIRDialect::getRecordABIFactsAttrName()))
      if (auto v = facts.getAs<mlir::IntegerAttr>(rec.getName()))
        return v.getInt();
  return 0;
}

// The CIR inliner's rule: every feature the callee enables is enabled in the
// caller, and a named target-cpu matches.
bool targetCompatible(cir::FuncOp caller, cir::FuncOp callee) {
  auto attr = [](cir::FuncOp func, llvm::StringRef name) -> mlir::StringAttr {
    auto extra = func.getExtraAttrs();
    if (!extra)
      return {};
    return extra->getElements().getAs<mlir::StringAttr>(name);
  };
  if (mlir::StringAttr cpu = attr(callee, "target-cpu"))
    if (cpu != attr(caller, "target-cpu"))
      return false;
  mlir::StringAttr calleeFeatures = attr(callee, "target-features");
  mlir::StringAttr callerFeatures = attr(caller, "target-features");
  if (!calleeFeatures || calleeFeatures == callerFeatures)
    return true;
  llvm::SmallVector<llvm::StringRef> enabled, needed;
  if (callerFeatures)
    callerFeatures.getValue().split(enabled, ',', -1, false);
  calleeFeatures.getValue().split(needed, ',', -1, false);
  return llvm::all_of(needed, [&](llvm::StringRef f) {
    return !f.starts_with("+") || llvm::is_contained(enabled, f);
  });
}

bool hasExtraAttr(mlir::Operation *op, llvm::StringRef name) {
  auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  return extra && extra.getElements().contains(name);
}

// Empty when `callee` can be inlined at `call` in `caller`, else why not.
std::string whyNotInlinable(cir::CallOp call, cir::FuncOp callee,
                            cir::FuncOp caller, mlir::SymbolTable &symTab) {
  if (!callee)
    return "indirect call";
  if (callee.isDeclaration())
    return "declaration only";
  if (callee.getSymName() == caller.getSymName())
    return "recursive";
  if (callee.getFunctionType().isVarArg())
    return "variadic";
  if (hasExtraAttr(call, "noinline") ||
      callee.getInlineKind() == cir::InlineKind::NoInline ||
      callee.getOptNone() || callee.getCoroutine() || callee.getAliasee() ||
      hasExtraAttr(callee, "returns_twice"))
    return "callee must not be inlined";
  if (caller.getOptNone() || callee.getCallingConv() != call.getCallingConv() ||
      !targetCompatible(caller, callee))
    return "caller and callee are not compatible";
  // A by-value record argument is the callee's own copy only when it is plain
  // bits or destroyed by the callee (trivial ABI); otherwise the caller owns
  // the object and the callee works on it in place.
  for (mlir::Type in : callee.getFunctionType().getInputs())
    if (auto rec = mlir::dyn_cast<cir::RecordType>(in)) {
      unsigned bits =
          recordPassingBits(rec, callee->getParentOfType<mlir::ModuleOp>());
      if (bits && !(bits & (1u << 2)))
        return "by-value argument the caller destroys";
    }
  mlir::Region &body = callee.getBody();
  if (!body.hasOneBlock())
    return "body has more than one block";
  if (!mlir::isa<cir::ReturnOp>(body.front().getTerminator()))
    return "body does not end in a return";
  if (call.getArgOperands().size() != body.front().getNumArguments())
    return "argument count mismatch";
  unsigned count = 0;
  std::string why;
  body.walk([&](mlir::Operation *op) {
    if (!why.empty())
      return mlir::WalkResult::interrupt();
    if (++count > kMaxInlineOps) {
      why = "body too large";
    } else if (isRejectedInCallee(op)) {
      why = ("contains " + op->getName().getStringRef()).str();
    } else if (mlir::isa<cir::ReturnOp>(op) &&
               op->getParentOp() != callee.getOperation()) {
      why = "return inside a nested region";
    } else if (auto inner = mlir::dyn_cast<cir::CallOp>(op)) {
      if (inner.getCalleeAttr() &&
          inner.getCalleeAttr().getValue() == callee.getSymName())
        why = "recursive";
      // A call carrying its own exception cleanup would lose it: only a
      // callee that cannot throw may replace it.
      else if (call.getExceptionAttr() && !call.getCleanup().empty() &&
               !isNothrowCall(inner, symTab))
        why = "call has an exception cleanup and the callee may throw";
    }
    return mlir::WalkResult::advance();
  });
  return why;
}

// Replace loads of a single-store local slot (the callee's `this` and
// reference parameters) by the stored value.
void forwardParamSlots(llvm::ArrayRef<mlir::Operation *> cloned,
                       llvm::SmallPtrSetImpl<mlir::Operation *> &erased) {
  for (mlir::Operation *op : cloned) {
    // Forwarding an earlier slot may have erased this op.
    if (erased.contains(op))
      continue;
    // Pointer slots (`this`, reference parameters) and by-value parameter
    // slots that are only stored once and loaded: the callee's copy of a
    // value it merely passes on.
    auto alloca = mlir::dyn_cast<cir::AllocaOp>(op);
    if (!alloca || alloca.isDynamic())
      continue;
    cir::StoreOp store;
    llvm::SmallVector<cir::LoadOp> loads;
    llvm::SmallVector<mlir::Operation *> lifetimes;
    bool ok = true;
    for (mlir::OpOperand &use : alloca.getResult().getUses()) {
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(use.getOwner())) {
        lifetimes.push_back(use.getOwner());
        continue;
      }
      if (auto s = mlir::dyn_cast<cir::StoreOp>(use.getOwner());
          s && s.getAddr() == alloca.getResult() && !store &&
          use.getOperandNumber() == s.getAddrMutable().getOperandNumber()) {
        store = s;
        continue;
      }
      if (auto l = mlir::dyn_cast<cir::LoadOp>(use.getOwner());
          l && !l.getIsVolatile() && !l.getMemOrder()) {
        loads.push_back(l);
        continue;
      }
      ok = false;
      break;
    }
    if (!ok || !store || store.getIsVolatile() || store.getMemOrder() ||
        store->getBlock() != alloca->getBlock())
      continue;
    // Every load must come after the store: either later in its block or
    // inside a region nested after it.
    for (cir::LoadOp l : loads) {
      mlir::Operation *anc = store->getBlock()->findAncestorOpInBlock(*l);
      if (!anc || anc == store.getOperation() || anc->isBeforeInBlock(store)) {
        ok = false;
        break;
      }
    }
    if (!ok)
      continue;
    mlir::Value value = store.getValue();
    for (cir::LoadOp l : loads) {
      l.getResult().replaceAllUsesWith(value);
      erased.insert(l);
      l->erase();
    }
    erased.insert(store);
    store->erase();
    for (mlir::Operation *lt : lifetimes) {
      erased.insert(lt);
      lt->erase();
    }
    erased.insert(alloca);
    alloca->erase();
  }
}

void inlineCall(cir::CallOp call, cir::FuncOp callee,
                mlir::SymbolTable &symTab) {
  mlir::Block &body = callee.getBody().front();
  auto ret = mlir::cast<cir::ReturnOp>(body.getTerminator());
  mlir::IRMapping map;
  for (auto [arg, operand] :
       llvm::zip(body.getArguments(), call.getArgOperands()))
    map.map(arg, operand);
  // With a per-call cleanup region the callee cannot throw (see
  // whyNotInlinable); with a shared cleanup scope its throwing calls unwind
  // into that scope just as the call did.
  bool siteMayThrow =
      call.getExceptionAttr() != nullptr && call.getCleanup().empty();
  mlir::Location loc = call.getLoc();
  mlir::OpBuilder b(call);
  llvm::SmallVector<mlir::Operation *> cloned;
  for (mlir::Operation &op : body.without_terminator())
    cloned.push_back(b.clone(op, map));
  for (auto [res, val] : llvm::zip(call->getResults(), ret.getOperands()))
    res.replaceAllUsesWith(map.lookupOrDefault(val));
  for (mlir::Operation *op : cloned) {
    op->walk([&](mlir::Operation *inner) {
      // The callee's debug scopes do not exist in the caller.
      inner->setLoc(loc);
      inner->removeAttr("ast");
      inner->removeAttr("cir.debug.var_decl");
      if (auto innerCall = mlir::dyn_cast<cir::CallOp>(inner))
        if (siteMayThrow && !innerCall.getExceptionAttr() &&
            !isNothrowCall(innerCall, symTab))
          innerCall.setExceptionAttr(mlir::UnitAttr::get(call.getContext()));
    });
  }
  call->erase();
  llvm::SmallPtrSet<mlir::Operation *, 16> erased;
  forwardParamSlots(cloned, erased);
  llvm::erase_if(cloned,
                 [&](mlir::Operation *op) { return erased.contains(op); });
  // Keep allocas at the head of their allocation scope, as CIRGen does.
  if (!cloned.empty()) {
    mlir::Operation *scope =
        cloned.front()
            ->getParentWithTrait<mlir::OpTrait::AutomaticAllocationScope>();
    for (mlir::Operation *op : cloned) {
      if (!mlir::isa<cir::AllocaOp>(op) || !scope)
        continue;
      mlir::Block *head = nullptr;
      for (mlir::Region &r : scope->getRegions())
        if (r.isAncestor(op->getParentRegion())) {
          head = &r.front();
          break;
        }
      if (head)
        op->moveBefore(head, head->begin());
    }
  }
}

//===----------------------------------------------------------------------===//
// Per-aggregate analysis.
//===----------------------------------------------------------------------===//

// InChain: borrowed, still travelling through the by-value argument chain.
enum class MS : uint8_t { NotYet, InChain, Borrowed, Owned, Moved, Dead };

enum class RoleKind : uint8_t {
  Borrow,
  Construct,
  Dtor,
  Transfer,
  Read,
  // Reads the member's owner count: the member must own its reference.
  CountRead,
  ChainPure
};
struct Role {
  RoleKind kind;
  unsigned member;
};

struct MemberInfo {
  uint64_t index;          // field index in the aggregate
  cir::GetMemberOp sample; // a get_member producing this slot
  cir::CallOp borrow;      // the copy constructor that becomes a borrow
  mlir::Value source;      // its source pointer
  cir::AllocaOp chainTmp, chainParam; // by-value chain slots, if any
};

struct State {
  llvm::SmallVector<MS, 4> m;
  bool unreachable = false;
  bool anyBorrowed() const { return llvm::is_contained(m, MS::Borrowed); }
  bool inChain() const { return llvm::is_contained(m, MS::InChain); }
  bool live() const {
    return llvm::any_of(m, [](MS s) {
      return s == MS::Borrowed || s == MS::Owned || s == MS::InChain;
    });
  }
};

class AggregateOpt {
public:
  AggregateOpt(cir::AllocaOp agg, cir::FuncOp func, mlir::SymbolTable &symTab,
               const SharedPtrFacts &facts,
               llvm::DenseMap<mlir::Operation *, bool> &readonlyCache)
      : agg(agg), func(func), symTab(symTab), facts(facts),
        readonlyCache(readonlyCache) {}

  // Empty on success; otherwise the reason, the op it is about, and its
  // category (rejectReason()).
  std::string analyze(mlir::Operation *&where);
  cir::OptRejectReason rejectReason() const { return reason; }
  void transform();
  unsigned numErased() const { return erase.size(); }
  unsigned numUpgradePoints() const { return upgrades.size(); }
  unsigned numMembers() const { return members.size(); }
  llvm::ArrayRef<MemberInfo> getMembers() const { return members; }

private:
  std::string collectUses(mlir::Operation *&where);
  std::string matchConstruction(MemberInfo &mi, cir::CallOp write,
                                mlir::Operation *&where);
  bool walkBlock(mlir::Block &block, mlir::Block::iterator it, State &st,
                 bool inEH);
  bool walkOp(mlir::Operation *op, State &st, bool inEH);
  bool handleRole(mlir::Operation *op, const Role &role, State &st, bool inEH);
  bool handleThrow(mlir::Operation *thrower, const State &st);
  bool decide(mlir::Operation *dtor, bool eraseIt);
  void noteUpgrade(mlir::Operation *before, State &st);
  bool isPure(mlir::Operation *op);
  bool isReadonlyFunc(cir::FuncOp f, unsigned depth);
  bool isLocalUnprotected(mlir::Value addr);

  cir::AllocaOp agg;
  cir::FuncOp func;
  mlir::SymbolTable &symTab;
  const SharedPtrFacts &facts;
  llvm::DenseMap<mlir::Operation *, bool> &readonlyCache;
  cir::OptRejectReason reason = cir::OptRejectReason::RcAggUnmodeledUse;

  // Record why the aggregate is rejected and return the text.
  std::string reject(cir::OptRejectReason why, std::string text) {
    reason = why;
    return text;
  }

  llvm::SmallVector<MemberInfo, 4> members;
  llvm::DenseMap<mlir::Operation *, Role> roles;
  llvm::SmallPtrSet<mlir::Operation *, 4> protectedRoots; // local sources
  bool unknownSource = false;
  llvm::DenseMap<mlir::Operation *, bool> addressTakenCache;
  bool addressTaken(cir::AllocaOp root);
  llvm::SmallVector<cir::CleanupScopeOp, 4> ehStack;
  llvm::DenseMap<mlir::Operation *, bool> decisions; // dtor -> erase?
  llvm::SmallPtrSet<mlir::Operation *, 8> erase;
  llvm::SmallPtrSet<mlir::Operation *, 16> visited;
  llvm::SmallVector<std::pair<mlir::Operation *, llvm::SmallVector<unsigned>>>
      upgrades;
  std::string failure;
  mlir::Operation *failureAt = nullptr;

  bool fail(cir::OptRejectReason category, llvm::StringRef why,
            mlir::Operation *at) {
    if (failure.empty()) {
      failure = why.str();
      failureAt = at;
      reason = category;
    }
    return false;
  }
};

bool isMemberSlotOf(mlir::Value v, cir::AllocaOp agg, uint64_t &index,
                    cir::GetMemberOp &gm) {
  gm = v.getDefiningOp<cir::GetMemberOp>();
  if (!gm || gm.getAddr() != agg.getResult())
    return false;
  index = gm.getIndex();
  return true;
}

std::string AggregateOpt::collectUses(mlir::Operation *&where) {
  // Writes per shared_ptr member, keyed by field index.
  llvm::DenseMap<uint64_t, llvm::SmallVector<cir::CallOp, 1>> writes;
  llvm::DenseMap<uint64_t, cir::GetMemberOp> samples;
  struct PendingRole {
    mlir::Operation *op;
    RoleKind kind;
    uint64_t index;
  };
  llvm::SmallVector<PendingRole> pending;

  for (mlir::OpOperand &use : agg.getResult().getUses()) {
    mlir::Operation *user = use.getOwner();
    where = user;
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    if (user->getName().getStringRef() == "cir.libc.memset" &&
        use.getOperandNumber() == 0)
      continue;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(user);
        cast && cast.getKind() == cir::CastKind::bitcast) {
      // Only the memset of -ftrivial-auto-var-init goes through a cast.
      for (mlir::OpOperand &castUse : cast.getResult().getUses())
        if (castUse.getOwner()->getName().getStringRef() != "cir.libc.memset" ||
            castUse.getOperandNumber() != 0) {
          where = castUse.getOwner();
          return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                        "aggregate address cast and used by " +
                            castUse.getOwner()->getName().getStringRef().str());
        }
      continue;
    }
    auto gm = mlir::dyn_cast<cir::GetMemberOp>(user);
    if (!gm) {
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        cir::FuncOp callee = call.getDirectCallee(symTab);
        return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                      "aggregate passed to call '" +
                          (callee ? callee.getSymName().str()
                                  : std::string("<indirect>")) +
                          "' that could not be inlined");
      }
      return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                    "aggregate used by " +
                        user->getName().getStringRef().str());
    }
    uint64_t index = gm.getIndex();
    bool refcounted = facts.isSharedPtrType(pointeeOf(gm.getResult()));
    if (refcounted)
      samples.try_emplace(index, gm);
    for (mlir::OpOperand &mu : gm.getResult().getUses()) {
      mlir::Operation *mUser = mu.getOwner();
      where = mUser;
      if (!refcounted) {
        if (auto load = mlir::dyn_cast<cir::LoadOp>(mUser))
          continue;
        if (auto store = mlir::dyn_cast<cir::StoreOp>(mUser);
            store && store.getAddr() == gm.getResult())
          continue;
        if (auto call = mlir::dyn_cast<cir::CallOp>(mUser)) {
          cir::FuncOp callee = call.getDirectCallee(symTab);
          return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                        "member address passed to call '" +
                            (callee ? callee.getSymName().str()
                                    : std::string("<indirect>")) +
                            "' that could not be inlined");
        }
        return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                      "member address used by " +
                          mUser->getName().getStringRef().str());
      }
      auto call = mlir::dyn_cast<cir::CallOp>(mUser);
      SPKind kind = call ? facts.classify(call, symTab) : SPKind::None;
      unsigned opIdx = mu.getOperandNumber();
      switch (kind) {
      case SPKind::CopyCtor:
      case SPKind::MoveCtor:
        if (opIdx == 0) {
          writes[index].push_back(call);
          continue;
        }
        pending.push_back(
            {call,
             kind == SPKind::CopyCtor ? RoleKind::Read : RoleKind::Transfer,
             index});
        continue;
      case SPKind::MoveAssign:
      case SPKind::CopyAssign:
        if (opIdx == 0)
          return reject(cir::OptRejectReason::RcAggMemberConstruction,
                        "shared_ptr member is assigned after construction");
        pending.push_back(
            {call,
             kind == SPKind::CopyAssign ? RoleKind::Read : RoleKind::Transfer,
             index});
        continue;
      case SPKind::Dtor:
        pending.push_back({call, RoleKind::Dtor, index});
        continue;
      case SPKind::Accessor:
        pending.push_back({call, RoleKind::Read, index});
        continue;
      case SPKind::CountRead:
        pending.push_back({call, RoleKind::CountRead, index});
        continue;
      case SPKind::None:
        break;
      }
      if (call) {
        cir::FuncOp callee = call.getDirectCallee(symTab);
        return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                      "shared_ptr member passed to call '" +
                          (callee ? callee.getSymName().str()
                                  : std::string("<indirect>")) +
                          "' that could not be inlined");
      }
      return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                    "shared_ptr member used by " +
                        mUser->getName().getStringRef().str());
    }
  }

  if (samples.empty()) {
    where = agg;
    return reject(cir::OptRejectReason::RcAggNoMember,
                  "aggregate has no shared_ptr member in use");
  }
  llvm::SmallVector<uint64_t> indices;
  for (auto &kv : samples)
    indices.push_back(kv.first);
  llvm::sort(indices);
  llvm::DenseMap<uint64_t, unsigned> slot;
  for (uint64_t index : indices) {
    auto &ws = writes[index];
    if (ws.size() != 1) {
      where = samples[index];
      return reject(cir::OptRejectReason::RcAggMemberConstruction,
                    "shared_ptr member " + std::to_string(index) + " has " +
                        std::to_string(ws.size()) +
                        " constructions, expected one");
    }
    MemberInfo mi;
    mi.index = index;
    mi.sample = samples[index];
    slot[index] = members.size();
    std::string why = matchConstruction(mi, ws.front(), where);
    if (!why.empty())
      return why;
    members.push_back(mi);
  }
  for (auto &p : pending)
    roles[p.op] = Role{p.kind, slot[p.index]};
  return {};
}

// The member is either copy-constructed in place, or move-constructed from
// the inlined callee's by-value parameter slot P, which was stored from a
// load of a caller temporary T that was copy-constructed from the source:
//   copy(T, S); v = load T; store v, P; move(member, P); [dtor(P)]
std::string AggregateOpt::matchConstruction(MemberInfo &mi, cir::CallOp write,
                                            mlir::Operation *&where) {
  unsigned m = members.size();
  where = write;
  SPKind kind = facts.classify(write, symTab);
  if (kind == SPKind::CopyCtor) {
    mi.borrow = write;
    mi.source = write.getArgOperands()[1];
    roles[write] = Role{RoleKind::Borrow, m};
  } else {
    mlir::Value p = write.getArgOperands()[1];
    auto param = p.getDefiningOp<cir::AllocaOp>();
    if (!param || !facts.isSharedPtrType(param.getAllocaType()))
      return reject(cir::OptRejectReason::RcAggMemberConstruction,
                    "shared_ptr member moved from something other than a "
                    "by-value parameter slot");
    cir::StoreOp store;
    llvm::SmallVector<cir::CallOp> paramDtors;
    for (mlir::OpOperand &use : param.getResult().getUses()) {
      mlir::Operation *u = use.getOwner();
      if (u == write.getOperation())
        continue;
      if (auto s = mlir::dyn_cast<cir::StoreOp>(u);
          s && s.getAddr() == p && !store) {
        store = s;
        continue;
      }
      if (auto c = mlir::dyn_cast<cir::CallOp>(u);
          c && use.getOperandNumber() == 0 &&
          facts.classify(c, symTab) == SPKind::Dtor &&
          c->getBlock() == write->getBlock() && write->isBeforeInBlock(c)) {
        paramDtors.push_back(c);
        continue;
      }
      where = u;
      return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                    "by-value parameter slot has an unrecognized use (" +
                        u->getName().getStringRef().str() + ")");
    }
    auto load =
        store ? store.getValue().getDefiningOp<cir::LoadOp>() : cir::LoadOp{};
    auto tmp =
        load ? load.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp{};
    if (!tmp || !facts.isSharedPtrType(tmp.getAllocaType()))
      return reject(
          cir::OptRejectReason::RcAggMemberConstruction,
          "by-value parameter not initialized from a caller temporary");
    cir::CallOp copy;
    for (mlir::OpOperand &use : tmp.getResult().getUses()) {
      mlir::Operation *u = use.getOwner();
      if (u == load.getOperation())
        continue;
      if (auto c = mlir::dyn_cast<cir::CallOp>(u);
          c && use.getOperandNumber() == 0 && !copy &&
          facts.classify(c, symTab) == SPKind::CopyCtor) {
        copy = c;
        continue;
      }
      where = u;
      return reject(cir::OptRejectReason::RcAggUnmodeledUse,
                    "argument temporary has an unrecognized use (" +
                        u->getName().getStringRef().str() + ")");
    }
    if (!copy)
      return reject(cir::OptRejectReason::RcAggMemberConstruction,
                    "argument temporary is not copy-constructed");
    // copy and load share a block; store and move share a block nested at or
    // after the load (the inlined constructor may sit in a synthetic try).
    mlir::Block *outer = load->getBlock();
    mlir::Operation *storeAnc =
        outer ? outer->findAncestorOpInBlock(*store) : nullptr;
    if (copy->getBlock() != outer || !copy->isBeforeInBlock(load) ||
        store->getBlock() != write->getBlock() ||
        !store->isBeforeInBlock(write) || !storeAnc ||
        storeAnc == load.getOperation() || storeAnc->isBeforeInBlock(load))
      return reject(cir::OptRejectReason::RcAggMemberConstruction,
                    "by-value argument chain is not straight-line");
    if (!load.getResult().hasOneUse())
      return reject(cir::OptRejectReason::RcAggMemberConstruction,
                    "argument temporary value has more than one use");
    mi.borrow = copy;
    mi.source = copy.getArgOperands()[1];
    mi.chainTmp = tmp;
    mi.chainParam = param;
    roles[copy] = Role{RoleKind::Borrow, m};
    roles[load] = Role{RoleKind::ChainPure, m};
    roles[store] = Role{RoleKind::ChainPure, m};
    roles[write] = Role{RoleKind::Construct, m};
    for (cir::CallOp d : paramDtors)
      roles[d] = Role{RoleKind::ChainPure, m};
  }
  if (allocaRoot(mi.source) == agg) {
    where = mi.borrow;
    return reject(cir::OptRejectReason::RcAggSourceInAggregate,
                  "copy source is part of the aggregate itself");
  }
  if (cir::AllocaOp root = allocaRoot(mi.source))
    protectedRoots.insert(root);
  else
    unknownSource = true; // reached through a pointer: may point into a local
  return {};
}

//===----------------------------------------------------------------------===//
// Purity: what may run between a borrow and its upgrade or discard.
//===----------------------------------------------------------------------===//

bool isPlainLoad(cir::LoadOp load) {
  return !load.getIsVolatile() && !load.getMemOrder();
}

bool isPlainStore(cir::StoreOp store) {
  return !store.getIsVolatile() && !store.getMemOrder();
}

void createPlainStore(mlir::OpBuilder &b, mlir::Location loc, mlir::Value v,
                      mlir::Value addr) {
  cir::StoreOp::create(b, loc, v, addr, /*is_volatile=*/false,
                       /*is_nontemporal=*/false,
                       /*alignment=*/mlir::IntegerAttr{},
                       /*sync_scope=*/cir::SyncScopeKindAttr{},
                       /*mem_order=*/cir::MemOrderAttr{}, /*tbaa=*/{});
}

// Whether the alloca's address reaches anything but loads, stores into it and
// shared_ptr members (which by contract do not keep the address).
bool AggregateOpt::addressTaken(cir::AllocaOp root) {
  auto [it, inserted] = addressTakenCache.try_emplace(root, true);
  if (!inserted)
    return it->second;
  llvm::SmallVector<mlir::Value> work{root.getResult()};
  while (!work.empty()) {
    mlir::Value v = work.pop_back_val();
    for (mlir::OpOperand &use : v.getUses()) {
      mlir::Operation *user = use.getOwner();
      if (mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp, cir::PtrStrideOp>(
              user) ||
          (mlir::isa<cir::CastOp>(user) &&
           mlir::cast<cir::CastOp>(user).getKind() == cir::CastKind::bitcast)) {
        work.push_back(user->getResult(0));
        continue;
      }
      if (mlir::isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(
              user) ||
          user->getName().getStringRef() == "cir.libc.memset")
        continue;
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user);
          store && store.getAddr() == v && store.getValue() != v)
        continue;
      if (auto call = mlir::dyn_cast<cir::CallOp>(user);
          call && facts.classify(call, symTab) != SPKind::None)
        continue;
      return true; // stays cached as taken
    }
  }
  addressTakenCache[root] = false;
  return false;
}

// A store or construction into local storage that cannot hold a source. A
// source reached through a pointer might point into any local whose address
// was taken.
bool AggregateOpt::isLocalUnprotected(mlir::Value addr) {
  cir::AllocaOp root = allocaRoot(addr);
  if (!root || protectedRoots.contains(root))
    return false;
  return !unknownSource || !addressTaken(root);
}

// A function that only reads memory and writes its own locals, transitively.
bool AggregateOpt::isReadonlyFunc(cir::FuncOp f, unsigned depth) {
  if (!f || f.isDeclaration() || depth > 6)
    return false;
  auto it = readonlyCache.find(f);
  if (it != readonlyCache.end())
    return it->second;
  readonlyCache[f] = false; // recursion is not readonly
  unsigned count = 0;
  bool ok = true;
  f.getBody().walk([&](mlir::Operation *op) {
    if (!ok)
      return mlir::WalkResult::interrupt();
    if (++count > 400) {
      ok = false;
      return mlir::WalkResult::interrupt();
    }
    if (mlir::isa<cir::ReturnOp, cir::YieldOp, cir::ConditionOp, cir::AllocaOp,
                  cir::IfOp, cir::ScopeOp, cir::TernaryOp, cir::ForOp,
                  cir::WhileOp, cir::DoWhileOp, cir::BreakOp, cir::ContinueOp>(
            op))
      return mlir::WalkResult::advance();
    if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
      ok = isPlainLoad(load);
      return mlir::WalkResult::advance();
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      cir::AllocaOp root = allocaRoot(store.getAddr());
      ok = isPlainStore(store) && root &&
           root->getParentOfType<cir::FuncOp>() == f;
      return mlir::WalkResult::advance();
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (!call.getCalleeAttr()) {
        ok = false;
      } else if (cir::FuncOp callee = call.getDirectCallee(symTab);
                 callee && hasRole(callee, cir::RefcountRole::CountObserver)) {
        // Reads the number of owners of some shared_ptr, which may be a
        // borrowed member.
        ok = false;
      } else if (facts.classify(call, symTab) != SPKind::Accessor) {
        ok = isReadonlyFunc(call.getDirectCallee(symTab), depth + 1);
      }
      return mlir::WalkResult::advance();
    }
    ok = op->getNumRegions() == 0 && mlir::isMemoryEffectFree(op);
    return mlir::WalkResult::advance();
  });
  readonlyCache[f] = ok;
  return ok;
}

bool AggregateOpt::isPure(mlir::Operation *op) {
  if (auto load = mlir::dyn_cast<cir::LoadOp>(op))
    return isPlainLoad(load);
  if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
    return isPlainStore(store) && isLocalUnprotected(store.getAddr());
  if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
    return true;
  if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op))
    return !alloca.isDynamic();
  if (op->getName().getStringRef() == "cir.libc.memset")
    return isLocalUnprotected(op->getOperand(0));
  if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
    if (!call.getCalleeAttr())
      return false;
    auto args = call.getArgOperands();
    switch (facts.classify(call, symTab)) {
    case SPKind::CopyCtor: // only increments
      return isLocalUnprotected(args[0]);
    case SPKind::MoveCtor:
      return isLocalUnprotected(args[0]) && isLocalUnprotected(args[1]);
    case SPKind::Accessor:
      return true;
    case SPKind::CountRead: // reads the number of owners
    case SPKind::Dtor:      // may release the last reference
    case SPKind::CopyAssign:
    case SPKind::MoveAssign:
      return false;
    case SPKind::None:
      break;
    }
    cir::FuncOp callee = call.getDirectCallee(symTab);
    if (!callee)
      return false;
    if (hasRole(callee, cir::RefcountRole::CountObserver))
      return false;
    // Deallocation runs no destructor and touches no live object.
    if (hasRole(callee, cir::RefcountRole::Deallocate))
      return true;
    // Library contract: destroying a local std::string only frees its own
    // character buffer. It writes no shared_ptr, and a string object holds
    // none, so even a source reached through a pointer cannot be in it.
    if (hasRole(callee, cir::RefcountRole::PureDestroy)) {
      cir::AllocaOp root = args.empty() ? cir::AllocaOp{} : allocaRoot(args[0]);
      return root && !protectedRoots.contains(root);
    }
    return isReadonlyFunc(callee, 0);
  }
  if (auto ternary = mlir::dyn_cast<cir::TernaryOp>(op)) {
    bool ok = true;
    ternary->walk([&](mlir::Operation *inner) {
      if (inner == op || mlir::isa<cir::YieldOp>(inner))
        return;
      if (!isPure(inner))
        ok = false;
    });
    return ok;
  }
  return op->getNumRegions() == 0 && mlir::isMemoryEffectFree(op);
}

//===----------------------------------------------------------------------===//
// The walk.
//===----------------------------------------------------------------------===//

bool mayThrow(mlir::Operation *op) {
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return call.getExceptionAttr() != nullptr;
  return op->getName().getStringRef() == "cir.throw";
}

bool isInCleanupRegion(mlir::Operation *op) {
  for (mlir::Operation *p = op; p; p = p->getParentOp()) {
    mlir::Operation *parent = p->getParentOp();
    if (auto cs = mlir::dyn_cast_if_present<cir::CleanupScopeOp>(parent))
      if (cs.getCleanup().isAncestor(p->getParentRegion()))
        return true;
    if (auto call = mlir::dyn_cast_if_present<cir::CallOp>(parent))
      if (call.getCleanup().isAncestor(p->getParentRegion()))
        return true;
  }
  return false;
}

bool AggregateOpt::decide(mlir::Operation *dtor, bool eraseIt) {
  auto [it, inserted] = decisions.try_emplace(dtor, eraseIt);
  if (!inserted && it->second != eraseIt)
    return fail(cir::OptRejectReason::RcAggMemberState,
                "member destructor reached both borrowed and owned", dtor);
  if (eraseIt)
    erase.insert(dtor);
  return true;
}

void AggregateOpt::noteUpgrade(mlir::Operation *before, State &st) {
  llvm::SmallVector<unsigned> ms;
  for (unsigned i = 0, e = st.m.size(); i != e; ++i)
    if (st.m[i] == MS::Borrowed) {
      ms.push_back(i);
      st.m[i] = MS::Owned;
    }
  if (!ms.empty())
    upgrades.push_back({before, std::move(ms)});
}

bool AggregateOpt::handleRole(mlir::Operation *op, const Role &role, State &st,
                              bool inEH) {
  visited.insert(op);
  MS &s = st.m[role.member];
  switch (role.kind) {
  case RoleKind::Borrow:
    if (inEH || s != MS::NotYet)
      return fail(cir::OptRejectReason::RcAggMemberConstruction,
                  "member constructed twice or on an exception path", op);
    s = members[role.member].chainParam ? MS::InChain : MS::Borrowed;
    return true;
  case RoleKind::ChainPure:
    if (s != MS::InChain && s != MS::Borrowed && s != MS::Owned)
      return fail(cir::OptRejectReason::RcAggMemberConstruction,
                  "by-value argument chain out of order", op);
    return true;
  case RoleKind::Construct:
    if (s != MS::InChain)
      return fail(cir::OptRejectReason::RcAggMemberConstruction,
                  "by-value argument chain out of order", op);
    s = MS::Borrowed;
    return true;
  case RoleKind::Dtor:
    if (s == MS::Borrowed) {
      if (!decide(op, true))
        return false;
    } else if (s == MS::Owned || s == MS::Moved) {
      if (!decide(op, false))
        return false;
    } else {
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "member destroyed outside its lifetime", op);
    }
    s = MS::Dead;
    return true;
  case RoleKind::Transfer:
    if (inEH)
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "member moved out on an exception path", op);
    if (s != MS::Borrowed && s != MS::Owned)
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "member moved out outside its lifetime", op);
    if (st.inChain())
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "member moved out while another is in an argument chain", op);
    noteUpgrade(op, st);
    s = MS::Moved;
    return true;
  case RoleKind::Read:
    if (s != MS::Borrowed && s != MS::Owned && s != MS::Moved)
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "member read outside its lifetime", op);
    return true;
  case RoleKind::CountRead:
    if (s != MS::Borrowed && s != MS::Owned && s != MS::Moved)
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "member read outside its lifetime", op);
    if (s == MS::Borrowed) {
      if (inEH || st.inChain())
        return fail(cir::OptRejectReason::RcAggMemberState,
                    "member's owner count read where it cannot own its "
                    "reference again",
                    op);
      noteUpgrade(op, st);
    }
    return true;
  }
  return false;
}

bool AggregateOpt::handleThrow(mlir::Operation *thrower, const State &st) {
  State s = st;
  // A call with its own cleanup region runs the whole active-destructor
  // prefix there and resumes.
  if (auto call = mlir::dyn_cast<cir::CallOp>(thrower);
      call && !call.getCleanup().empty())
    return walkBlock(call.getCleanup().front(),
                     call.getCleanup().front().begin(), s, /*inEH=*/true);
  for (auto it = ehStack.rbegin(); it != ehStack.rend(); ++it) {
    mlir::Region &cleanup = it->getCleanup();
    if (cleanup.empty())
      continue;
    if (!walkBlock(cleanup.front(), cleanup.front().begin(), s,
                   /*inEH=*/true))
      return false;
    if (s.unreachable)
      break;
  }
  return true;
}

static bool containsRole(mlir::Operation *op,
                         const llvm::DenseMap<mlir::Operation *, Role> &roles) {
  bool found = false;
  op->walk([&](mlir::Operation *inner) {
    if (inner != op && roles.count(inner))
      found = true;
  });
  return found;
}

bool AggregateOpt::walkBlock(mlir::Block &block, mlir::Block::iterator it,
                             State &st, bool inEH) {
  for (; it != block.end(); ++it) {
    if (!walkOp(&*it, st, inEH))
      return false;
    if (st.unreachable)
      return true;
  }
  return true;
}

bool AggregateOpt::walkOp(mlir::Operation *op, State &st, bool inEH) {
  if (auto it = roles.find(op); it != roles.end())
    return handleRole(op, it->second, st, inEH);

  if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
    State thenSt = st, elseSt = st;
    mlir::Region &thenR = ifOp.getThenRegion();
    mlir::Region &elseR = ifOp.getElseRegion();
    if (!thenR.empty() &&
        !walkBlock(thenR.front(), thenR.front().begin(), thenSt, inEH))
      return false;
    if (!elseR.empty() &&
        !walkBlock(elseR.front(), elseR.front().begin(), elseSt, inEH))
      return false;
    if (thenSt.unreachable) {
      st = elseSt;
      return true;
    }
    if (elseSt.unreachable) {
      st = thenSt;
      return true;
    }
    // A branch still borrowing where the other already upgraded upgrades at
    // its own end.
    auto upgradeAtEnd = [&](mlir::Region &r, State &mine, const State &other) {
      if (r.empty())
        return;
      bool need = false;
      for (unsigned i = 0, e = mine.m.size(); i != e; ++i)
        if (mine.m[i] == MS::Borrowed && other.m[i] == MS::Owned)
          need = true;
      if (need && !inEH && !mine.inChain())
        noteUpgrade(r.front().getTerminator(), mine);
    };
    upgradeAtEnd(thenR, thenSt, elseSt);
    upgradeAtEnd(elseR, elseSt, thenSt);
    // A moved-from member is empty: destroying, copying or upgrading it does
    // nothing, so it joins whatever the other branch holds.
    for (unsigned i = 0, e = st.m.size(); i != e; ++i) {
      MS a = thenSt.m[i], b = elseSt.m[i];
      if (a == b)
        st.m[i] = a;
      else if (a == MS::Moved && (b == MS::Borrowed || b == MS::Owned))
        st.m[i] = b;
      else if (b == MS::Moved && (a == MS::Borrowed || a == MS::Owned))
        st.m[i] = a;
      else if (inEH)
        st.m[i] = MS::Dead; // only later destructors look at it
      else
        return fail(cir::OptRejectReason::RcAggMemberState,
                    "member states differ after a branch", op);
    }
    return true;
  }
  if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
    mlir::Region &r = scope.getScopeRegion();
    return r.empty() || walkBlock(r.front(), r.front().begin(), st, inEH);
  }
  if (auto cs = mlir::dyn_cast<cir::CleanupScopeOp>(op)) {
    mlir::Region &body = cs.getBody();
    if (body.empty())
      return true;
    if (inEH)
      return walkBlock(body.front(), body.front().begin(), st, inEH);
    ehStack.push_back(cs);
    bool ok = walkBlock(body.front(), body.front().begin(), st, inEH);
    ehStack.pop_back();
    return ok;
  }
  if (mlir::isa<cir::ReturnOp, cir::BreakOp, cir::ContinueOp>(op)) {
    if (st.live())
      return fail(cir::OptRejectReason::RcAggMemberState,
                  "control leaves the aggregate's scope while a member is "
                  "live",
                  op);
    st.unreachable = true;
    return true;
  }
  if (mlir::isa<cir::YieldOp>(op))
    return true;
  if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op);
      tryOp && tryOp.getSynthetic()) {
    // A synthetic try only scopes per-call cleanups; its unwind resumes.
    mlir::Region &r = tryOp.getTryRegion();
    return r.empty() || walkBlock(r.front(), r.front().begin(), st, inEH);
  }
  if (mlir::isa<cir::ForOp, cir::WhileOp, cir::DoWhileOp, cir::TryOp>(op)) {
    if (containsRole(op, roles))
      return fail(cir::OptRejectReason::RcAggControlFlow,
                  "aggregate used inside a nested loop or try", op);
    if (st.anyBorrowed()) {
      if (inEH || st.inChain())
        return fail(cir::OptRejectReason::RcAggControlFlow,
                    "loop while members are borrowed", op);
      noteUpgrade(op, st);
    }
    if (mlir::isa<cir::TryOp>(op) && st.live())
      return fail(cir::OptRejectReason::RcAggControlFlow,
                  "try region while a member is live", op);
    return true;
  }
  if (op->getNumRegions() && !mlir::isa<cir::TernaryOp>(op) &&
      containsRole(op, roles))
    return fail(cir::OptRejectReason::RcAggControlFlow,
                ("aggregate used inside " + op->getName().getStringRef()).str(),
                op);
  if ((st.anyBorrowed() || st.inChain()) && !isPure(op)) {
    if (inEH)
      return fail(cir::OptRejectReason::RcAggControlFlow,
                  ("'" + op->getName().getStringRef() +
                   "' on an exception path is not pure while members are "
                   "borrowed")
                      .str(),
                  op);
    if (st.inChain())
      return fail(cir::OptRejectReason::RcAggMemberConstruction,
                  ("'" + op->getName().getStringRef() +
                   "' is not pure inside a by-value argument chain")
                      .str(),
                  op);
    noteUpgrade(op, st);
  }
  if (!inEH && mayThrow(op) && llvm::any_of(st.m, [](MS s) {
        return s == MS::Borrowed || s == MS::Owned;
      }))
    return handleThrow(op, st);
  return true;
}

std::string AggregateOpt::analyze(mlir::Operation *&where) {
  std::string why = collectUses(where);
  if (!why.empty())
    return why;
  mlir::Block *root = agg->getBlock();
  // The first construction in program order; every other one must follow it
  // in its block or in a region nested there, so the walk reaches it.
  mlir::Operation *start = nullptr;
  root->walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (start)
      return mlir::WalkResult::interrupt();
    auto it = roles.find(op);
    if (it != roles.end() && it->second.kind == RoleKind::Borrow)
      start = op;
    return mlir::WalkResult::advance();
  });
  if (!start) {
    where = agg;
    return reject(cir::OptRejectReason::RcAggControlFlow,
                  "member constructions are outside the aggregate's scope");
  }
  for (MemberInfo &mi : members) {
    mlir::Operation *anc = start->getBlock()->findAncestorOpInBlock(*mi.borrow);
    if (!anc ||
        (anc != mi.borrow.getOperation() && anc->isBeforeInBlock(start)) ||
        (anc == mi.borrow.getOperation() &&
         mi.borrow->isBeforeInBlock(start))) {
      where = mi.borrow;
      return reject(cir::OptRejectReason::RcAggControlFlow,
                    "member constructions are not nested after the first one");
    }
  }
  llvm::SmallVector<cir::CleanupScopeOp> innermostFirst;
  for (mlir::Operation *p = start; p->getBlock() != root;) {
    mlir::Operation *parent = p->getParentOp();
    where = start;
    if (!parent || parent == func.getOperation())
      return reject(cir::OptRejectReason::RcAggControlFlow,
                    "aggregate constructed outside the scope of its alloca");
    if (auto cs = mlir::dyn_cast<cir::CleanupScopeOp>(parent)) {
      if (!cs.getBody().isAncestor(p->getParentRegion()))
        return reject(cir::OptRejectReason::RcAggControlFlow,
                      "aggregate constructed inside a cleanup region");
      innermostFirst.push_back(cs);
    } else if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent)) {
      if (!tryOp.getSynthetic() ||
          !tryOp.getTryRegion().isAncestor(p->getParentRegion()))
        return reject(cir::OptRejectReason::RcAggControlFlow,
                      "aggregate constructed inside a try with handlers");
    } else if (!mlir::isa<cir::ScopeOp>(parent)) {
      return ("aggregate constructed under " + parent->getName().getStringRef())
          .str();
    }
    p = parent;
  }
  ehStack.assign(innermostFirst.rbegin(), innermostFirst.rend());

  State st;
  st.m.assign(members.size(), MS::NotYet);
  mlir::Block *blk = start->getBlock();
  mlir::Block::iterator it = start->getIterator();
  while (true) {
    if (!walkBlock(*blk, it, st, /*inEH=*/false)) {
      where = failureAt;
      return failure;
    }
    if (st.unreachable || blk == root)
      break;
    mlir::Operation *parent = blk->getParentOp();
    if (mlir::isa<cir::CleanupScopeOp>(parent))
      ehStack.pop_back();
    blk = parent->getBlock();
    it = std::next(parent->getIterator());
  }
  if (!st.unreachable && st.live()) {
    where = agg;
    return reject(cir::OptRejectReason::RcAggMemberState,
                  "a member is still live at the end of the aggregate's scope");
  }
  for (auto &[op, role] : roles) {
    if (visited.contains(op))
      continue;
    // A cleanup destructor no modeled throw reaches only runs on unwinding
    // from a call CIRGen marked nothrow; it keeps its original behavior.
    if (role.kind == RoleKind::Dtor && isInCleanupRegion(op))
      continue;
    where = op;
    return reject(cir::OptRejectReason::RcAggMemberState,
                  "aggregate used on a path the analysis does not reach");
  }
  if (erase.empty()) {
    where = agg;
    std::string why =
        "no path destroys the aggregate while its members are borrowed";
    if (!upgrades.empty()) {
      mlir::Operation *first = upgrades.front().first;
      why += " (upgraded before " + first->getName().getStringRef().str();
      if (auto call = mlir::dyn_cast<cir::CallOp>(first);
          call && call.getCalleeAttr())
        why += " to '" + call.getCalleeAttr().getValue().str() + "'";
      why += ")";
      where = first;
    }
    return reject(cir::OptRejectReason::RcAggNoBenefit, why);
  }
  return {};
}

void AggregateOpt::transform() {
  mlir::OpBuilder allocaBuilder(agg);
  for (auto &[before, ms] : upgrades) {
    mlir::OpBuilder b(before);
    mlir::Location loc = before->getLoc();
    for (unsigned i : ms) {
      MemberInfo &mi = members[i];
      mlir::IRMapping map;
      map.map(mi.sample.getAddr(), agg.getResult());
      mlir::Value slot = b.clone(*mi.sample, map)->getResult(0);
      mlir::Type spTy = pointeeOf(slot);
      auto tmp = cir::AllocaOp::create(allocaBuilder, loc, slot.getType(), spTy,
                                       "refcount.upgrade",
                                       allocaBuilder.getI64IntegerAttr(8));
      mlir::Operation *copy = b.clone(*mi.borrow);
      copy->setOperand(0, tmp.getResult());
      copy->setOperand(1, slot);
      copy->setLoc(loc);
      auto owned = cir::LoadOp::create(b, loc, spTy, tmp.getResult());
      createPlainStore(b, loc, owned.getResult(), slot);
      ++NumAggUpgrades;
    }
  }
  for (MemberInfo &mi : members) {
    mlir::OpBuilder b(mi.borrow);
    mlir::Location loc = mi.borrow.getLoc();
    mlir::Value dst = mi.borrow.getArgOperands()[0];
    auto bits = cir::LoadOp::create(b, loc, pointeeOf(mi.source), mi.source);
    createPlainStore(b, loc, bits.getResult(), dst);
    mi.borrow->erase();
    ++NumAggMembersBorrowed;
  }
  for (mlir::Operation *d : erase) {
    d->erase();
    ++NumAggDtorsErased;
  }
}

//===----------------------------------------------------------------------===//
// The pass.
//===----------------------------------------------------------------------===//

std::string allocaName(cir::AllocaOp a) { return a.getName().str(); }

void collectCandidates(cir::FuncOp f, const SharedPtrFacts &facts,
                       llvm::SmallVectorImpl<cir::AllocaOp> &out) {
  f.walk([&](cir::AllocaOp a) {
    if (facts.hasSharedPtrMember(
            mlir::dyn_cast<cir::RecordType>(a.getAllocaType())))
      out.push_back(a);
  });
}

// The first call that takes the aggregate or one of its members and is not a
// shared_ptr member function on a member.
cir::CallOp findCallToInline(cir::AllocaOp agg, const SharedPtrFacts &facts,
                             mlir::SymbolTable &symTab) {
  llvm::SmallVector<mlir::Value> work{agg.getResult()};
  while (!work.empty()) {
    mlir::Value v = work.pop_back_val();
    for (mlir::OpOperand &use : v.getUses()) {
      mlir::Operation *user = use.getOwner();
      if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(user)) {
        work.push_back(gm.getResult());
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (facts.classify(call, symTab) != SPKind::None &&
            facts.isSharedPtrType(pointeeOf(v)))
          continue;
        return call;
      }
    }
  }
  return {};
}

llvm::TrackingStatistic *aggRejectCounter(cir::OptRejectReason reason) {
  switch (reason) {
  case cir::OptRejectReason::RcAggNotInlinable:
    return &NumAggRejectedNotInlinable;
  case cir::OptRejectReason::RcAggMemberConstruction:
    return &NumAggRejectedMemberConstruction;
  case cir::OptRejectReason::RcAggMemberState:
    return &NumAggRejectedMemberState;
  case cir::OptRejectReason::RcAggControlFlow:
    return &NumAggRejectedControlFlow;
  case cir::OptRejectReason::RcAggSourceInAggregate:
    return &NumAggRejectedSourceInAggregate;
  case cir::OptRejectReason::RcAggNoMember:
    return &NumAggRejectedNoMember;
  case cir::OptRejectReason::RcAggNoBenefit:
    return &NumAggRejectedNoBenefit;
  default:
    return &NumAggRejectedUnmodeledUse;
  }
}

} // namespace

//===----------------------------------------------------------------------===//
// The phase.
//===----------------------------------------------------------------------===//

void RefcountOptPass::runAggregatePhase() {
  mlir::ModuleOp mod = theModule;
  if (!mod)
    mod = getOperation()->getParentOfType<mlir::ModuleOp>();
  if (!mod)
    return;
  mlir::SymbolTable symTab(mod);
  SharedPtrFacts facts(mod);
  llvm::DenseMap<mlir::Operation *, bool> readonlyCache;
  llvm::SmallVector<cir::FuncOp> funcs;
  mod.walk([&](cir::FuncOp f) {
    if (!f.isDeclaration())
      funcs.push_back(f);
  });

  for (cir::FuncOp f : funcs) {
    llvm::SmallVector<cir::AllocaOp> cands;
    collectCandidates(f, facts, cands);
    if (cands.empty())
      continue;
    // Inline into a clone, and keep it only if some aggregate is transformed.
    auto clone = mlir::cast<cir::FuncOp>(f->clone());
    // Reference variables bound to an aggregate are single-store slots.
    {
      llvm::SmallVector<mlir::Operation *> slots;
      clone.walk([&](cir::AllocaOp a) { slots.push_back(a); });
      llvm::SmallPtrSet<mlir::Operation *, 16> erased;
      forwardParamSlots(slots, erased);
    }
    llvm::SmallVector<cir::AllocaOp> ccands;
    collectCandidates(clone, facts, ccands);

    llvm::SmallVector<std::string> blocked(ccands.size());
    llvm::SmallVector<mlir::Operation *> blockedAt(ccands.size(), nullptr);
    unsigned inlined = 0;
    while (inlined < kMaxInlinesPerFunction) {
      bool changed = false;
      for (unsigned i = 0, e = ccands.size(); i != e; ++i) {
        if (!blocked[i].empty())
          continue;
        cir::CallOp call = findCallToInline(ccands[i], facts, symTab);
        if (!call)
          continue;
        // A complete-object constructor is usually an alias of the base one.
        cir::FuncOp callee =
            call.getCalleeAttr() ? call.getDirectCallee(symTab) : cir::FuncOp{};
        for (unsigned hop = 0; callee && callee.getAliaseeAttr() && hop < 4;
             ++hop)
          callee =
              symTab.lookup<cir::FuncOp>(callee.getAliaseeAttr().getValue());
        std::string why =
            callee ? whyNotInlinable(call, callee, clone, symTab)
                   : std::string("indirect call or unresolved alias");
        if (!why.empty()) {
          blocked[i] =
              "call '" +
              (call.getCalleeAttr() ? call.getCalleeAttr().getValue().str()
                                    : std::string("<indirect>")) +
              "' cannot be inlined (" + why + ")";
          blockedAt[i] = call;
          continue;
        }
        inlineCall(call, callee, symTab);
        ++inlined;
        changed = true;
      }
      if (!changed)
        break;
    }

    LLVM_DEBUG({
      llvm::dbgs() << "cir-refcount-opt aggregates: after inlining\n";
      clone->print(llvm::dbgs());
      llvm::dbgs() << "\n";
    });
    bool applied = false;
    for (unsigned i = 0, e = ccands.size(); i != e; ++i) {
      cir::AllocaOp agg = ccands[i];
      std::string name = allocaName(agg);
      if (!blocked[i].empty()) {
        emitMissedRemark(
            blockedAt[i],
            "aggregate passed to a call that cannot "
            "be inlined",
            cir::OptRejectReason::RcAggNotInlinable,
            aggRejectCounter(cir::OptRejectReason::RcAggNotInlinable),
            "local aggregate '" + name + "': " + blocked[i]);
        continue;
      }
      AggregateOpt opt(agg, clone, symTab, facts, readonlyCache);
      mlir::Operation *where = nullptr;
      std::string why = opt.analyze(where);
      if (!why.empty()) {
        emitMissedRemark(where ? where : agg.getOperation(),
                         "aggregate members cannot borrow", opt.rejectReason(),
                         aggRejectCounter(opt.rejectReason()),
                         "local aggregate '" + name + "': " + why);
        continue;
      }
      cir::emitOptimizationRemark(
          agg, kPassName,
          "aggregate: local aggregate '" + name +
              "': " + llvm::Twine(opt.numMembers()) +
              " shared_ptr member copies borrow; " +
              llvm::Twine(opt.numErased()) +
              " member destructors erased; owned copies made at " +
              llvm::Twine(opt.numUpgradePoints()) + " upgrade points");
      ++NumAggTransformed;
      if (!evaluateOnly) {
        opt.transform();
        applied = true;
      }
    }
    // Inlining happened in the clone, so it only counts once the clone is kept.
    if (applied) {
      f.getBody().takeBody(clone.getBody());
      NumAggCallsInlined += inlined;
    }
    clone->erase();
  }
}
