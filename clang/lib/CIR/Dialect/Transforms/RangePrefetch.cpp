//===- RangePrefetch.cpp - Prefetch through fields of later elements ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Opt-in module pass (`--cir-range-prefetch`, off by default). For a
// range-for over a `std::vector` of records whose body reads memory that a
// field of the current element points to (the buffer of a vector or string
// member, or the target of a pointer member), it prefetches the same memory
// for the element D iterations ahead:
//
//   for (const Node &nd : nodes) {
//     // added: k = min(D, end - cur - 1);
//     //        prefetch(cur[k].indices.data());
//     for (int i : nd.indices) ...
//   }
//
// The element `cur + k` is in [cur, end), so it is a complete object of the
// vector, and reading a member of it is valid at any point of the iteration.
// A range-for cannot change the vector's size (that would invalidate its end
// iterator), so `end` stays valid. The read value is used only as a
// prefetch address, and a prefetch has no effect on the program's behavior.
//
// The loop is a range-for: its iterators live in two slots that only the
// loop's own begin(), end(), comparison, dereference and increment calls
// use, and they come from begin() and end() of one vector. Iterators are
// libc++'s `__wrap_iter<T *>` or libstdc++'s `__gnu_cxx::__normal_iterator`.
//
//===----------------------------------------------------------------------===//

#include "LibraryVetting.h"
#include "LoopContainerAdapter.h"
#include "PassDetail.h"
#include "StdLibrary.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/Pass.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/Basic/Sanitizers.h"
#include "clang/Basic/SourceManager.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/CommandLine.h"

#include <algorithm>
#include <functional>
#include <string>

using namespace mlir;
using namespace cir::loopopt;

namespace mlir {
#define GEN_PASS_DEF_RANGEPREFETCH
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

static llvm::cl::opt<unsigned>
    clDistance("cir-range-prefetch-distance", llvm::cl::init(4),
               llvm::cl::Hidden,
               llvm::cl::desc("How many elements ahead to prefetch"));

static llvm::cl::opt<bool> clIndexLoops(
    "cir-range-prefetch-index-loops", llvm::cl::init(true), llvm::cl::Hidden,
    llvm::cl::desc("Also prefetch in loops that access a vector as v[i] with "
                   "an index the loop steps by one"));

static llvm::cl::opt<bool> clSmartPointers(
    "cir-range-prefetch-pointers", llvm::cl::init(true), llvm::cl::Hidden,
    llvm::cl::desc("Also prefetch the objects that pointer elements and "
                   "std::unique_ptr / std::shared_ptr elements or members "
                   "point to"));

static llvm::cl::opt<bool> clAccessors(
    "cir-range-prefetch-accessors", llvm::cl::init(true), llvm::cl::Hidden,
    llvm::cl::desc("Also look one call deep: accessors that return a member "
                   "and member functions that read through pointer members"));

static llvm::cl::opt<unsigned> clMinBody(
    "cir-range-prefetch-min-body", llvm::cl::init(40), llvm::cl::Hidden,
    llvm::cl::desc("Skip loops whose body has fewer operations than this and "
                   "no nested loop"));

namespace {

constexpr unsigned kMaxPerLoop = 4;

/// A record element, or a pointer element whose object can be prefetched.
bool isPrefetchableElement(Type t) {
  return isa<cir::RecordType>(t) ||
         (clSmartPointers && isa<cir::PointerType>(t));
}

/// The element pointer type of a range iterator record: libc++'s
/// `__wrap_iter<T *>` or libstdc++'s `__gnu_cxx::__normal_iterator<T *, C>`,
/// each a record with one pointer member.
cir::PointerType iteratorElementPtr(Type t) {
  auto rec = dyn_cast<cir::RecordType>(t);
  if (!rec || rec.isIncomplete() || rec.getMembers().size() != 1)
    return {};
  cir::PointerType elemPtrTy;
  if (isWrapIterType(rec, &elemPtrTy))
    return elemPtrTy;
  if (!rec.getName() ||
      !rec.getName().getValue().starts_with("__gnu_cxx::__normal_iterator<"))
    return {};
  return dyn_cast<cir::PointerType>(rec.getMembers()[0]);
}

/// The function a direct call targets, with its AST declaration from a
/// system header.
const clang::FunctionDecl *systemCallee(cir::CallOp call,
                                        SymbolTableCollection &symbols) {
  if (call.isIndirect() || !call.getCalleeAttr())
    return nullptr;
  auto fn =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  if (!fn)
    return nullptr;
  const clang::FunctionDecl *fd = cir::stdlib::getFunctionDecl(fn);
  if (!fd)
    return nullptr;
  const clang::SourceManager &sm = fd->getASTContext().getSourceManager();
  if (!sm.isInSystemHeader(fd->getLocation()))
    return nullptr;
  return fd;
}

/// The overloaded operator a call to an iterator operation implements.
clang::OverloadedOperatorKind iteratorOperator(cir::CallOp call,
                                               SymbolTableCollection &symbols) {
  const clang::FunctionDecl *fd = systemCallee(call, symbols);
  return fd ? fd->getOverloadedOperator() : clang::OO_None;
}

/// Follows `v` to the alloca it was loaded from, when it is a load.
cir::AllocaOp loadedSlot(Value v) {
  auto ld = v.getDefiningOp<cir::LoadOp>();
  return ld ? ld.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
}

/// The single store to `slot`, when there is exactly one.
cir::StoreOp onlyStore(cir::AllocaOp slot) {
  cir::StoreOp found;
  for (Operation *user : cir::nonDebugUsers(slot.getResult())) {
    auto st = dyn_cast<cir::StoreOp>(user);
    if (!st)
      continue;
    if (st.getAddr() != slot.getResult() || found)
      return {};
    found = st;
  }
  return found;
}

/// A container call: which container family, which member, on what object.
/// The std-library layer classifies both libc++ and libstdc++; the loop
/// adapter is the fallback for what it leaves out.
struct ContainerUse {
  bool vector = false;
  bool string = false;
  ContainerMember member;
  Value object;
};

std::optional<ContainerUse> classifyUse(cir::CallOp call,
                                        SymbolTableCollection &symbols) {
  if (auto info = cir::stdlib::classifyStdCall(call, symbols)) {
    ContainerUse u;
    u.vector = info->family == cir::stdlib::StdFamily::Vector;
    u.string = info->family == cir::stdlib::StdFamily::BasicString;
    u.object = info->object;
    switch (info->member) {
    case cir::stdlib::StdMember::Begin:
      u.member = ContainerMember::Begin;
      break;
    case cir::stdlib::StdMember::End:
      u.member = ContainerMember::End;
      break;
    case cir::stdlib::StdMember::Data:
      u.member = ContainerMember::Data;
      break;
    case cir::stdlib::StdMember::Index:
    case cir::stdlib::StdMember::At:
    case cir::stdlib::StdMember::Front:
    case cir::stdlib::StdMember::Back:
      u.member = ContainerMember::Index;
      break;
    default:
      // A member that does not read the elements (size(), capacity(), ...)
      // or that changes the container.
      u.member = ContainerMember::Size;
      break;
    }
    if (u.vector || u.string)
      return u;
  }
  if (auto cc = classifyContainerCall(call)) {
    ContainerUse u;
    u.vector = isVectorFamily(cc->family);
    u.string = cc->family == ContainerFamily::BasicString;
    u.member = cc->member;
    u.object = cc->object;
    if (u.vector || u.string)
      return u;
  }
  return std::nullopt;
}

/// When `call` calls a member function whose body only returns begin() or
/// end() (`want`) of a std::vector member of `*this`, such as
/// `iterator begin() { return items_.begin(); }`: the member path from
/// `this` to that vector.
std::optional<llvm::SmallVector<unsigned, 4>>
forwardedVectorMember(cir::CallOp call, ContainerMember want,
                      SymbolTableCollection &symbols) {
  if (call.isIndirect() || !call.getCalleeAttr() ||
      call.getArgOperands().size() != 1 || call.getNumResults() != 1)
    return std::nullopt;
  auto fn =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  if (!fn || fn.isDeclaration() || !fn.getBody().hasOneBlock())
    return std::nullopt;
  const auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      cir::stdlib::getFunctionDecl(fn));
  if (!md || md->isStatic() || md->isVirtual())
    return std::nullopt;
  Block &body = fn.getBody().front();
  Value self = body.getArgument(0);

  // The one call: begin() or end() of a vector reached from `this`.
  cir::CallOp inner;
  for (Operation &op : body) {
    if (cir::isDebugOp(&op))
      continue;
    if (auto c = dyn_cast<cir::CallOp>(op)) {
      if (inner)
        return std::nullopt;
      inner = c;
      continue;
    }
    // Besides the call: the `this` and return slots, loads, member
    // addresses and the return.
    if (!isa<cir::AllocaOp, cir::LoadOp, cir::StoreOp, cir::GetMemberOp,
             cir::ReturnOp>(op))
      return std::nullopt;
    if (auto st = dyn_cast<cir::StoreOp>(op))
      if (!st.getAddr().getDefiningOp<cir::AllocaOp>())
        return std::nullopt;
  }
  if (!inner)
    return std::nullopt;
  std::optional<ContainerUse> use = classifyUse(inner, symbols);
  if (!use || !use->vector || use->member != want ||
      use->object != inner.getArgOperands()[0] || inner.getNumResults() != 1)
    return std::nullopt;

  // Its object: `this`, possibly through the `this` slot, then members.
  llvm::SmallVector<unsigned, 4> path;
  Value obj = use->object;
  while (auto gm = obj.getDefiningOp<cir::GetMemberOp>()) {
    path.push_back(gm.getIndex());
    obj = gm.getAddr();
  }
  std::reverse(path.begin(), path.end());
  if (obj != self) {
    cir::AllocaOp slot = loadedSlot(obj);
    cir::StoreOp st = slot ? onlyStore(slot) : cir::StoreOp();
    if (!st || st.getValue() != self)
      return std::nullopt;
  }

  // It returns that call's result, directly or through the return slot.
  auto ret =
      dyn_cast<cir::ReturnOp>(body.getTerminator()); // debug-ops: a terminator
  if (!ret || ret.getNumOperands() != 1)
    return std::nullopt;
  Value r = ret.getOperand(0);
  if (r != inner.getResult()) {
    cir::AllocaOp slot = loadedSlot(r);
    cir::StoreOp st = slot ? onlyStore(slot) : cir::StoreOp();
    if (!st || st.getValue() != inner.getResult())
      return std::nullopt;
  }
  return path;
}

/// True when `beginCall` and `endCall` are begin() and end() of one
/// std::vector: called on it directly, or through member functions of one
/// object whose bodies only return begin() and end() of the same vector
/// member. Sets the objects the two calls take.
bool rangeEnds(cir::CallOp beginCall, cir::CallOp endCall,
               SymbolTableCollection &symbols, Value &beginObj, Value &endObj) {
  auto bc = classifyUse(beginCall, symbols);
  auto ec = classifyUse(endCall, symbols);
  if (bc && ec && bc->member == ContainerMember::Begin &&
      ec->member == ContainerMember::End && bc->vector && ec->vector) {
    beginObj = bc->object;
    endObj = ec->object;
    return true;
  }
  if (bc || ec)
    return false;
  auto bp = forwardedVectorMember(beginCall, ContainerMember::Begin, symbols);
  auto ep = forwardedVectorMember(endCall, ContainerMember::End, symbols);
  if (!bp || !ep || *bp != *ep)
    return false;
  beginObj = beginCall.getArgOperands()[0];
  endObj = endCall.getArgOperands()[0];
  return beginObj.getType() == endObj.getType();
}

struct RangeLoop {
  cir::ForOp loop;
  cir::AllocaOp beginSlot, endSlot;
  cir::PointerType elemPtrTy;
};

/// Recognizes a range-for over a vector-family container.
std::optional<RangeLoop> matchRangeLoop(cir::ForOp loop,
                                        SymbolTableCollection &symbols) {
  // The condition compares the two iterator slots.
  cir::CallOp cmp;
  for (Operation &op : loop.getCond().front()) {
    if (auto call = dyn_cast<cir::CallOp>(op)) {
      if (cmp)
        return std::nullopt;
      cmp = call;
    }
  }
  if (!cmp || cmp.getArgOperands().size() != 2)
    return std::nullopt;
  clang::OverloadedOperatorKind cmpKind = iteratorOperator(cmp, symbols);
  if (cmpKind != clang::OO_ExclaimEqual && cmpKind != clang::OO_EqualEqual)
    return std::nullopt;
  // The loop runs while the iterators differ: `begin != end`, or
  // `!(begin == end)` (C++20 rewrites `!=` that way), so in the body the
  // current element is before end.
  auto cond = dyn_cast<cir::ConditionOp>(
      loop.getCond().front().getTerminator()); // debug-ops: a terminator
  if (!cond)
    return std::nullopt;
  Value runs = cond.getCondition();
  if (cmpKind == clang::OO_EqualEqual) {
    auto neg = runs.getDefiningOp<cir::UnaryOp>();
    if (!neg || neg.getKind() != cir::UnaryOpKind::Not ||
        neg.getInput() != cmp.getResult())
      return std::nullopt;
  } else if (runs != cmp.getResult()) {
    return std::nullopt;
  }
  auto beginSlot = cmp.getArgOperands()[0].getDefiningOp<cir::AllocaOp>();
  auto endSlot = cmp.getArgOperands()[1].getDefiningOp<cir::AllocaOp>();
  if (!beginSlot || !endSlot || beginSlot == endSlot ||
      beginSlot.getAllocaType() != endSlot.getAllocaType())
    return std::nullopt;
  cir::PointerType elemPtrTy = iteratorElementPtr(beginSlot.getAllocaType());
  if (!elemPtrTy || !isPrefetchableElement(elemPtrTy.getPointee()))
    return std::nullopt;

  // Each slot is set once, before the loop, from begin() or end() of one
  // vector object.
  cir::StoreOp beginStore = onlyStore(beginSlot);
  cir::StoreOp endStore = onlyStore(endSlot);
  if (!beginStore || !endStore || beginStore->getBlock() != loop->getBlock() ||
      endStore->getBlock() != loop->getBlock() ||
      !beginStore->isBeforeInBlock(loop) || !endStore->isBeforeInBlock(loop))
    return std::nullopt;
  auto beginCall = beginStore.getValue().getDefiningOp<cir::CallOp>();
  auto endCall = endStore.getValue().getDefiningOp<cir::CallOp>();
  if (!beginCall || !endCall)
    return std::nullopt;
  Value beginObj, endObj;
  if (!rangeEnds(beginCall, endCall, symbols, beginObj, endObj))
    return std::nullopt;
  if (beginObj != endObj) {
    cir::AllocaOp a = loadedSlot(beginObj), b = loadedSlot(endObj);
    if (!a || a != b || !onlyStore(a))
      return std::nullopt;
  }

  // Only the loop's own calls use the slots: the comparison, and the
  // dereference and increment of the begin slot.
  // Lifetime markers: the start before the loop, the ends after it or on a
  // path that leaves the loop (a return or break in the body).
  auto isLifetimeOutside = [&](Operation *user) {
    if (isa<cir::LifetimeEndOp>(user))
      return true;
    return isa<cir::LifetimeStartOp>(user) && !loop->isAncestor(user);
  };
  for (Operation *user : cir::nonDebugUsers(beginSlot.getResult())) {
    if (user == beginStore || user == cmp || isLifetimeOutside(user))
      continue;
    auto call = dyn_cast<cir::CallOp>(user);
    if (!call || !loop->isProperAncestor(call) ||
        call.getArgOperands().size() != 1)
      return std::nullopt;
    clang::OverloadedOperatorKind k = iteratorOperator(call, symbols);
    if (k != clang::OO_Star && k != clang::OO_Arrow && k != clang::OO_PlusPlus)
      return std::nullopt;
    if (k == clang::OO_PlusPlus &&
        !loop.getStep().isAncestor(call->getParentRegion()))
      return std::nullopt;
  }
  for (Operation *user : cir::nonDebugUsers(endSlot.getResult()))
    if (user != endStore && user != cmp && !isLifetimeOutside(user))
      return std::nullopt;
  return RangeLoop{loop, beginSlot, endSlot, elemPtrTy};
}

/// A prefetch target: the member path from an element to a pointer, read on
/// the element ahead.
struct Target {
  llvm::SmallVector<unsigned, 6> path;
  bool operator==(const Target &o) const { return path == o.path; }
};

/// True when the address `v` of a container member reaches a container call
/// that reads its buffer (begin, end, data or operator[]), directly or through
/// a local slot that holds only it.
bool reachesBufferRead(Value v, SymbolTableCollection &symbols,
                       unsigned depth = 0) {
  if (depth > 2)
    return false;
  for (Operation *user : cir::nonDebugUsers(v)) {
    if (auto call = dyn_cast<cir::CallOp>(user)) {
      auto cc = classifyUse(call, symbols);
      if (cc) {
        if (cc->object == v && (cc->member == ContainerMember::Begin ||
                                cc->member == ContainerMember::End ||
                                cc->member == ContainerMember::Data ||
                                cc->member == ContainerMember::Index))
          return true;
        continue;
      }
      // Another function that takes the member by reference: it likely
      // reads the elements. This choice only decides where a prefetch is
      // worth its cost; the read of the element ahead is valid either way.
      if (llvm::is_contained(call.getArgOperands(), v))
        return true;
      continue;
    }
    if (auto st = dyn_cast<cir::StoreOp>(user)) {
      auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
      if (st.getValue() != v || !slot || onlyStore(slot) != st)
        continue;
      for (Operation *slotUser : cir::nonDebugUsers(slot.getResult()))
        if (auto ld = dyn_cast<cir::LoadOp>(slotUser))
          if (reachesBufferRead(ld.getResult(), symbols, depth + 1))
            return true;
    }
  }
  return false;
}

/// True when the pointer `p` is dereferenced: loaded or stored through, not
/// as a volatile access, used as the base of a member or element address, or
/// passed to a call, which likely reads what it points to. (This only decides
/// where a prefetch is worth its cost.)
bool isDereferenced(Value p) {
  for (Operation *user : cir::nonDebugUsers(p)) {
    if (isa<cir::CallOp>(user))
      return true;
    if (auto ld = dyn_cast<cir::LoadOp>(user))
      if (ld.getAddr() == p && !ld.getIsVolatile())
        return true;
    if (auto st = dyn_cast<cir::StoreOp>(user))
      if (st.getAddr() == p && !st.getIsVolatile())
        return true;
    if (isa<cir::GetMemberOp, cir::PtrStrideOp>(user))
      return true;
  }
  return false;
}

/// The member type of a record at `idx`.
Type memberType(Type recTy, unsigned idx) {
  auto rec = dyn_cast<cir::RecordType>(recTy);
  if (!rec || rec.isIncomplete() || idx >= rec.getMembers().size())
    return {};
  return rec.getMembers()[idx];
}

/// For a call of `std::get<I>` on a `std::pair` (a structured binding of a
/// pair element): the record member index of `first` or `second`.
std::optional<unsigned> pairGetMember(cir::CallOp call, Value addr,
                                      SymbolTableCollection &symbols) {
  if (call.getArgOperands().size() != 1 || call.getArgOperands()[0] != addr ||
      call.getNumResults() != 1 ||
      !isa<cir::PointerType>(call.getResult().getType()))
    return std::nullopt;
  const clang::FunctionDecl *fd = systemCallee(call, symbols);
  if (!fd || !fd->getIdentifier() || fd->getName() != "get" ||
      !cir::stdlib::isInExactTopLevelNamespace(fd, {"std"}))
    return std::nullopt;
  const clang::TemplateArgumentList *targs =
      fd->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1 ||
      (*targs)[0].getKind() != clang::TemplateArgument::Integral)
    return std::nullopt;
  uint64_t which = (*targs)[0].getAsIntegral().getZExtValue();
  if (which > 1 || fd->getNumParams() != 1)
    return std::nullopt;
  clang::QualType param = fd->getParamDecl(0)->getType();
  if (!param->isLValueReferenceType())
    return std::nullopt;
  const auto *rd = param->getPointeeType()->getAsCXXRecordDecl();
  if (!rd || !rd->getIdentifier() || rd->getName() != "pair" ||
      !cir::stdlib::isInExactTopLevelNamespace(rd, {"std"}))
    return std::nullopt;
  // The member of the pair's ClangIR record with the type `get` returns a
  // reference to. Empty bases may or may not have a member, so match by
  // type, and only when exactly one member has it.
  auto rec = dyn_cast<cir::RecordType>(
      cast<cir::PointerType>(addr.getType()).getPointee());
  Type want = cast<cir::PointerType>(call.getResult().getType()).getPointee();
  if (!rec || rec.isIncomplete())
    return std::nullopt;
  std::optional<unsigned> found;
  for (auto [i, m] : llvm::enumerate(rec.getMembers())) {
    if (m != want)
      continue;
    if (found)
      return std::nullopt;
    found = i;
  }
  return found;
}

/// When `call` reads the raw pointer of the smart pointer at `addr`
/// (`operator->`, `operator*` or `get()` of `std::unique_ptr` or
/// `std::shared_ptr`): the member path from the smart pointer to that raw
/// pointer, the one member (to depth 6) with the type the accessor returns.
std::optional<llvm::SmallVector<unsigned, 4>>
smartPointerRead(cir::CallOp call, Value addr, SymbolTableCollection &symbols) {
  if (call.getArgOperands().size() != 1 || call.getArgOperands()[0] != addr ||
      call.getNumResults() != 1)
    return std::nullopt;
  auto resTy = dyn_cast<cir::PointerType>(call.getResult().getType());
  const auto *md =
      llvm::dyn_cast_or_null<clang::CXXMethodDecl>(systemCallee(call, symbols));
  if (!resTy || !md || md->isStatic())
    return std::nullopt;
  bool accessor = md->getOverloadedOperator() == clang::OO_Arrow ||
                  md->getOverloadedOperator() == clang::OO_Star ||
                  (md->getIdentifier() && md->getName() == "get");
  const clang::CXXRecordDecl *rd = md->getParent();
  if (!accessor || !rd->getIdentifier() ||
      (rd->getName() != "unique_ptr" && rd->getName() != "shared_ptr") ||
      !cir::stdlib::isInExactTopLevelNamespace(rd, {"std"}))
    return std::nullopt;
  // Array forms index; only the single-object forms are read here.
  if (const auto *spec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd)) {
    const clang::TemplateArgumentList &args = spec->getTemplateArgs();
    if (args.size() < 1 || args[0].getKind() != clang::TemplateArgument::Type ||
        args[0].getAsType()->isArrayType())
      return std::nullopt;
  } else {
    return std::nullopt;
  }
  Type recTy = cast<cir::PointerType>(addr.getType()).getPointee();
  std::optional<llvm::SmallVector<unsigned, 4>> found;
  unsigned matches = 0;
  llvm::SmallVector<unsigned, 4> path;
  std::function<void(Type)> walk = [&](Type ty) {
    auto rec = dyn_cast<cir::RecordType>(ty);
    if (!rec || rec.isIncomplete() || path.size() >= 6)
      return;
    for (auto [i, m] : llvm::enumerate(rec.getMembers())) {
      path.push_back(i);
      if (m == resTy) {
        ++matches;
        found = path;
      } else {
        walk(m);
      }
      path.pop_back();
    }
  };
  walk(recTy);
  if (matches != 1)
    return std::nullopt;
  return found;
}

/// The `this` value of the member function `fn` as its body uses it: the
/// first argument, or loads of the local that holds only it.
llvm::SmallVector<Value> thisValues(cir::FuncOp fn) {
  llvm::SmallVector<Value> vals;
  if (fn.isDeclaration() ||
      fn.getBody().empty() || // debug-ops: counts blocks, not ops
      fn.getBody().front().getNumArguments() < 1)
    return vals;
  Value self = fn.getBody().front().getArgument(0);
  vals.push_back(self);
  for (Operation *u : cir::nonDebugUsers(self)) {
    auto st = dyn_cast<cir::StoreOp>(u);
    if (!st || st.getValue() != self)
      continue;
    auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot || onlyStore(slot) != st)
      continue;
    for (Operation *su : cir::nonDebugUsers(slot.getResult()))
      if (auto ld = dyn_cast<cir::LoadOp>(su))
        vals.push_back(ld.getResult());
  }
  return vals;
}

/// The member function that `call` calls on the object at `addr`, when it
/// is defined here and takes that object's type as `this`.
cir::FuncOp memberCallee(cir::CallOp call, Value addr,
                         SymbolTableCollection &symbols) {
  if (call.isIndirect() || !call.getCalleeAttr() ||
      call.getArgOperands().empty() || call.getArgOperands()[0] != addr)
    return {};
  auto fn =
      symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, call.getCalleeAttr());
  if (!fn || fn.isDeclaration() ||
      !llvm::isa_and_nonnull<clang::CXXMethodDecl>(
          cir::stdlib::getFunctionDecl(fn)) ||
      fn.getFunctionType().getNumInputs() < 1 ||
      fn.getFunctionType().getInput(0) != addr.getType())
    return {};
  return fn;
}

/// When `call` calls an accessor that only returns the address of member
/// `idx` of `*this` (`const T &items() const { return items_; }`): `idx`.
std::optional<unsigned> memberAccessor(cir::CallOp call, Value addr,
                                       SymbolTableCollection &symbols) {
  cir::FuncOp fn = memberCallee(call, addr, symbols);
  if (!fn || call.getNumResults() != 1 || !fn.getBody().hasOneBlock() ||
      fn.getFunctionType().getNumInputs() != 1)
    return std::nullopt;
  Block &body = fn.getBody().front();
  for (Operation &op : body) {
    if (cir::isDebugOp(&op))
      continue;
    if (!isa<cir::AllocaOp, cir::LoadOp, cir::StoreOp, cir::GetMemberOp,
             cir::ReturnOp>(op))
      return std::nullopt;
    if (auto st = dyn_cast<cir::StoreOp>(op))
      if (!st.getAddr().getDefiningOp<cir::AllocaOp>())
        return std::nullopt;
  }
  auto ret =
      dyn_cast<cir::ReturnOp>(body.getTerminator()); // debug-ops: a terminator
  if (!ret || ret.getNumOperands() != 1)
    return std::nullopt;
  Value r = ret.getOperand(0);
  if (cir::AllocaOp slot = loadedSlot(r)) {
    cir::StoreOp st = onlyStore(slot);
    if (!st)
      return std::nullopt;
    r = st.getValue();
  }
  auto gm = r.getDefiningOp<cir::GetMemberOp>();
  if (!gm || !llvm::is_contained(thisValues(fn), gm.getAddr()) ||
      gm.getResult().getType() != call.getResult().getType())
    return std::nullopt;
  return gm.getIndex();
}

/// The pointer members of `*this` that the member function `fn` loads and
/// dereferences, directly or through member functions it calls on `this`
/// (to depth 3), such as `adData_` in
/// `T *get() const { return adData_->find(); }`.
void readPointersOf(cir::FuncOp fn, unsigned depth,
                    SymbolTableCollection &symbols,
                    llvm::SmallPtrSetImpl<Operation *> &seen,
                    llvm::SmallVectorImpl<unsigned> &idxs) {
  if (!seen.insert(fn.getOperation()).second)
    return;
  for (Value self : thisValues(fn))
    for (Operation *u : cir::nonDebugUsers(self)) {
      if (auto inner = dyn_cast<cir::CallOp>(u)) {
        if (depth < 3)
          if (cir::FuncOp callee = memberCallee(inner, self, symbols))
            readPointersOf(callee, depth + 1, symbols, seen, idxs);
        continue;
      }
      auto gm = dyn_cast<cir::GetMemberOp>(u);
      if (!gm || gm.getAddr() != self)
        continue;
      Type mt = memberType(cast<cir::PointerType>(self.getType()).getPointee(),
                           gm.getIndex());
      if (!mt || !isa<cir::PointerType>(mt))
        continue;
      for (Operation *gu : cir::nonDebugUsers(gm.getResult()))
        if (auto ld = dyn_cast<cir::LoadOp>(gu))
          if (ld.getAddr() == gm.getResult() && !ld.getIsVolatile() &&
              isDereferenced(ld.getResult()) &&
              !llvm::is_contained(idxs, gm.getIndex()))
            idxs.push_back(gm.getIndex());
    }
}

/// The pointer members of `*this` that the member function `call` calls on
/// `addr` reads through.
llvm::SmallVector<unsigned> calleeReadPointers(cir::CallOp call, Value addr,
                                               SymbolTableCollection &symbols) {
  llvm::SmallVector<unsigned> idxs;
  cir::FuncOp fn = memberCallee(call, addr, symbols);
  if (!fn)
    return idxs;
  llvm::SmallPtrSet<Operation *, 8> seen;
  readPointersOf(fn, 1, symbols, seen, idxs);
  return idxs;
}

/// The prefetch targets in the body of `rl`: from each address of the
/// current element's members (through up to three `get_member`s), the
/// buffer pointer of a vector or string member whose buffer the body reads,
/// or a pointer member the body dereferences.
/// `elem`, and the loads in `loop` of a local that holds only it (a
/// reference variable bound to the element).
void addElementAddresses(Value elem, cir::ForOp loop,
                         llvm::SmallVectorImpl<Value> &elems) {
  elems.push_back(elem);
  for (Operation *u : cir::nonDebugUsers(elem)) {
    auto st = dyn_cast<cir::StoreOp>(u);
    if (!st || st.getValue() != elem)
      continue;
    auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot || onlyStore(slot) != st)
      continue;
    for (Operation *su : cir::nonDebugUsers(slot.getResult()))
      if (auto ld = dyn_cast<cir::LoadOp>(su))
        if (loop->isProperAncestor(ld))
          elems.push_back(ld.getResult());
  }
}

/// The prefetch targets reachable from the addresses `elems` of the current
/// element, of type `elemPtrTy`, in `loop`.
llvm::SmallVector<Target> findTargetsFrom(llvm::ArrayRef<Value> elems,
                                          cir::PointerType elemPtrTy,
                                          cir::ForOp loop, ModuleOp mod,
                                          SymbolTableCollection &symbols) {

  llvm::SmallVector<Target> targets;
  auto add = [&](Target t) {
    if (targets.size() < kMaxPerLoop && !llvm::is_contained(targets, t))
      targets.push_back(std::move(t));
  };
  std::function<void(Value, Type, llvm::SmallVector<unsigned, 6> &)> visit =
      [&](Value addr, Type ty, llvm::SmallVector<unsigned, 6> &path) {
        for (Operation *user : cir::nonDebugUsers(addr)) {
          if (!loop->isProperAncestor(user))
            continue;
          // The member's address: a get_member, or std::get<I> of a pair.
          Value memberAddr;
          unsigned idx;
          if (auto gm = dyn_cast<cir::GetMemberOp>(user)) {
            if (gm.getAddr() != addr)
              continue;
            memberAddr = gm.getResult();
            idx = gm.getIndex();
          } else if (auto call = dyn_cast<cir::CallOp>(user)) {
            // A smart pointer whose object the body reads: prefetch that
            // object through the raw pointer member.
            if (clSmartPointers) {
              if (auto raw = smartPointerRead(call, addr, symbols)) {
                if (isDereferenced(call.getResult())) {
                  Target t{path};
                  t.path.append(raw->begin(), raw->end());
                  add(std::move(t));
                }
                continue;
              }
            }
            std::optional<unsigned> m = pairGetMember(call, addr, symbols);
            if (!m && clAccessors)
              m = memberAccessor(call, addr, symbols);
            if (!m) {
              // A member function that reads through pointer members of
              // the object: prefetch what they point to.
              if (clAccessors && isa<cir::RecordType>(ty))
                for (unsigned i : calleeReadPointers(call, addr, symbols)) {
                  Target t{path};
                  t.path.push_back(i);
                  add(std::move(t));
                }
              continue;
            }
            memberAddr = call.getResult();
            idx = *m;
          } else if (auto ld = dyn_cast<cir::LoadOp>(user)) {
            // The element itself is a pointer that the body dereferences,
            // directly or through a local that holds only it (the loop
            // variable of `for (T *p : v)`).
            if (!clSmartPointers || !path.empty() || ld.getAddr() != addr ||
                ld.getIsVolatile() || !isa<cir::PointerType>(ty))
              continue;
            bool read = isDereferenced(ld.getResult());
            for (Operation *u : cir::nonDebugUsers(ld.getResult())) {
              auto st = dyn_cast<cir::StoreOp>(u);
              if (read || !st || st.getValue() != ld.getResult())
                continue;
              auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
              if (!slot || onlyStore(slot) != st)
                continue;
              for (Operation *su : cir::nonDebugUsers(slot.getResult()))
                if (auto sl = dyn_cast<cir::LoadOp>(su))
                  if (loop->isProperAncestor(sl) && !sl.getIsVolatile() &&
                      isDereferenced(sl.getResult()))
                    read = true;
            }
            if (read)
              add(Target{path});
            continue;
          } else {
            continue;
          }
          Type fieldTy = memberType(ty, idx);
          if (!fieldTy)
            continue;
          if (cast<cir::PointerType>(memberAddr.getType()).getPointee() !=
              fieldTy)
            continue;
          path.push_back(idx);
          if (auto ptrTy = dyn_cast<cir::PointerType>(fieldTy)) {
            for (Operation *gu : cir::nonDebugUsers(memberAddr))
              if (auto ld = dyn_cast<cir::LoadOp>(gu))
                if (ld.getAddr() == memberAddr && !ld.getIsVolatile() &&
                    isDereferenced(ld.getResult()))
                  add(Target{path});
          } else if (auto family = getContainerFamily(fieldTy, mod)) {
            llvm::SmallVector<unsigned, 4> begin;
            if (isVectorFamily(*family))
              begin = getVectorBeginPath(fieldTy, mod);
            else if (*family == ContainerFamily::BasicString)
              begin = getBasicStringBeginPath(fieldTy, mod);
            if (!begin.empty() && reachesBufferRead(memberAddr, symbols)) {
              Target t{path};
              t.path.append(begin.begin(), begin.end());
              add(std::move(t));
            }
          } else if (isa<cir::RecordType>(fieldTy) && path.size() < 3) {
            visit(memberAddr, fieldTy, path);
          }
          path.pop_back();
        }
      };
  for (Value e : elems) {
    llvm::SmallVector<unsigned, 6> path;
    visit(e, elemPtrTy.getPointee(), path);
  }
  return targets;
}

/// The prefetch targets in the body of the range-for `rl`: from the results
/// of the begin slot's dereference calls and the range-for's reference
/// variable.
llvm::SmallVector<Target> findTargets(RangeLoop rl, ModuleOp mod,
                                      SymbolTableCollection &symbols) {
  llvm::SmallVector<Value> elems;
  for (Operation *user : cir::nonDebugUsers(rl.beginSlot.getResult())) {
    auto call = dyn_cast<cir::CallOp>(user);
    if (call && call.getNumResults() == 1 &&
        call.getResult().getType() == rl.elemPtrTy)
      addElementAddresses(call.getResult(), rl.loop, elems);
  }
  return findTargetsFrom(elems, rl.elemPtrTy, rl.loop, mod, symbols);
}

/// True when the body is long enough that the out-of-order core does not
/// reach the next element's miss by itself: it has a nested loop, a call to
/// a function outside the system headers (or an indirect call), or many
/// operations.
bool hasLongBody(cir::ForOp loop, SymbolTableCollection &symbols) {
  unsigned ops = 0;
  bool long_ = false;
  loop.getBody().walk([&](Operation *op) {
    if (cir::isDebugOp(op))
      return;
    ++ops;
    if (isa<cir::ForOp, cir::WhileOp, cir::DoWhileOp>(op))
      long_ = true;
    if (auto call = dyn_cast<cir::CallOp>(op))
      if (!systemCallee(call, symbols))
        long_ = true;
  });
  return long_ || ops >= clMinBody;
}

/// The name of member `idx` of `rec`, from its AST when present.
std::string memberName(cir::RecordType rec, unsigned idx) {
  if (auto ast = rec.getAst())
    if (const clang::RecordDecl *rd = ast.getRawDecl()) {
      unsigned k = 0;
      if (const auto *crd = llvm::dyn_cast<clang::CXXRecordDecl>(rd))
        k = crd->getNumBases();
      if (idx >= k) {
        unsigned i = k;
        for (const clang::FieldDecl *fd : rd->fields()) {
          if (i == idx && fd->getIdentifier())
            return fd->getName().str();
          ++i;
        }
      }
    }
  return "member" + std::to_string(idx);
}

/// Reads each target's member path from the element at `ahead` and
/// prefetches what it points to.
void emitTargetPrefetches(cir::CIRBaseBuilderTy &b, Location loc, Value ahead,
                          cir::PointerType elemPtrTy,
                          llvm::ArrayRef<Target> targets) {
  auto voidPtrTy = cir::PointerType::get(cir::VoidType::get(b.getContext()));
  for (const Target &t : targets) {
    Value addr = ahead;
    Type ty = elemPtrTy.getPointee();
    for (unsigned idx : t.path) {
      auto rec = cast<cir::RecordType>(ty);
      Type fieldTy = rec.getMembers()[idx];
      addr = b.createGetMember(loc, cir::PointerType::get(fieldTy), addr,
                               memberName(rec, idx), idx);
      ty = fieldTy;
    }
    // Alignment 1: the element may be in a packed record. On the targets
    // that matter the load is the same instruction.
    Value p = b.createAlignedLoad(loc, addr, /*alignment=*/1);
    cir::PrefetchOp::create(b, loc, b.createBitcast(p, voidPtrTy),
                            /*locality=*/3, /*isWrite=*/false);
  }
}

/// Emits, at the start of the loop body, the reads of the element ahead and
/// the prefetches.
void emitPrefetches(RangeLoop rl, llvm::ArrayRef<Target> targets) {
  MLIRContext *ctx = rl.loop.getContext();
  Location loc = rl.loop.getLoc();
  cir::CIRBaseBuilderTy b(*ctx);
  b.setInsertionPointToStart(&rl.loop.getBody().front());

  auto iterPtr = [&](cir::AllocaOp slot) -> Value {
    auto rec = cast<cir::RecordType>(slot.getAllocaType());
    Value field = b.createGetMember(loc, cir::PointerType::get(rl.elemPtrTy),
                                    slot.getResult(), memberName(rec, 0), 0);
    return b.createLoad(loc, field);
  };
  // ahead = cur < cur + D < end ? cur + D : end - 1. `cur + D` may point
  // past end, or wrap around the address space, so it is formed without
  // `inbounds` and only compared: it is chosen only when it lies between cur
  // and end. `end - 1` is in the range because the body runs only while
  // cur < end.
  Value cur = iterPtr(rl.beginSlot);
  Value end = iterPtr(rl.endSlot);
  Value cand = b.createPtrStride(loc, cur, b.getSignedInt(loc, clDistance, 64),
                                 cir::GEPNoWrapFlags::none);
  Value last = b.createPtrStride(loc, end, b.getSignedInt(loc, -1, 64));
  Value beforeEnd = b.createSelect(
      loc, b.createCompare(loc, cir::CmpOpKind::lt, cand, end), cand, last);
  Value ahead =
      b.createSelect(loc, b.createCompare(loc, cir::CmpOpKind::gt, cand, cur),
                     beforeEnd, last);
  emitTargetPrefetches(b, loc, ahead, rl.elemPtrTy, targets);
}

/// The integer local that the step of `loop` increases by one, when there
/// is exactly one.
cir::AllocaOp steppedSlot(cir::ForOp loop) {
  cir::AllocaOp found;
  for (Operation &op : loop.getStep().front()) {
    auto st = dyn_cast<cir::StoreOp>(op);
    if (!st)
      continue;
    auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot || !isa<cir::IntType>(slot.getAllocaType()))
      continue;
    auto loadsSlot = [&](Value v) {
      auto ld = v.getDefiningOp<cir::LoadOp>();
      return ld && ld.getAddr() == slot.getResult();
    };
    bool inc = false;
    if (auto un = st.getValue().getDefiningOp<cir::UnaryOp>()) {
      inc = un.getKind() == cir::UnaryOpKind::Inc && loadsSlot(un.getInput());
    } else if (auto bin = st.getValue().getDefiningOp<cir::BinOp>()) {
      auto c = bin.getRhs().getDefiningOp<cir::ConstantOp>();
      auto ci = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
      inc = bin.getKind() == cir::BinOpKind::Add && ci && ci.getSInt() == 1 &&
            loadsSlot(bin.getLhs());
    }
    if (!inc)
      continue;
    if (found)
      return {};
    found = slot;
  }
  return found;
}

/// An element access `v[i]` in the body of a loop whose step increases `i`
/// by one, on a vector `v` that is the same object in every iteration.
struct IndexAccess {
  cir::CallOp call;
  /// Every access `v[i]` in the body on the same vector local with the same
  /// index local; their element addresses all name element `i`.
  llvm::SmallVector<cir::CallOp, 4> sameElement;
  cir::PointerType elemPtrTy;
  llvm::SmallVector<unsigned, 4> beginPath, endPath;
};

/// True when `v`, used in `loop`, has the same value in every iteration: it
/// is defined outside the loop, or loaded from a local whose one store is
/// outside the loop.
bool isLoopInvariantObject(Value v, cir::ForOp loop) {
  Operation *def = v.getDefiningOp();
  if (!def)
    return !loop->isAncestor(v.getParentBlock()->getParentOp());
  if (!loop->isAncestor(def))
    return true;
  cir::AllocaOp slot = loadedSlot(v);
  if (!slot || loop->isAncestor(slot))
    return false;
  cir::StoreOp st = onlyStore(slot);
  return st && !loop->isAncestor(st);
}

/// The member path of the end pointer of a vector record, the member after
/// the begin pointer at the end of `beginPath`, with the same type.
llvm::SmallVector<unsigned, 4>
vectorEndPath(Type vecTy, llvm::ArrayRef<unsigned> beginPath) {
  if (beginPath.empty())
    return {};
  Type ty = vecTy;
  for (unsigned idx : beginPath.drop_back()) {
    ty = memberType(ty, idx);
    if (!ty)
      return {};
  }
  Type beginTy = memberType(ty, beginPath.back());
  Type endTy = memberType(ty, beginPath.back() + 1);
  if (!beginTy || beginTy != endTy || !isa<cir::PointerType>(beginTy))
    return {};
  llvm::SmallVector<unsigned, 4> end(beginPath.begin(), beginPath.end());
  end.back() += 1;
  return end;
}

/// The first element access `v[i]` (in walk order, outside nested loops) of
/// the loop `loop` whose step increases the local `iv` by one, with the
/// later accesses to the same element.
std::optional<IndexAccess> findIndexAccess(cir::ForOp loop, cir::AllocaOp iv,
                                           ModuleOp mod,
                                           SymbolTableCollection &symbols) {
  std::optional<IndexAccess> found;
  loop.getBody().walk<WalkOrder::PreOrder>([&](Operation *op) -> WalkResult {
    if (isa<cir::ForOp, cir::WhileOp, cir::DoWhileOp>(op))
      return WalkResult::skip();
    auto call = dyn_cast<cir::CallOp>(op);
    if (!call || call.getArgOperands().size() != 2 || call.getNumResults() != 1)
      return WalkResult::advance();
    std::optional<ContainerUse> use = classifyUse(call, symbols);
    if (!use || !use->vector || use->member != ContainerMember::Index ||
        use->object != call.getArgOperands()[0])
      return WalkResult::advance();
    Value index = call.getArgOperands()[1];
    while (auto c = index.getDefiningOp<cir::CastOp>()) {
      if (c.getKind() != cir::CastKind::integral)
        break;
      index = c.getSrc();
    }
    auto ld = index.getDefiningOp<cir::LoadOp>();
    if (!ld || ld.getAddr() != iv.getResult())
      return WalkResult::advance();
    auto elemPtrTy = dyn_cast<cir::PointerType>(call.getResult().getType());
    if (!elemPtrTy || !isPrefetchableElement(elemPtrTy.getPointee()) ||
        !isa<cir::IntType>(call.getArgOperands()[1].getType()) ||
        !isLoopInvariantObject(use->object, loop))
      return WalkResult::advance();
    // The vector's identity: the local it is loaded from, or the value.
    auto objectKey = [](Value v) -> const void * {
      if (cir::AllocaOp slot = loadedSlot(v))
        return slot.getOperation();
      return v.getAsOpaquePointer();
    };
    if (found) {
      if (objectKey(use->object) ==
              objectKey(found->call.getArgOperands()[0]) &&
          elemPtrTy == found->elemPtrTy)
        found->sameElement.push_back(call);
      return WalkResult::advance();
    }
    Type vecTy = cast<cir::PointerType>(use->object.getType()).getPointee();
    IndexAccess acc;
    acc.call = call;
    acc.elemPtrTy = elemPtrTy;
    acc.beginPath = getVectorBeginPath(vecTy, mod);
    acc.endPath = vectorEndPath(vecTy, acc.beginPath);
    if (acc.endPath.empty())
      return WalkResult::advance();
    found = std::move(acc);
    return WalkResult::advance();
  });
  return found;
}

/// Right after the access `v[i]`, where the vector is alive and `i` is in
/// range: if `i + D` is below the vector's size, read the targets of element
/// `i + D` and prefetch them.
void emitIndexPrefetches(const IndexAccess &acc,
                         llvm::ArrayRef<Target> targets) {
  cir::CallOp call = acc.call;
  MLIRContext *ctx = call.getContext();
  Location loc = call.getLoc();
  cir::CIRBaseBuilderTy b(*ctx);
  b.setInsertionPointAfter(call);
  Value obj = call.getArgOperands()[0];
  auto loadPath = [&](llvm::ArrayRef<unsigned> path) -> Value {
    Value addr = obj;
    Type ty = cast<cir::PointerType>(obj.getType()).getPointee();
    for (unsigned idx : path) {
      auto rec = cast<cir::RecordType>(ty);
      Type fieldTy = rec.getMembers()[idx];
      addr = b.createGetMember(loc, cir::PointerType::get(fieldTy), addr,
                               memberName(rec, idx), idx);
      ty = fieldTy;
    }
    return b.createAlignedLoad(loc, addr, /*alignment=*/1);
  };
  Value data = loadPath(acc.beginPath);
  Value end = loadPath(acc.endPath);
  auto s64 = cir::IntType::get(ctx, 64, /*isSigned=*/true);
  auto u64 = cir::IntType::get(ctx, 64, /*isSigned=*/false);
  Value size =
      b.createCast(loc, cir::CastKind::integral,
                   cir::PtrDiffOp::create(b, loc, s64, end, data), u64);
  Value index =
      b.createCast(loc, cir::CastKind::integral, call.getArgOperands()[1], u64);
  Value ahead = b.createAdd(loc, index, b.getUnsignedInt(loc, clDistance, 64));
  Value inRange = b.createCompare(loc, cir::CmpOpKind::lt, ahead, size);
  cir::IfOp::create(b, loc, inRange, /*withElseRegion=*/false,
                    [&](OpBuilder &, Location l) {
                      Value elem = b.createPtrStride(l, data, ahead);
                      emitTargetPrefetches(b, l, elem, acc.elemPtrTy, targets);
                      b.createYield(l);
                    });
}

/// True when ThreadSanitizer or MemorySanitizer instruments the module. They
/// would report the early reads as races or uses of uninitialized memory,
/// although the program has neither, so the pass leaves such builds alone.
bool sanitizerSeesEarlyReads(ModuleOp mod) {
  bool seen = false;
  mod.walk([&](cir::FuncOp fn) -> WalkResult {
    const clang::FunctionDecl *fd = cir::stdlib::getFunctionDecl(fn);
    if (!fd)
      return WalkResult::advance();
    seen = fd->getASTContext().getLangOpts().Sanitize.hasOneOf(
        clang::SanitizerKind::Thread | clang::SanitizerKind::Memory |
        clang::SanitizerKind::KernelMemory);
    return WalkResult::interrupt();
  });
  return seen;
}

struct RangePrefetchPass : public impl::RangePrefetchBase<RangePrefetchPass> {
  RangePrefetchPass() = default;

  void runOnOperation() override {
    ModuleOp mod = getOperation();
    SymbolTableCollection symbols;
    if (clDistance == 0 || sanitizerSeesEarlyReads(mod))
      return;
    mod.walk([&](cir::ForOp loop) {
      if (!hasLongBody(loop, symbols))
        return;
      if (std::optional<RangeLoop> rl = matchRangeLoop(loop, symbols)) {
        llvm::SmallVector<Target> targets = findTargets(*rl, mod, symbols);
        if (targets.empty())
          return;
        emitPrefetches(*rl, targets);
        ++numLoopsChanged;
        numPrefetches += targets.size();
        return;
      }
      if (!clIndexLoops)
        return;
      cir::AllocaOp iv = steppedSlot(loop);
      if (!iv)
        return;
      std::optional<IndexAccess> acc = findIndexAccess(loop, iv, mod, symbols);
      if (!acc)
        return;
      llvm::SmallVector<Value> elems;
      addElementAddresses(acc->call.getResult(), loop, elems);
      for (cir::CallOp other : acc->sameElement)
        addElementAddresses(other.getResult(), loop, elems);
      llvm::SmallVector<Target> targets =
          findTargetsFrom(elems, acc->elemPtrTy, loop, mod, symbols);
      if (targets.empty())
        return;
      emitIndexPrefetches(*acc, targets);
      ++numLoopsChanged;
      numPrefetches += targets.size();
    });
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createRangePrefetchPass() {
  return std::make_unique<RangePrefetchPass>();
}
