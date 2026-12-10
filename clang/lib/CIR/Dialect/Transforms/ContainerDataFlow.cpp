//===- ContainerDataFlow.cpp - Transfer functions for container facts ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ContainerDataFlow.h"
#include "StdLibraryModel.h"

#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"

using namespace mlir;
using namespace mlir::dataflow;

namespace cir::stdlib {

/// Does the call take over a buffer, by taking another object of its own
/// class as an rvalue, as a move with an allocator does? An unknown callee
/// may.
static bool takesOverBuffer(const StdCallInfo &info) {
  const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(info.callee));
  if (!md)
    return true;
  const clang::CXXRecordDecl *self = md->getParent()->getCanonicalDecl();
  for (const clang::ParmVarDecl *p : md->parameters()) {
    if (!p->getType()->isRValueReferenceType())
      continue;
    const auto *rd = p->getType().getNonReferenceType()->getAsCXXRecordDecl();
    if (rd && rd->getCanonicalDecl() == self)
      return true;
  }
  return false;
}

/// Does the call hand back a position in the buffer, as the iterators of
/// insert(const_iterator, ...) and erase(const_iterator) are? A member that
/// returns its object by reference, a number, or nothing does not.
static bool returnsPosition(const StdCallInfo &info) {
  if (info.call->getNumResults() == 0)
    return false;
  mlir::Type t = info.call->getResult(0).getType();
  if (mlir::isa<cir::IntType, cir::BoolType>(t))
    return false;
  auto ptr = mlir::dyn_cast<cir::PointerType>(t);
  auto self = mlir::dyn_cast<cir::PointerType>(info.object.getType());
  return !ptr || !self || ptr.getPointee() != self.getPointee();
}

static std::optional<char> resolveConstantChar(mlir::Value v) {
  auto n = resolveConstantInt(v);
  if (!n || *n > 255)
    return std::nullopt;
  return char(*n);
}

//===----------------------------------------------------------------------===//
// Structure helpers
//===----------------------------------------------------------------------===//

/// The local alloca an address points into (through casts, member and
/// base-class projections), or null.
cir::AllocaOp traceAddrToAlloca(mlir::Value addr) {
  while (addr) {
    if (auto alloca = addr.getDefiningOp<cir::AllocaOp>())
      return alloca;
    mlir::Operation *def = addr.getDefiningOp();
    if (!def)
      return nullptr;
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() != cir::CastKind::bitcast &&
          cast.getKind() != cir::CastKind::array_to_ptrdecay)
        return nullptr;
      addr = cast.getSrc();
    } else if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
      addr = member.getAddr();
    } else if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
      addr = base.getDerivedAddr();
    } else {
      return nullptr;
    }
  }
  return nullptr;
}

//===----------------------------------------------------------------------===//
// The dataflow analysis
//===----------------------------------------------------------------------===//

FactMap
ContainerStateDataFlow::copyFacts(const ContainerLattice &before) const {
  FactMap m;
  for (auto &[object, f] : before.all())
    m[object] = f;
  return m;
}

void ContainerStateDataFlow::havocEscaped(FactMap &facts) const {
  for (auto &[object, f] : facts)
    if (f.escaped)
      f = ContainerFacts::unknown(/*escaped=*/true);
}

void ContainerStateDataFlow::escape(FactMap &facts, mlir::Value object) const {
  facts[object] = ContainerFacts::unknown(/*escaped=*/true);
}

void ContainerStateDataFlow::setToEntryState(ContainerLattice *lattice) {
  FactMap facts;
  auto *point = mlir::dyn_cast_if_present<ProgramPoint *>(lattice->getAnchor());
  if (point && point->isBlockStart() && point->getBlock()->isEntryBlock() &&
      point->getBlock()->getParentOp() == ctx.fn.getOperation()) {
    // Function entry: no local exists yet, so none has escaped.
    for (auto &[object, info] : ctx.tracked)
      facts[object] =
          ContainerFacts::unknown(/*escaped=*/false, /*bufferExposed=*/false);
  }
  propagateIfChanged(lattice, lattice->setReachableWith(facts));
}

bool ContainerStateDataFlow::callMayWriteMemory(cir::CallOp call) const {
  if (call.isIndirect())
    return true;
  auto callee = ctx.symbols->lookupNearestSymbolFrom<cir::FuncOp>(
      call, call.getCalleeAttr());
  if (!callee)
    return true;
  if (isKnownReadOnlyLibcDecl(callee, ctx.fn))
    return false;
  return !isWriteFreeThroughSyntheticTry(callee, *ctx.symbols,
                                         ctx.writeFreeCache);
}

/// Does the callee declare the parameter behind operand `operand` as a const
/// reference?
static bool isConstRefParam(cir::FuncOp callee, unsigned operand) {
  const clang::FunctionDecl *fd = getFunctionDecl(callee);
  if (!fd)
    return false;
  unsigned param = operand;
  if (const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd)) {
    if (!md->isStatic()) {
      if (operand == 0)
        return md->isConst();
      param = operand - 1;
    }
  }
  if (param >= fd->getNumParams())
    return false;
  clang::QualType t = fd->getParamDecl(param)->getType();
  const auto *ref = t->getAs<clang::LValueReferenceType>();
  return ref && ref->getPointeeType().isConstQualified();
}

void ContainerStateDataFlow::applyUnknownCall(cir::CallOp call,
                                              FactMap &facts) const {
  cir::FuncOp callee = call.isIndirect()
                           ? cir::FuncOp()
                           : ctx.symbols->lookupNearestSymbolFrom<cir::FuncOp>(
                                 call, call.getCalleeAttr());
  bool writes = callMayWriteMemory(call);
  if (writes)
    havocEscaped(facts);
  for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
    if (!ctx.isTracked(operand))
      continue;
    if (ctx.options.trustConstRef && callee && isConstRefParam(callee, i))
      continue;
    // A callee whose body neither writes the object nor keeps a pointer into
    // it leaves the facts and the escape bit alone.
    if (callee &&
        isReadOnlyNoCaptureOperand(callee, i, *ctx.symbols, ctx.writeFreeCache,
                                   ctx.paramCache))
      continue;
    escape(facts, ctx.canon(operand));
  }
  if (call.isIndirect() && ctx.isTracked(call.getIndirectCall()))
    escape(facts, ctx.canon(call.getIndirectCall()));
}

void ContainerStateDataFlow::applyStdCall(const StdCallInfo &info,
                                          FactMap &facts) const {
  mlir::Value obj = info.object;
  const StdRecordInfo &rec = ctx.tracked.find(obj)->second;
  bool isString = getKind(rec.family) == StdKind::String;
  // The representation is tracked only under the rule this code implements
  // (strings and inline-buffered sequences such as folly::small_vector).
  const LibraryModel *model = getModel(rec.family);
  uint64_t sso = model && model->tierRule(rec.family) == TierRule::SizeThreshold
                     ? rec.shortCapacity
                     : 0;
  // Inline-buffered sequences (e.g. folly::small_vector<T, MaxInline>) always
  // maintain capacity() >= MaxInline across every valid state.
  uint64_t seqInlineCap = !isString && getKind(rec.family) == StdKind::Sequence
                              ? rec.shortCapacity
                              : 0;
  ContainerFacts before = facts.lookup(obj);
  if (!facts.count(obj))
    before = ContainerFacts::unknown(true);
  ContainerFacts f = before;
  cir::CallOp theCall = info.call;
  mlir::Operation *callOp = theCall.getOperation();
  auto args = theCall.getArgOperands();

  // A fresh object of known size: its representation follows the
  // SizeThreshold rule (short/inline iff size <= sso).
  auto repForSize = [&](SizeInterval s) {
    if (!sso)
      return StringRep::Unknown;
    if (s.hi <= sso)
      return StringRep::Short;
    if (s.lo > sso)
      return StringRep::Long;
    return StringRep::Unknown;
  };
  // Growing an existing object: long stays long; short stays short while the
  // new size fits; otherwise it becomes long.
  auto repAfterGrow = [&](StringRep old, SizeInterval s) {
    if (!sso)
      return StringRep::Unknown;
    if (old == StringRep::Long)
      return StringRep::Long;
    if (s.lo > sso)
      return StringRep::Long;
    if (old == StringRep::Short && s.hi <= sso)
      return StringRep::Short;
    return StringRep::Unknown;
  };
  auto otherFacts = [&]() -> std::optional<ContainerFacts> {
    if (info.otherObject && ctx.tracked.count(info.otherObject))
      return facts.count(info.otherObject) ? facts[info.otherObject]
                                           : ContainerFacts::unknown(true);
    return std::nullopt;
  };
  auto freshUnknown = [&]() {
    return ContainerFacts::unknown(before.escaped, before.bufferExposed);
  };

  // Calls that are not verified observers may run code that writes other
  // escaped objects (element constructors, a replaced operator new).
  bool observer = isVerifiedObserver(info, *ctx.symbols, ctx.writeFreeCache);

  switch (info.member) {
  case StdMember::CtorDefault:
    f = freshUnknown();
    f.size = SizeInterval::exact(0);
    if (isString)
      f.contents = std::string();
    if (sso) {
      f.rep = StringRep::Short;
      f.capacityLowerBound = sso;
    }
    break;
  case StdMember::CtorCopy:
  case StdMember::CtorMove: {
    f = freshUnknown();
    std::optional<ContainerFacts> o = otherFacts();
    if (o) {
      f.size = o->size;
      f.contents = o->contents;
      if (sso) {
        // A copy is short when the source is short or its size fits.
        f.rep =
            o->rep == StringRep::Short ? StringRep::Short : repForSize(o->size);
        if (info.member == StdMember::CtorMove)
          f.rep = o->rep;
        if (f.rep == StringRep::Short)
          f.capacityLowerBound = sso;
        else if (!isString)
          f.capacityLowerBound = info.member == StdMember::CtorMove
                                     ? o->capacityLowerBound
                                     : o->size.lo;
      } else if (!isString) {
        f.capacityLowerBound = info.member == StdMember::CtorMove
                                   ? o->capacityLowerBound
                                   : o->size.lo;
      }
      if (info.member == StdMember::CtorMove)
        facts[info.otherObject] =
            ContainerFacts::unknown(o->escaped, o->bufferExposed);
    }
    // A move hands over the source's heap buffer and every pointer handed
    // out into it; a source that is not tracked may have handed out any.
    if (info.member == StdMember::CtorMove)
      f.bufferExposed = f.bufferExposed || !o || o->bufferExposed;
    break;
  }
  case StdMember::CtorCStr: {
    f = freshUnknown();
    if (auto s = resolveCStringLiteral(args[*info.cstrOperand])) {
      f.size = SizeInterval::exact(s->size());
      f.contents = *s;
      f.rep = repForSize(f.size);
      if (f.rep == StringRep::Short)
        f.capacityLowerBound = sso;
      else
        f.capacityLowerBound = s->size();
    }
    break;
  }
  case StdMember::CtorCStrLen: {
    f = freshUnknown();
    if (auto n = resolveConstantInt(args[*info.lengthOperand])) {
      f.size = SizeInterval::exact(*n);
      f.rep = repForSize(f.size);
      f.capacityLowerBound = f.rep == StringRep::Short ? sso : *n;
      if (auto s = resolveCStringLiteral(args[*info.cstrOperand]))
        if (s->size() >= *n)
          f.contents = s->substr(0, *n);
    }
    break;
  }
  case StdMember::CtorFill:
  case StdMember::CtorCount: {
    f = freshUnknown();
    if (auto n = resolveConstantInt(args[*info.indexOperand])) {
      f.size = SizeInterval::exact(*n);
      if (sso) {
        f.rep = repForSize(f.size);
        f.capacityLowerBound = f.rep == StringRep::Short ? sso : *n;
      } else {
        f.capacityLowerBound = *n;
      }
      if (isString && info.charOperand)
        if (auto c = resolveConstantChar(args[*info.charOperand]))
          if (*n <= 4096)
            f.contents = std::string(*n, *c);
    }
    break;
  }
  case StdMember::CtorInitList:
  case StdMember::CtorOther:
    // An overload the layer does not model one by one, such as a move with
    // an allocator: it may take over a buffer something else points into.
    f = freshUnknown();
    if (takesOverBuffer(info))
      f.bufferExposed = true;
    break;
  case StdMember::Dtor:
    f = freshUnknown();
    break;
  case StdMember::CopyAssign:
  case StdMember::MoveAssign: {
    auto o = otherFacts();
    if (info.member == StdMember::MoveAssign) {
      f = freshUnknown();
      // A self move-assignment leaves the object valid but unspecified
      // (libc++ empties a vector): nothing is known afterwards.
      if (o && info.otherObject != obj) {
        f.size = o->size;
        f.contents = o->contents;
        f.rep = o->rep;
        f.capacityLowerBound = o->capacityLowerBound;
        facts[info.otherObject] =
            ContainerFacts::unknown(o->escaped, o->bufferExposed);
      }
      // As for the move constructor: the source's buffer arrives exposed.
      if (info.otherObject != obj)
        f.bufferExposed = f.bufferExposed || !o || o->bufferExposed;
      break;
    }
    SizeInterval newSize = o ? o->size : SizeInterval();
    f = freshUnknown();
    f.size = newSize;
    f.contents = o ? o->contents : std::nullopt;
    if (sso) {
      if (before.rep == StringRep::Long)
        f.rep = StringRep::Long;
      else if (before.rep == StringRep::Short)
        f.rep = repForSize(newSize);
      if (f.rep == StringRep::Short)
        f.capacityLowerBound = sso;
      else if (f.rep == StringRep::Long)
        f.capacityLowerBound = std::max(before.capacityLowerBound, newSize.lo);
      else if (!isString)
        f.capacityLowerBound = std::max(before.capacityLowerBound, newSize.lo);
    } else if (!isString) {
      f.capacityLowerBound = std::max(before.capacityLowerBound, newSize.lo);
    }
    break;
  }
  case StdMember::AssignCStr: {
    auto s = resolveCStringLiteral(args[*info.cstrOperand]);
    SizeInterval newSize = s ? SizeInterval::exact(s->size()) : SizeInterval();
    StringRep oldRep = before.rep;
    f = freshUnknown();
    f.size = newSize;
    if (s)
      f.contents = *s;
    if (oldRep == StringRep::Long)
      f.rep = StringRep::Long;
    else if (oldRep == StringRep::Short)
      f.rep = repForSize(newSize);
    if (f.rep == StringRep::Short)
      f.capacityLowerBound = sso;
    else if (f.rep == StringRep::Long)
      f.capacityLowerBound = std::max(before.capacityLowerBound, newSize.lo);
    break;
  }
  case StdMember::AssignOther:
    // An overload the layer does not model one by one: nothing is known
    // after it, not even the capacity, which a move-like overload hands over
    // along with a buffer something else may point into.
    if (isString && !takesOverBuffer(info) && args.size() == 3) {
      auto isCharPtr = [](mlir::Type t) {
        auto pt = mlir::dyn_cast<cir::PointerType>(t);
        auto it =
            pt ? mlir::dyn_cast<cir::IntType>(pt.getPointee()) : cir::IntType();
        return it && it.getWidth() == 8;
      };
      auto isSizeInt = [](mlir::Type t) {
        auto it = mlir::dyn_cast<cir::IntType>(t);
        return it && it.getWidth() >= 32;
      };
      auto isCharInt = [](mlir::Type t) {
        auto it = mlir::dyn_cast<cir::IntType>(t);
        return it && it.getWidth() == 8;
      };
      std::optional<std::string> assigned;
      std::optional<uint64_t> assignedLen;
      if (isCharPtr(args[1].getType()) && isSizeInt(args[2].getType())) {
        if (auto n = resolveConstantInt(args[2])) {
          assignedLen = *n;
          if (auto lit = resolveCStringLiteral(args[1]);
              lit && *n <= lit->size() && *n <= 1024)
            assigned = lit->substr(0, *n);
        }
      } else if (isSizeInt(args[1].getType()) && isCharInt(args[2].getType())) {
        if (auto n = resolveConstantInt(args[1])) {
          assignedLen = *n;
          if (auto ch = resolveConstantChar(args[2]); ch && *n <= 1024)
            assigned = std::string(*n, *ch);
        }
      }
      if (assignedLen) {
        SizeInterval newSize = SizeInterval::exact(*assignedLen);
        StringRep oldRep = before.rep;
        f = freshUnknown();
        f.size = newSize;
        if (assigned)
          f.contents = *assigned;
        if (oldRep == StringRep::Long)
          f.rep = StringRep::Long;
        else if (oldRep == StringRep::Short)
          f.rep = repForSize(newSize);
        if (f.rep == StringRep::Short)
          f.capacityLowerBound = sso;
        else if (f.rep == StringRep::Long)
          f.capacityLowerBound =
              std::max(before.capacityLowerBound, newSize.lo);
        break;
      }
    }
    f = freshUnknown();
    if (takesOverBuffer(info))
      f.bufferExposed = true;
    break;
  case StdMember::Clear:
    f.size = SizeInterval::exact(0);
    f.contents =
        isString ? std::optional<std::string>(std::string()) : std::nullopt;
    break;
  case StdMember::Reserve: {
    auto n = resolveConstantInt(args[*info.indexOperand]);
    if (n) {
      if (*n > f.capacityLowerBound) {
        if (sso)
          f.rep = *n > sso ? StringRep::Long : f.rep;
        f.capacityLowerBound = *n;
      }
    } else {
      if (sso && f.rep == StringRep::Short)
        f.rep = StringRep::Unknown;
      f.capacitySymbol = args[*info.indexOperand];
    }
    break;
  }
  case StdMember::Resize: {
    auto n = resolveConstantInt(args[*info.indexOperand]);
    SizeInterval newSize = n ? SizeInterval::exact(*n) : SizeInterval();
    StringRep oldRep = f.rep;
    bool wasEmpty = f.size.hi == 0;
    f.size = newSize;
    if (isString && n && *n == 0) {
      f.contents = std::string();
    } else if (isString && (f.contents || wasEmpty) && n) {
      if (!f.contents)
        f.contents = std::string();
      if (*n <= f.contents->size()) {
        f.contents->resize(*n);
      } else if (*n <= 1024) {
        if (args.size() == 2) {
          f.contents->resize(*n, '\0');
        } else if (args.size() == 3) {
          if (auto ch = resolveConstantChar(args[2]))
            f.contents->resize(*n, *ch);
          else
            f.contents.reset();
        } else {
          f.contents.reset();
        }
      } else {
        f.contents.reset();
      }
    } else {
      f.contents.reset();
    }
    if (sso)
      f.rep = repAfterGrow(oldRep, newSize);
    f.capacityLowerBound = std::max(f.capacityLowerBound, newSize.lo);
    if (sso && f.rep == StringRep::Short)
      f.capacityLowerBound = sso;
    break;
  }
  case StdMember::ShrinkToFit:
    f.capacityLowerBound = f.size.lo;
    f.capacitySymbol = nullptr;
    if (sso) {
      if (f.rep == StringRep::Short)
        f.capacityLowerBound = sso;
      else
        f.rep = StringRep::Unknown;
    }
    break;
  case StdMember::PushBack:
  case StdMember::EmplaceBack:
  case StdMember::AppendChar: {
    SizeInterval newSize = addInterval(f.size, SizeInterval::exact(1));
    if (isString) {
      std::optional<char> c = info.charOperand
                                  ? resolveConstantChar(args[*info.charOperand])
                                  : std::nullopt;
      if (f.contents && c && f.contents->size() < 1024)
        f.contents->push_back(*c);
      else
        f.contents.reset();
    }
    if (sso) {
      f.rep = repAfterGrow(f.rep, newSize);
      f.capacityLowerBound = f.rep == StringRep::Short
                                 ? sso
                                 : std::max(f.capacityLowerBound, newSize.lo);
    } else {
      f.capacityLowerBound = std::max(f.capacityLowerBound, newSize.lo);
    }
    f.size = newSize;
    break;
  }
  case StdMember::PopBack:
    f.size.lo = f.size.lo ? f.size.lo - 1 : 0;
    if (f.size.hi != SizeInterval::kInf && f.size.hi)
      f.size.hi -= 1;
    if (f.contents && !f.contents->empty())
      f.contents->pop_back();
    else
      f.contents.reset();
    break;
  case StdMember::AppendCStr:
  case StdMember::AppendStr: {
    std::optional<std::string> tail;
    SizeInterval add;
    if (info.member == StdMember::AppendCStr) {
      tail = resolveCStringLiteral(args[*info.cstrOperand]);
      if (tail)
        add = SizeInterval::exact(tail->size());
    } else if (info.otherObject == obj) {
      add = before.size;
      if (before.contents && before.contents->size() <= 512)
        tail = *before.contents;
    } else if (auto o = otherFacts()) {
      tail = o->contents;
      add = o->size;
    }
    SizeInterval newSize = addInterval(f.size, add);
    if (isString)
      f.rep = repAfterGrow(f.rep, newSize);
    if (f.contents && tail && f.contents->size() + tail->size() <= 1024)
      *f.contents += *tail;
    else
      f.contents.reset();
    f.capacityLowerBound = f.rep == StringRep::Short
                               ? sso
                               : std::max(f.capacityLowerBound, newSize.lo);
    f.size = newSize;
    break;
  }
  case StdMember::AppendOther:
    if (isString && args.size() == 3) {
      auto isCharPtr = [](mlir::Type t) {
        auto pt = mlir::dyn_cast<cir::PointerType>(t);
        auto it =
            pt ? mlir::dyn_cast<cir::IntType>(pt.getPointee()) : cir::IntType();
        return it && it.getWidth() == 8;
      };
      auto isSizeInt = [](mlir::Type t) {
        auto it = mlir::dyn_cast<cir::IntType>(t);
        return it && it.getWidth() >= 32;
      };
      auto isCharInt = [](mlir::Type t) {
        auto it = mlir::dyn_cast<cir::IntType>(t);
        return it && it.getWidth() == 8;
      };
      std::optional<std::string> tail;
      std::optional<uint64_t> addLen;
      if (isCharPtr(args[1].getType()) && isSizeInt(args[2].getType())) {
        if (auto n = resolveConstantInt(args[2])) {
          addLen = *n;
          if (auto lit = resolveCStringLiteral(args[1]);
              lit && *n <= lit->size() && *n <= 1024)
            tail = lit->substr(0, *n);
        }
      } else if (isSizeInt(args[1].getType()) && isCharInt(args[2].getType())) {
        if (auto n = resolveConstantInt(args[1])) {
          addLen = *n;
          if (auto ch = resolveConstantChar(args[2]); ch && *n <= 1024)
            tail = std::string(*n, *ch);
        }
      }
      if (addLen) {
        SizeInterval newSize =
            addInterval(f.size, SizeInterval::exact(*addLen));
        f.rep = repAfterGrow(f.rep, newSize);
        if (f.contents && tail && f.contents->size() + tail->size() <= 1024)
          *f.contents += *tail;
        else
          f.contents.reset();
        f.capacityLowerBound = f.rep == StringRep::Short
                                   ? sso
                                   : std::max(f.capacityLowerBound, newSize.lo);
        f.size = newSize;
        break;
      }
    }
    [[fallthrough]];
  case StdMember::Insert:
    // Only grows.
    f.size.hi = SizeInterval::kInf;
    f.contents.reset();
    if (sso && f.rep == StringRep::Short)
      f.rep = StringRep::Unknown;
    f.capacityLowerBound = std::max(f.capacityLowerBound, f.size.lo);
    if (isString && f.rep != StringRep::Short && f.rep != StringRep::Long)
      f.capacityLowerBound = f.size.lo;
    if (returnsPosition(info))
      f.bufferExposed = true;
    break;
  case StdMember::Erase:
    // Only shrinks the size; capacity and representation stay.
    if (isString && !returnsPosition(info)) {
      auto isAllOnesInt = [](mlir::Value v) {
        auto c = v.getDefiningOp<cir::ConstantOp>();
        auto ia =
            c ? mlir::dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
        return ia && ia.getValue().isAllOnes();
      };
      if (args.size() == 1) {
        f.size = SizeInterval::exact(0);
        f.contents = std::string();
        break;
      }
      if (args.size() == 2 && mlir::isa<cir::IntType>(args[1].getType())) {
        if (auto pos = resolveConstantInt(args[1])) {
          if (f.contents && *pos <= f.contents->size()) {
            f.contents->erase(*pos);
            f.size = SizeInterval::exact(f.contents->size());
            break;
          }
          if (*pos <= f.size.lo) {
            f.size = SizeInterval::exact(*pos);
            if (*pos == 0)
              f.contents = std::string();
            else
              f.contents.reset();
            break;
          }
        }
      } else if (args.size() == 3 &&
                 mlir::isa<cir::IntType>(args[1].getType()) &&
                 mlir::isa<cir::IntType>(args[2].getType())) {
        auto pos = resolveConstantInt(args[1]);
        auto cnt = resolveConstantInt(args[2]);
        bool cntIsNpos = !cnt && isAllOnesInt(args[2]);
        if (pos && (cnt || cntIsNpos) && f.contents &&
            *pos <= f.contents->size()) {
          f.contents->erase(*pos, cntIsNpos ? std::string::npos : *cnt);
          f.size = SizeInterval::exact(f.contents->size());
          break;
        }
        if (pos && cnt && *pos <= f.size.lo && *cnt == 0)
          break;
        if (pos && cntIsNpos && *pos <= f.size.lo) {
          f.size = SizeInterval::exact(*pos);
          if (*pos == 0)
            f.contents = std::string();
          else
            f.contents.reset();
          break;
        }
        if (pos && cnt && *pos <= f.size.lo) {
          uint64_t newLo =
              (f.size.lo - *pos > *cnt) ? (f.size.lo - *cnt) : *pos;
          uint64_t newHi =
              f.size.hi == SizeInterval::kInf
                  ? SizeInterval::kInf
                  : ((f.size.hi - *pos > *cnt) ? (f.size.hi - *cnt) : *pos);
          f.size = {newLo, newHi};
          if (newHi == 0)
            f.contents = std::string();
          else
            f.contents.reset();
          break;
        }
      }
    }
    f.size.lo = 0;
    f.contents.reset();
    if (returnsPosition(info))
      f.bufferExposed = true;
    break;
  case StdMember::Swap: {
    if (info.otherObject == obj)
      break;
    auto o = otherFacts();
    if (o && info.otherObject != obj) {
      ContainerFacts mine = f;
      // A pointer handed out into either buffer may now reach either
      // object: an inline buffer stays, a heap buffer moves.
      bool exposed = mine.bufferExposed || o->bufferExposed;
      f = *o;
      f.escaped = before.escaped;
      f.bufferExposed = exposed;
      ContainerFacts theirs = mine;
      theirs.escaped = o->escaped;
      theirs.bufferExposed = exposed;
      facts[info.otherObject] = theirs;
    } else {
      f = freshUnknown();
      // An untracked object's heap buffer arrives, possibly exposed.
      if (info.otherObject != obj)
        f.bufferExposed = true;
      if (info.otherObject)
        facts[info.otherObject] = ContainerFacts::unknown(
            otherFacts() ? otherFacts()->escaped : true);
    }
    break;
  }
  case StdMember::MutateOther:
    // A non-const member the layer does not model, such as rbegin(): it may
    // hand out a pointer into the buffer.
    f = freshUnknown();
    f.bufferExposed = true;
    break;
  case StdMember::GrowSlowPath:
  case StdMember::TryEmplace:
  case StdMember::Emplace:
  case StdMember::EraseKey:
  case StdMember::EraseIter:
  case StdMember::Extract:
  case StdMember::Merge:
  case StdMember::Rehash:
    f = freshUnknown();
    break;
  default:
    // Observers and other const members change nothing.
    break;
  }
  if (seqInlineCap && info.member != StdMember::Dtor)
    f.capacityLowerBound = std::max(f.capacityLowerBound, seqInlineCap);
  if (getTraits(info.family, info.member).mutatesHeader)
    f.headerDef = callOp;
  f.escaped = before.escaped;
  f.bufferExposed = f.bufferExposed || before.bufferExposed;
  if (isString) {
    // Any accessor returning a pointer, reference, iterator, or string_view
    // into the string's character buffer exposes the characters to well-defined
    // `const_cast<char *>` writes on a non-const string (`[dcl.type.cv]/4`).
    // Setting `bufferExposed` clears `contents` while preserving `rep`,
    // `size`, and `capacityLowerBound` (element writes cannot mutate the
    // header).
    auto onlyDirectCharLoads = [&](mlir::Operation *op) {
      if (op->getNumResults() != 1)
        return false;
      mlir::Value res = op->getResult(0);
      auto ptrTy = mlir::dyn_cast<cir::PointerType>(res.getType());
      auto elemTy = ptrTy ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                          : cir::IntType();
      if (!elemTy || elemTy.getWidth() != 8)
        return false;
      for (mlir::Operation *u : cir::nonDebugUsers(res)) {
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
          if (ld.getAddr() != res || ld.getType() != elemTy)
            return false;
          continue;
        }
        if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(u);
            ps && ps.getBase() == res) {
          for (mlir::Operation *su : cir::nonDebugUsers(ps.getResult())) {
            auto ld = mlir::dyn_cast<cir::LoadOp>(su);
            if (!ld || ld.getAddr() != ps.getResult() || ld.getType() != elemTy)
              return false;
          }
          continue;
        }
        return false;
      }
      return true;
    };
    switch (info.member) {
    case StdMember::Begin:
    case StdMember::End:
    case StdMember::ToView:
      f.bufferExposed = true;
      break;
    case StdMember::Data:
    case StdMember::Index:
    case StdMember::At:
    case StdMember::Front:
    case StdMember::Back:
      if (!onlyDirectCharLoads(callOp))
        f.bufferExposed = true;
      break;
    default:
      break;
    }
  }
  if (f.bufferExposed)
    f.contents.reset();
  if (!observer) {
    FactMap saved;
    saved[obj] = f;
    // The other object keeps its facts only if nothing else can reach it:
    // the call may run element constructors or a replaced operator new.
    if (info.otherObject && facts.count(info.otherObject) &&
        !facts[info.otherObject].escaped)
      saved[info.otherObject] = facts[info.otherObject];
    havocEscaped(facts);
    for (auto &[o, v] : saved)
      facts[o] = v;
  } else {
    facts[obj] = f;
  }
  facts[obj] = f;
}

/// The tracked object that `addr` is, or points into, or null.
static mlir::Value trackedObjectAt(const FunctionContext &ctx,
                                   mlir::Value addr) {
  if (ctx.isTracked(addr))
    return ctx.canon(addr);
  cir::AllocaOp alloca = traceAddrToAlloca(addr);
  if (alloca && ctx.isTracked(alloca.getResult()))
    return alloca.getResult();
  return {};
}

/// The tracked objects that a copy from `src` lets out: the object `src`
/// points into, or each object whose address was stored to the local slot
/// `src` points into.
static llvm::SmallVector<mlir::Value>
objectsCopiedFrom(const FunctionContext &ctx, mlir::Value src) {
  if (mlir::Value object = trackedObjectAt(ctx, src))
    return {object};
  llvm::SmallVector<mlir::Value> objects;
  if (cir::AllocaOp slot = traceAddrToAlloca(src))
    for (mlir::Operation *user : slot.getResult().getUsers())
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user))
        if (store.getAddr() == slot.getResult())
          if (mlir::Value object = trackedObjectAt(ctx, store.getValue()))
            objects.push_back(object);
  return objects;
}

LogicalResult
ContainerStateDataFlow::visitOperation(mlir::Operation *op,
                                       const ContainerLattice &before,
                                       ContainerLattice *after) {
  if (!before.isReachable())
    return success();
  FactMap facts = copyFacts(before);

  auto addrIsSafeLocal = [&](mlir::Value addr) {
    cir::AllocaOp a = traceAddrToAlloca(addr);
    return a && !ctx.isTracked(a.getResult());
  };

  // A tracked address stored or copied outside the function's own locals
  // lets unknown code reach the object.
  if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
    if (!addrIsSafeLocal(store.getAddr()))
      if (mlir::Value object = trackedObjectAt(ctx, store.getValue()))
        escape(facts, object);
  } else if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
    if (!addrIsSafeLocal(copy.getDst()))
      for (mlir::Value object : objectsCopiedFrom(ctx, copy.getSrc()))
        escape(facts, object);
  }

  if (synchronizes(op)) {
    // Another thread may have written any escaped object.
    havocEscaped(facts);
  } else if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op);
             g && mayRunThreadLocalInit(g)) {
    // A thread_local's initializer, run by its first access in a thread,
    // may have written any escaped object, as an unknown call may.
    havocEscaped(facts);
  } else if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
    if (!addrIsSafeLocal(store.getAddr()))
      havocEscaped(facts);
  } else if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
    if (!addrIsSafeLocal(copy.getDst()))
      havocEscaped(facts);
  } else if (mlir::isa<cir::LoadOp, cir::AllocaOp, cir::LifetimeStartOp,
                       cir::LifetimeEndOp>(op) ||
             mlir::isMemoryEffectFree(op)) {
    // No writes.
  } else if (auto mem = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
    llvm::SmallVector<mlir::MemoryEffects::EffectInstance> effects;
    mem.getEffects(effects);
    bool writes = llvm::any_of(effects, [](const auto &e) {
      return !mlir::isa<mlir::MemoryEffects::Read>(e.getEffect());
    });
    if (writes)
      havocEscaped(facts);
  } else if (!op->hasTrait<mlir::OpTrait::IsTerminator>()) {
    havocEscaped(facts);
  }
  propagateIfChanged(after, after->setReachableWith(facts));
  return success();
}

void ContainerStateDataFlow::visitCallControlFlowTransfer(
    mlir::CallOpInterface callIface, CallControlFlowAction action,
    const ContainerLattice &before, ContainerLattice *after) {
  if (action != CallControlFlowAction::ExternalCallee) {
    DenseForwardDataFlowAnalysis::visitCallControlFlowTransfer(
        callIface, action, before, after);
    return;
  }
  if (!before.isReachable())
    return;
  FactMap facts = copyFacts(before);
  auto call = mlir::dyn_cast<cir::CallOp>(callIface.getOperation());
  if (!call) {
    havocEscaped(facts);
    propagateIfChanged(after, after->setReachableWith(facts));
    return;
  }
  // std::move and friends return their argument: nothing happens.
  if (isIdentityCall(call, *ctx.symbols)) {
    propagateIfChanged(after, after->setReachableWith(facts));
    return;
  }
  auto it = ctx.stdCalls->find(call);
  if (it != ctx.stdCalls->end() && ctx.tracked.count(it->second.object)) {
    const StdCallInfo &info = it->second;
    applyStdCall(info, facts);
    // Any other tracked object handed to the call in a role we do not model
    // escapes.
    for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
      if (i == info.objectOperand ||
          (info.otherObjectOperand && i == *info.otherObjectOperand))
        continue;
      if (ctx.isTracked(operand))
        escape(facts, ctx.canon(operand));
    }
    if (info.otherObject && !ctx.tracked.count(info.otherObject)) {
      // A source we do not track: nothing to update.
    }
  } else if (it != ctx.stdCalls->end()) {
    const StdCallInfo &info = it->second;
    StdMemberTraits tr = getTraits(info.family, info.member);
    bool isLookup = info.member == StdMember::Find ||
                    info.member == StdMember::Count ||
                    info.member == StdMember::Contains ||
                    info.member == StdMember::LowerBound ||
                    info.member == StdMember::UpperBound ||
                    info.member == StdMember::EqualRange;
    bool nonWritingSafe =
        tr.observer ||
        ((!tr.mutatesHeader || isLookup) && !tr.constructs && !tr.destroys &&
         getModel(info.family)->runsNoProgramCode(info));
    if (nonWritingSafe) {
      // Non-writing call running no program code on an untracked object: leaves
      // all escaped tracked facts intact, while still conservatively escaping
      // any tracked object passed in an unmodeled operand slot.
      for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
        if (i == info.objectOperand ||
            (info.otherObjectOperand && i == *info.otherObjectOperand))
          continue;
        if (ctx.isTracked(operand))
          escape(facts, ctx.canon(operand));
      }
    } else {
      applyUnknownCall(call, facts);
    }
  } else {
    applyUnknownCall(call, facts);
  }
  propagateIfChanged(after, after->setReachableWith(facts));
}

void ContainerStateDataFlow::visitRegionBranchControlFlowTransfer(
    mlir::RegionBranchOpInterface branch, std::optional<unsigned> regionFrom,
    std::optional<unsigned> regionTo, const ContainerLattice &before,
    ContainerLattice *after) {
  mlir::Operation *op = branch.getOperation();
  if (!before.isReachable())
    return;

  // The shared exception cleanup ends by resuming the unwind; its modeled
  // edge back to the parent is never taken on the normal path.
  if (auto scope = mlir::dyn_cast<cir::CleanupScopeOp>(op)) {
    if (regionFrom && *regionFrom == 1 && !regionTo)
      return;
    if (regionTo && *regionTo == 1) {
      propagateIfChanged(after, after->setReachableWith(FactMap()));
      return;
    }
  }
  // A handler that resumes the unwind never reaches the parent.
  if (mlir::isa<cir::TryOp>(op) && regionFrom && *regionFrom != 0 &&
      !regionTo) {
    mlir::Region &from = op->getRegion(*regionFrom);
    if (llvm::all_of(from, [](mlir::Block &b) {
          return mlir::isa<cir::ResumeOp>(b.getTerminator());
        }))
      return;
  }
  // Catch handlers: entered from any throwing point of the body.
  if (mlir::isa<cir::TryOp>(op) && regionTo && *regionTo != 0) {
    propagateIfChanged(after, after->setReachableWith(FactMap()));
    return;
  }

  FactMap facts = copyFacts(before);
  auto irr = ctx.irregular.find(op);
  if (irr != ctx.irregular.end()) {
    for (auto [object, mayEscape] : irr->second.mentioned) {
      bool esc = mayEscape || !facts.count(object) || facts[object].escaped;
      facts[object] = ContainerFacts::unknown(esc);
    }
    if (irr->second.writes)
      havocEscaped(facts);
  }
  propagateIfChanged(after, after->setReachableWith(facts));
}

} // namespace cir::stdlib
