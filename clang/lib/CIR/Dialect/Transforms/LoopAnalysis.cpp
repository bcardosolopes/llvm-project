//===- LoopAnalysis.cpp - Structured-loop facts from C++ semantics --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "LoopAnalysis.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/ModRef.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <functional>
#include <limits>

using namespace mlir;
using namespace cir;
using namespace cir::loopopt;

llvm::StringRef cir::loopopt::rejectName(Reject r) {
  switch (r) {
  case Reject::None:
    return "none";
  case Reject::MultiBlockBody:
    return "multi-block-body";
  case Reject::Break:
    return "break";
  case Reject::Continue:
    return "continue";
  case Reject::Return:
    return "return";
  case Reject::Goto:
    return "goto";
  case Reject::StepShape:
    return "step-shape";
  case Reject::CondShape:
    return "cond-shape";
  case Reject::CondSideEffects:
    return "cond-side-effects";
  case Reject::IVEscapes:
    return "iv-escapes";
  case Reject::IVWrittenInLoop:
    return "iv-written-in-loop";
  case Reject::IVUsedAfterLoop:
    return "iv-used-after-loop";
  case Reject::CountDown:
    return "count-down";
  case Reject::NonUnitPointerStep:
    return "non-unit-pointer-step";
  case Reject::UnsupportedCompare:
    return "unsupported-compare";
  case Reject::BoundNotInvariant:
    return "bound-not-invariant";
  case Reject::BoundContainerMayChange:
    return "bound-container-may-change";
  case Reject::UnknownIterator:
    return "unknown-iterator";
  }
  llvm_unreachable("unknown reject reason");
}

//===----------------------------------------------------------------------===//
// Affine forms
//===----------------------------------------------------------------------===//

int64_t Affine::coeffOf(Operation *loop) const {
  for (auto &[l, c] : terms)
    if (l == loop)
      return c;
  return 0;
}

bool Affine::dependsOnAnyLoop() const {
  for (auto &[l, c] : terms)
    if (c != 0)
      return true;
  return false;
}

/// acc += x * y, unless the product or the sum does not fit in 64 bits.
static bool mulAdd(int64_t &acc, int64_t x, int64_t y) {
  int64_t product, sum;
  if (llvm::MulOverflow(x, y, product) || llvm::AddOverflow(acc, product, sum))
    return false;
  acc = sum;
  return true;
}

Affine cir::loopopt::add(const Affine &a, const Affine &b, int64_t bScale) {
  if (!a.valid || !b.valid)
    return Affine::invalid();
  Affine r = a;
  if (!mulAdd(r.constant, b.constant, bScale))
    return Affine::invalid();
  for (auto &[l, c] : b.terms) {
    bool found = false;
    for (auto &t : r.terms)
      if (t.first == l) {
        if (!mulAdd(t.second, c, bScale))
          return Affine::invalid();
        found = true;
      }
    int64_t coeff = 0;
    if (!found) {
      if (!mulAdd(coeff, c, bScale))
        return Affine::invalid();
      r.terms.push_back({l, coeff});
    }
  }
  if (b.symbol) {
    if (r.symbol && r.symbol != b.symbol)
      return Affine::invalid();
    r.symbol = b.symbol;
    if (!mulAdd(r.symbolCoeff, b.symbolCoeff, bScale))
      return Affine::invalid();
    if (r.symbolCoeff == 0)
      r.symbol = nullptr;
  }
  return r;
}

Affine cir::loopopt::scale(const Affine &a, int64_t s) {
  if (!a.valid)
    return a;
  Affine r = a;
  if (llvm::MulOverflow(r.constant, s, r.constant) ||
      llvm::MulOverflow(r.symbolCoeff, s, r.symbolCoeff))
    return Affine::invalid();
  for (auto &t : r.terms)
    if (llvm::MulOverflow(t.second, s, t.second))
      return Affine::invalid();
  if (s == 0) {
    r.symbol = nullptr;
    r.terms.clear();
  }
  return r;
}

std::optional<mlir::Value> cir::loopopt::tripCountValue(const LoopShape &s) {
  if (s.kind != LoopKind::Counted || s.step != 1 || s.inclusive ||
      s.narrowBound)
    return std::nullopt;
  auto c = s.lowerBound.getDefiningOp<cir::ConstantOp>();
  auto i = c ? mlir::dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
  if (!i || !i.getValue().isZero())
    return std::nullopt;
  return s.upperBound;
}

EntryTrip cir::loopopt::entryTrip(const LoopShape &s) {
  EntryTrip t;
  t.constant = s.constTripCount;
  if (std::optional<mlir::Value> v = tripCountValue(s)) {
    t.value = *v;
    t.boundInCondition = !s.boundOps.empty();
  }
  bool fromZero = s.kind == LoopKind::PointerRange || t.value;
  if (fromZero && s.container && s.boundCall &&
      (s.boundCall->member == ContainerMember::Size ||
       s.boundCall->member == ContainerMember::End))
    t.sizeOf = s.container;
  return t;
}

bool Address::sameBase(const Address &o) const {
  if (kind != o.kind)
    return false;
  switch (kind) {
  case BaseKind::Local:
  case BaseKind::Pointer:
    return root == o.root;
  case BaseKind::Global:
    return global == o.global;
  case BaseKind::ContainerBuffer:
    return object && o.object && object->sameBase(*o.object) &&
           object->offset.valid && o.object->offset.valid &&
           !object->offset.dependsOnAnyLoop() &&
           object->offset.constant == o.object->offset.constant &&
           object->offset.sameSymbolic(o.object->offset);
  case BaseKind::Unknown:
    return false;
  }
  return false;
}

bool cir::loopopt::sameOrDisjointBuffers(const Address &x, const Address &y) {
  auto owning = [](const Address &a) {
    return a.kind == BaseKind::ContainerBuffer && a.object &&
           a.object->kind != BaseKind::Unknown &&
           (a.family == ContainerFamily::Vector ||
            a.family == ContainerFamily::BasicString);
  };
  // An inline-capable BasicString stored inside a Vector<BasicString> shares
  // storage with the outer Vector at a non-zero byte offset (SSO buffer), so
  // only same-family owning pairs are guaranteed same-base-or-disjoint.
  return owning(x) && owning(y) && x.family == y.family;
}

//===----------------------------------------------------------------------===//
// Helpers
//===----------------------------------------------------------------------===//

static mlir::Type pointeeOf(mlir::Value v) {
  auto p = mlir::dyn_cast<cir::PointerType>(v.getType());
  return p ? p.getPointee() : mlir::Type();
}

/// `-ftrivial-auto-var-init` fills a local before its initializer runs: a
/// store, or a bitcast feeding a memset, marked `cir.auto_init`. The real
/// initializer overwrites it, so the analysis reads past it.
static bool isAutoInit(mlir::Operation *op) {
  if (op->hasAttr("cir.auto_init"))
    return true;
  auto cast = mlir::dyn_cast<cir::CastOp>(op);
  if (!cast || cast.getKind() != cir::CastKind::bitcast || cast->use_empty())
    return false;
  return llvm::all_of(cast->getUsers(), [](mlir::Operation *u) {
    return u->hasAttr("cir.auto_init");
  });
}

/// The element type of a std::vector object pointed to by `vec`.
static mlir::Type vectorElementType(mlir::Value vec, mlir::ModuleOp mod = {}) {
  mlir::Type t = pointeeOf(vec);
  llvm::SmallVector<unsigned, 4> path = getVectorBeginPath(t, mod);
  for (unsigned i : path)
    t = mlir::cast<cir::RecordType>(t).getMembers()[i];
  if (path.empty())
    return {};
  if (auto p = mlir::dyn_cast<cir::PointerType>(t))
    return p.getPointee();
  return {};
}

static bool readsRewrittenLocal(mlir::Value v, mlir::DominanceInfo &dom,
                                unsigned depth = 0);

static std::optional<int64_t> constInt(mlir::Value v) {
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue());
  if (!i)
    return std::nullopt;
  // The value as its type reads it, when it fits in 64 signed bits.
  const llvm::APInt &value = i.getValue();
  if (i.isUnsigned())
    return value.isIntN(63) ? std::optional<int64_t>(value.getZExtValue())
                            : std::nullopt;
  return value.isSignedIntN(64) ? std::optional<int64_t>(value.getSExtValue())
                                : std::nullopt;
}

/// The value of an integer constant, signed or unsigned as its type says.
static std::optional<llvm::APSInt> constAPSInt(mlir::Value v) {
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue());
  if (!i)
    return std::nullopt;
  return llvm::APSInt(i.getValue(), i.isUnsigned());
}

static bool isInsideOp(mlir::Operation *op, mlir::Operation *ancestor) {
  return ancestor != op && ancestor->isAncestor(op);
}

static bool isInsideValue(mlir::Value v, mlir::Operation *ancestor) {
  if (mlir::Operation *def = v.getDefiningOp())
    return isInsideOp(def, ancestor);
  return ancestor->isAncestor(v.getParentBlock()->getParentOp());
}

uint64_t LoopAnalysis::typeSize(mlir::Type t) {
  if (!t || mlir::isa<cir::VoidType, cir::FuncType>(t))
    return 0;
  if (auto rec = mlir::dyn_cast<cir::RecordType>(t))
    if (rec.isIncomplete())
      return 0;
  return dl.getTypeSize(t).getFixedValue();
}

//===----------------------------------------------------------------------===//
// Escapes
//===----------------------------------------------------------------------===//

bool LoopAnalysis::isNonEscapingLocal(mlir::Value alloca) {
  if (!alloca.getDefiningOp<cir::AllocaOp>())
    return false;
  auto it = escapeCache.find(alloca);
  if (it != escapeCache.end())
    return it->second;
  bool ok = true;
  llvm::SmallVector<mlir::Value> work{alloca};
  llvm::SmallPtrSet<mlir::Value, 8> seen;
  while (ok && !work.empty()) {
    mlir::Value v = work.pop_back_val();
    if (!seen.insert(v).second)
      continue;
    for (mlir::OpOperand &use : v.getUses()) {
      mlir::Operation *user = use.getOwner();
      if (isAutoInit(user))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (ld.getAddr() == v && !isVolatileOrAtomic(ld))
          continue;
      } else if (auto st = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (st.getAddr() == v && st.getValue() != v && !isVolatileOrAtomic(st))
          continue;
      } else if (mlir::isa<cir::CopyOp>(user)) {
        continue;
      } else if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp,
                           cir::PrefetchOp, cir::AssumeSepStorageOp,
                           cir::AssumeDereferenceableOp>(user)) {
        continue;
      } else if (auto aa = mlir::dyn_cast<cir::AssumeAlignedOp>(user)) {
        if (aa.getPointer() == v) {
          work.push_back(aa.getResult());
          continue;
        }
      } else if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(user)) {
        work.push_back(gm.getResult());
        continue;
      } else if (mlir::isa<cir::ComplexRealPtrOp, cir::ComplexImagPtrOp>(
                     user)) {
        work.push_back(user->getResult(0));
        continue;
      } else if (auto ge = mlir::dyn_cast<cir::GetElementOp>(user)) {
        if (ge.getBase() == v) {
          work.push_back(ge.getResult());
          continue;
        }
      } else if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
        if (ps.getBase() == v) {
          work.push_back(ps.getResult());
          continue;
        }
      } else if (auto c = mlir::dyn_cast<cir::CastOp>(user)) {
        if (c.getKind() == cir::CastKind::bitcast ||
            c.getKind() == cir::CastKind::array_to_ptrdecay) {
          work.push_back(c.getResult());
          continue;
        }
      } else if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        // Classified container members only read the header. A vector's
        // element addresses point into its heap buffer, never back into the
        // header, and a span's into storage it does not own. A std::array
        // keeps its elements in the object itself, and a short std::string
        // its characters: an address such a call returns is followed like
        // any other address of the local, and an iterator it returns by
        // value is an escape.
        if (auto cc = classifyContainerCall(call))
          if (cc->object == v && use.getOperandNumber() == 0) {
            if (cc->family == ContainerFamily::Vector ||
                cc->family == ContainerFamily::Span)
              continue;
            bool followed = true;
            for (mlir::Value r : call->getResults()) {
              if (mlir::isa<cir::PointerType>(r.getType()))
                work.push_back(r);
              else if (!mlir::isa<cir::IntType, cir::BoolType>(r.getType()))
                followed = false;
            }
            if (followed)
              continue;
          }
        if (auto wc = classifyWrapIterCall(call)) {
          // A member that returns the iterator itself, such as prefix ++,
          // returns the local's address again.
          for (mlir::Value r : call->getResults())
            if (r.getType() == v.getType())
              work.push_back(r);
          continue;
        }
        if (isContainerLifetimeCall(call) && use.getOperandNumber() == 0)
          continue;
      }
      ok = false;
      break;
    }
  }
  escapeCache[alloca] = ok;
  return ok;
}

//===----------------------------------------------------------------------===//
// Recognition
//===----------------------------------------------------------------------===//

bool LoopAnalysis::checkControlFlow(cir::ForOp loop, Reject &why) {
  if (!loop.getBody().hasOneBlock()) {
    why = Reject::MultiBlockBody;
    return false;
  }
  Reject r = Reject::None;
  loop->walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::ReturnOp>(op))
      r = Reject::Return;
    else if (mlir::isa<cir::GotoOp, cir::LabelOp>(op))
      r = Reject::Goto;
    else if (mlir::isa<cir::BreakOp>(op)) {
      mlir::Operation *t = op->getParentOp();
      while (t && !mlir::isa<cir::LoopOpInterface, cir::SwitchOp>(t))
        t = t->getParentOp();
      if (t == loop.getOperation())
        r = Reject::Break;
    } else if (mlir::isa<cir::ContinueOp>(op)) {
      mlir::Operation *t = op->getParentOp();
      while (t && !mlir::isa<cir::LoopOpInterface>(t))
        t = t->getParentOp();
      if (t == loop.getOperation())
        r = Reject::Continue;
    }
    return r == Reject::None ? mlir::WalkResult::advance()
                             : mlir::WalkResult::interrupt();
  });
  why = r;
  return r == Reject::None;
}

/// The operations of `block` other than constants, in order.
static llvm::SmallVector<mlir::Operation *> nonConstOps(mlir::Block &block) {
  llvm::SmallVector<mlir::Operation *> ops;
  for (mlir::Operation &op : block)
    if (!mlir::isa<cir::ConstantOp>(op))
      ops.push_back(&op);
  return ops;
}

/// The single store to `alloca` outside `loop`, which must sit before the loop
/// in the loop's own block; null when there is none or more than one.
static cir::StoreOp findInitStore(mlir::Value alloca, cir::ForOp loop) {
  cir::StoreOp init;
  llvm::SmallVector<mlir::Operation *> autoInits;
  for (mlir::Operation *user : alloca.getUsers()) {
    if (isAutoInit(user)) {
      autoInits.push_back(user);
      continue;
    }
    auto st = mlir::dyn_cast<cir::StoreOp>(user);
    if (!st || st.getAddr() != alloca || isInsideOp(st, loop))
      continue;
    if (init)
      return {};
    init = st;
  }
  if (!init || init->getBlock() != loop->getBlock() ||
      !init->isBeforeInBlock(loop))
    return {};
  for (mlir::Operation *a : autoInits)
    if (a->getBlock() != init->getBlock() || !a->isBeforeInBlock(init))
      return {};
  return init;
}

/// The backward slice of `v` inside `block`, in block order.
static bool sliceInBlock(mlir::Value v, mlir::Block &block,
                         llvm::SetVector<mlir::Operation *> &slice) {
  mlir::Operation *def = v.getDefiningOp();
  if (!def || def->getBlock() != &block)
    return true;
  if (slice.contains(def))
    return true;
  for (mlir::Region &r : def->getRegions())
    if (!r.empty())
      return false;
  for (mlir::Value operand : def->getOperands())
    if (!sliceInBlock(operand, block, slice))
      return false;
  slice.insert(def);
  return true;
}

static void sortInBlock(llvm::SmallVectorImpl<mlir::Operation *> &ops) {
  llvm::sort(ops, [](mlir::Operation *a, mlir::Operation *b) {
    return a->isBeforeInBlock(b);
  });
}

bool LoopAnalysis::recognizeCounted(cir::ForOp loop, LoopShape &s,
                                    Reject &why) {
  llvm::SmallVector<mlir::Operation *> step =
      nonConstOps(loop.getStep().front());
  if (step.size() != 4) {
    why = Reject::StepShape;
    return false;
  }
  auto load = mlir::dyn_cast<cir::LoadOp>(step[0]);
  auto store = mlir::dyn_cast<cir::StoreOp>(step[2]);
  if (!load || !store || !mlir::isa<cir::YieldOp>(step[3]) ||
      store.getAddr() != load.getAddr() ||
      store.getValue() != step[1]->getResult(0) || isVolatileOrAtomic(load) ||
      isVolatileOrAtomic(store)) {
    why = Reject::StepShape;
    return false;
  }
  auto alloca = load.getAddr().getDefiningOp<cir::AllocaOp>();
  auto ivType = mlir::dyn_cast<cir::IntType>(load.getType());
  if (!alloca || !ivType) {
    why = Reject::StepShape;
    return false;
  }
  int64_t stepVal = 0;
  if (auto un = mlir::dyn_cast<cir::UnaryOp>(step[1])) {
    if (un.getInput() != load.getResult()) {
      why = Reject::StepShape;
      return false;
    }
    if (un.getKind() == cir::UnaryOpKind::Inc)
      stepVal = 1;
    else if (un.getKind() == cir::UnaryOpKind::Dec)
      stepVal = -1;
  } else if (auto bin = mlir::dyn_cast<cir::BinOp>(step[1])) {
    mlir::Value other;
    if (bin.getLhs() == load.getResult())
      other = bin.getRhs();
    else if (bin.getRhs() == load.getResult() &&
             bin.getKind() == cir::BinOpKind::Add)
      other = bin.getLhs();
    std::optional<int64_t> c = other ? constInt(other) : std::nullopt;
    if (c && bin.getKind() == cir::BinOpKind::Add)
      stepVal = *c;
    else if (c && bin.getKind() == cir::BinOpKind::Sub)
      stepVal = -*c;
  }
  if (stepVal == 0) {
    why = Reject::StepShape;
    return false;
  }
  if (stepVal < 0) {
    why = Reject::CountDown;
    return false;
  }
  s.kind = LoopKind::Counted;
  s.ivAlloca = alloca;
  s.ivType = ivType;
  s.step = stepVal;

  // The condition: cmp(iv, bound) feeding cir.condition, plus the bound's
  // computation and nothing else.
  mlir::Block &cond = loop.getCond().front();
  auto condOp = mlir::dyn_cast<cir::ConditionOp>(cond.getTerminator());
  auto cmp =
      condOp ? condOp.getCondition().getDefiningOp<cir::CmpOp>() : cir::CmpOp();
  if (!cmp || cmp->getBlock() != &cond) {
    why = Reject::CondShape;
    return false;
  }
  cir::CastOp widen;
  auto isIVLoad = [&](mlir::Value v) {
    // `(size_t)i < n` for a signed i: the usual comparison against size().
    if (auto c = v.getDefiningOp<cir::CastOp>()) {
      auto to = mlir::dyn_cast<cir::IntType>(c.getType());
      if (c.getKind() == cir::CastKind::integral && to && ivType.isSigned() &&
          to.getWidth() >= ivType.getWidth() && c->getBlock() == &cond &&
          c->hasOneUse()) {
        auto l = c.getSrc().getDefiningOp<cir::LoadOp>();
        if (l && l.getAddr() == alloca.getResult() && l->getBlock() == &cond) {
          widen = c;
          return true;
        }
      }
    }
    auto l = v.getDefiningOp<cir::LoadOp>();
    return l && l.getAddr() == alloca.getResult() && l->getBlock() == &cond;
  };
  mlir::Value bound;
  cir::CmpOpKind kind = cmp.getKind();
  if (isIVLoad(cmp.getLhs())) {
    bound = cmp.getRhs();
  } else if (isIVLoad(cmp.getRhs())) {
    bound = cmp.getLhs();
    switch (kind) {
    case cir::CmpOpKind::gt:
      kind = cir::CmpOpKind::lt;
      break;
    case cir::CmpOpKind::ge:
      kind = cir::CmpOpKind::le;
      break;
    case cir::CmpOpKind::lt:
      kind = cir::CmpOpKind::gt;
      break;
    case cir::CmpOpKind::le:
      kind = cir::CmpOpKind::ge;
      break;
    default:
      break;
    }
  } else {
    why = Reject::CondShape;
    return false;
  }
  if (widen) {
    // The compare is in the wider type; it matches `i < (T)n` while i stays
    // non-negative and below n, which a no-signed-wrap step from lb >= 0
    // guarantees: past the signed maximum the original loop overflows.
    bool nsw = false;
    if (auto un = mlir::dyn_cast<cir::UnaryOp>(step[1]))
      nsw = un.getNoSignedWrap();
    else if (auto bin = mlir::dyn_cast<cir::BinOp>(step[1]))
      nsw = bin.getNoSignedWrap();
    if (!nsw || bound.getType() != widen.getType()) {
      why = Reject::CondShape;
      return false;
    }
    s.narrowBound = true;
  } else if (bound.getType() != ivType) {
    why = Reject::CondShape;
    return false;
  }
  switch (kind) {
  case cir::CmpOpKind::lt:
    break;
  case cir::CmpOpKind::le:
    s.inclusive = true;
    break;
  case cir::CmpOpKind::ne:
    s.notEqual = true;
    if (s.step != 1) {
      why = Reject::UnsupportedCompare;
      return false;
    }
    break;
  default:
    why = Reject::UnsupportedCompare;
    return false;
  }

  llvm::SetVector<mlir::Operation *> slice;
  if (!sliceInBlock(bound, cond, slice)) {
    why = Reject::CondSideEffects;
    return false;
  }
  for (mlir::Operation &op : cond) {
    if (&op == cmp.getOperation() || &op == condOp.getOperation() ||
        slice.contains(&op) || mlir::isa<cir::ConstantOp>(op))
      continue;
    if (auto l = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (l.getAddr() == alloca.getResult() && l->hasOneUse() &&
          (*l->user_begin() == cmp.getOperation() ||
           (widen && *l->user_begin() == widen.getOperation())))
        continue;
      // Dead non-volatile, non-atomic loads from outer stack allocas (e.g.
      // emitted by x86 builtin CIRGen) have no side effects and cannot fault.
      if (l->use_empty() && !isVolatileOrAtomic(l))
        if (auto a = l.getAddr().getDefiningOp<cir::AllocaOp>();
            a && !isInsideOp(a, loop))
          continue;
    }
    if (widen && &op == widen.getOperation())
      continue;
    why = Reject::CondSideEffects;
    return false;
  }
  s.boundOps.assign(slice.begin(), slice.end());
  sortInBlock(s.boundOps);
  s.upperBound = bound;

  // Uses of the induction variable's local.
  for (mlir::Operation *user : alloca.getResult().getUsers()) {
    if (user == load.getOperation() || user == store.getOperation())
      continue;
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
        (isAutoInit(user) && !isInsideOp(user, loop)))
      continue;
    if (auto l = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (isInsideOp(l, loop)) {
        if (isVolatileOrAtomic(l)) {
          why = Reject::IVEscapes;
          return false;
        }
        s.ivReads.push_back(l);
        continue;
      }
      if (allowInPlace) {
        s.inPlaceOnly = true;
        continue;
      }
      why = Reject::IVUsedAfterLoop;
      return false;
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (st.getAddr() == alloca.getResult()) {
        if (isInsideOp(st, loop)) {
          why = Reject::IVWrittenInLoop;
          return false;
        }
        continue;
      }
    }
    // `v.push_back(i)` on a vector of the counter's type copies the value it
    // reads through the reference and keeps no pointer to it. The loop stays
    // in place: raising would remove the counter's local.
    if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
      mlir::Value vec;
      if (allowInPlace && isInsideOp(call, loop) &&
          isVectorAppendCall(call, vec) && call.getArgOperands().size() == 2 &&
          call.getArgOperands()[1] == alloca.getResult() &&
          vectorElementType(vec, func->getParentOfType<mlir::ModuleOp>()) ==
              alloca.getAllocaType()) {
        s.inPlaceOnly = true;
        continue;
      }
    }
    why = Reject::IVEscapes;
    return false;
  }
  s.initStore = findInitStore(alloca.getResult(), loop);
  if (!s.initStore) {
    why = Reject::IVEscapes;
    return false;
  }
  s.lowerBound = s.initStore.getValue();
  if (s.narrowBound) {
    std::optional<int64_t> lb = constInt(s.lowerBound);
    if (!lb || *lb < 0) {
      why = Reject::UnsupportedCompare;
      return false;
    }
  }

  if (kind == cir::CmpOpKind::ne) {
    // `i != n` from i = lb by 1 runs n - lb times only when lb <= n. From
    // above n, an unsigned induction variable wraps around, and a signed one
    // runs iterations past n, their checks included, before it overflows.
    // Only lb = 0 is taken: then 0 <= i < n holds in the body.
    std::optional<int64_t> lb = constInt(s.lowerBound);
    if (!lb || *lb != 0) {
      why = Reject::UnsupportedCompare;
      return false;
    }
  }
  if (s.inclusive) {
    // `i <= n` becomes `i < n + 1`; n + 1 must not wrap. For a signed
    // induction variable with no-signed-wrap steps a wrapping n would make the
    // original loop overflow, which is undefined.
    bool nsw = false;
    if (auto un = mlir::dyn_cast<cir::UnaryOp>(step[1]))
      nsw = un.getNoSignedWrap();
    else if (auto bin = mlir::dyn_cast<cir::BinOp>(step[1]))
      nsw = bin.getNoSignedWrap();
    std::optional<int64_t> c = constInt(bound);
    bool fits =
        c &&
        (ivType.isSigned()
             ? *c < llvm::APInt::getSignedMaxValue(ivType.getWidth())
                        .getSExtValue()
             : (ivType.getWidth() >= 64
                    ? (uint64_t)*c != UINT64_MAX
                    : (uint64_t)*c < ((uint64_t(1) << ivType.getWidth()) - 1)));
    if (!fits && !(ivType.isSigned() && nsw)) {
      why = Reject::UnsupportedCompare;
      return false;
    }
  }
  return true;
}

const LoopShape *LoopAnalysis::shapeReading(mlir::Operation *op,
                                            mlir::Value &iterAlloca) {
  for (auto &[l, s] : shapes)
    if (s.kind == LoopKind::PointerRange && isInsideOp(op, l))
      for (mlir::Operation *r : s.ivReads)
        if (r == op) {
          iterAlloca = s.ivAlloca.getResult();
          return &s;
        }
  return nullptr;
}

bool LoopAnalysis::recognizePointerRange(cir::ForOp loop, LoopShape &s,
                                         Reject &why) {
  // Step: `++p` on a pointer local, or the wrapper's operator++.
  llvm::SmallVector<mlir::Operation *> step =
      nonConstOps(loop.getStep().front());
  mlir::Value iter;
  llvm::SmallPtrSet<mlir::Operation *, 4> stepOps;
  if (step.size() == 4) {
    auto load = mlir::dyn_cast<cir::LoadOp>(step[0]);
    auto store = mlir::dyn_cast<cir::StoreOp>(step[2]);
    if (!load || !store || !mlir::isa<cir::YieldOp>(step[3]) ||
        store.getAddr() != load.getAddr() ||
        store.getValue() != step[1]->getResult(0) ||
        !mlir::isa<cir::PointerType>(load.getType())) {
      why = Reject::StepShape;
      return false;
    }
    bool unit = false;
    if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(step[1]))
      unit = ps.getBase() == load.getResult() &&
             constInt(ps.getStride()) == std::optional<int64_t>(1);
    else if (auto un = mlir::dyn_cast<cir::UnaryOp>(step[1]))
      unit = un.getInput() == load.getResult() &&
             un.getKind() == cir::UnaryOpKind::Inc;
    if (!unit) {
      why = Reject::NonUnitPointerStep;
      return false;
    }
    iter = load.getAddr();
    s.elementPtrType = mlir::cast<cir::PointerType>(load.getType());
    stepOps.insert(step.begin(), step.end());
  } else if (step.size() == 2) {
    auto call = mlir::dyn_cast<cir::CallOp>(step[0]);
    std::optional<WrapIterCall> wc =
        call ? classifyWrapIterCall(call) : std::nullopt;
    if (!wc || wc->op != WrapIterOp::Increment ||
        !mlir::isa<cir::YieldOp>(step[1])) {
      why = Reject::StepShape;
      return false;
    }
    iter = wc->iterators[0];
    s.wrapIter = true;
    isWrapIterType(pointeeOf(iter), &s.elementPtrType);
    stepOps.insert(step.begin(), step.end());
  } else {
    why = Reject::StepShape;
    return false;
  }
  auto alloca = iter.getDefiningOp<cir::AllocaOp>();
  if (!alloca) {
    why = Reject::UnknownIterator;
    return false;
  }
  s.kind = LoopKind::PointerRange;
  s.ivAlloca = alloca;

  // Condition: p != end.
  mlir::Block &cond = loop.getCond().front();
  auto condOp = mlir::dyn_cast<cir::ConditionOp>(cond.getTerminator());
  if (!condOp) {
    why = Reject::CondShape;
    return false;
  }
  mlir::Value endIter;
  llvm::SmallPtrSet<mlir::Operation *, 4> condOps{condOp.getOperation()};
  if (!s.wrapIter) {
    auto cmp = condOp.getCondition().getDefiningOp<cir::CmpOp>();
    if (!cmp || cmp.getKind() != cir::CmpOpKind::ne) {
      why = Reject::CondShape;
      return false;
    }
    auto lhs = cmp.getLhs().getDefiningOp<cir::LoadOp>();
    auto rhs = cmp.getRhs().getDefiningOp<cir::LoadOp>();
    if (!lhs || !rhs) {
      why = Reject::CondShape;
      return false;
    }
    if (rhs.getAddr() == iter)
      std::swap(lhs, rhs);
    if (lhs.getAddr() != iter || rhs.getAddr().getType() != iter.getType()) {
      why = Reject::CondShape;
      return false;
    }
    endIter = rhs.getAddr();
    condOps.insert(cmp);
    condOps.insert(lhs);
    condOps.insert(rhs);
  } else {
    // `it != end`, or in C++20, where libc++'s wrapper has only a defaulted
    // operator==, the rewritten `!(it == end)`.
    mlir::Value c = condOp.getCondition();
    WrapIterOp want = WrapIterOp::NotEqual;
    if (auto un = c.getDefiningOp<cir::UnaryOp>();
        un && un.getKind() == cir::UnaryOpKind::Not) {
      c = un.getInput();
      want = WrapIterOp::Equal;
      condOps.insert(un);
    }
    auto call = c.getDefiningOp<cir::CallOp>();
    std::optional<WrapIterCall> wc =
        call ? classifyWrapIterCall(call) : std::nullopt;
    if (!wc || wc->op != want) {
      why = Reject::CondShape;
      return false;
    }
    if (wc->iterators[1] == iter)
      std::swap(wc->iterators[0], wc->iterators[1]);
    if (wc->iterators[0] != iter) {
      why = Reject::CondShape;
      return false;
    }
    endIter = wc->iterators[1];
    condOps.insert(call);
  }
  for (mlir::Operation &op : cond)
    if (!condOps.contains(&op) && !mlir::isa<cir::ConstantOp>(op)) {
      why = Reject::CondSideEffects;
      return false;
    }
  auto endAlloca = endIter.getDefiningOp<cir::AllocaOp>();
  if (!endAlloca) {
    why = Reject::UnknownIterator;
    return false;
  }
  s.endAlloca = endAlloca;
  s.endStore = findInitStore(endIter, loop);
  if (!s.endStore) {
    why = Reject::BoundNotInvariant;
    return false;
  }
  // The end iterator: written once, before the loop; read only by the
  // condition.
  for (mlir::Operation *user : endIter.getUsers()) {
    if (user == s.endStore.getOperation() || condOps.contains(user) ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
        (isAutoInit(user) && !isInsideOp(user, loop)))
      continue;
    why = Reject::BoundNotInvariant;
    return false;
  }

  // The begin iterator: its reads in the body are element addresses.
  for (mlir::OpOperand &use : iter.getUses()) {
    mlir::Operation *user = use.getOwner();
    if (stepOps.contains(user) || condOps.contains(user) ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
        (isAutoInit(user) && !isInsideOp(user, loop)))
      continue;
    if (auto st = mlir::dyn_cast<cir::StoreOp>(user))
      if (st.getAddr() == iter && !isInsideOp(st, loop))
        continue;
    if (isInsideOp(user, loop) &&
        loop.getBody().isAncestor(user->getParentRegion())) {
      if (auto l = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (!s.wrapIter && !isVolatileOrAtomic(l)) {
          s.ivReads.push_back(l);
          continue;
        }
      } else if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        std::optional<WrapIterCall> wc = classifyWrapIterCall(call);
        if (s.wrapIter && wc && wc->op == WrapIterOp::Deref) {
          s.ivReads.push_back(call);
          continue;
        }
      }
    }
    why = Reject::IVEscapes;
    return false;
  }
  s.initStore = findInitStore(iter, loop);
  if (!s.initStore) {
    why = Reject::IVEscapes;
    return false;
  }
  if (!s.endStore->isBeforeInBlock(loop) ||
      s.endStore->getBlock() != loop->getBlock()) {
    why = Reject::BoundNotInvariant;
    return false;
  }

  // The container behind the range, from begin(X) / end(X).
  auto beginCall = s.initStore.getValue().getDefiningOp<cir::CallOp>();
  auto endCall = s.endStore.getValue().getDefiningOp<cir::CallOp>();
  std::optional<ContainerCall> bc =
      beginCall ? classifyContainerCall(beginCall) : std::nullopt;
  std::optional<ContainerCall> ec =
      endCall ? classifyContainerCall(endCall) : std::nullopt;
  if (bc && ec && bc->member == ContainerMember::Begin &&
      ec->member == ContainerMember::End && bc->family == ec->family) {
    Address bo = decompose(bc->object);
    Address eo = decompose(ec->object);
    auto unchangedBetweenBeginEnd = [&]() {
      if (bc->family == ContainerFamily::Array)
        return true;
      if (beginCall->getBlock() != endCall->getBlock())
        return false;
      mlir::Operation *first =
          beginCall->isBeforeInBlock(endCall) ? beginCall : endCall;
      mlir::Operation *second = first == beginCall ? endCall : beginCall;
      mlir::Value initAddr = s.initStore.getAddr();
      mlir::Value endAddr = s.endStore.getAddr();
      for (mlir::Operation *op = first->getNextNode(); op && op != second;
           op = op->getNextNode()) {
        if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
                      cir::BinOp, cir::CmpOp, cir::GetMemberOp,
                      cir::BaseClassAddrOp, cir::PtrStrideOp,
                      cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
          continue;
        // A `cir.get_global` with memory effects stands for the initializer
        // call that LoweringPrepare puts in front of it.
        if (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(op))
          continue;
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
            ld && !isVolatileOrAtomic(ld))
          continue;
        if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
            st && !isVolatileOrAtomic(st) &&
            (st.getAddr() == initAddr || st.getAddr() == endAddr))
          continue;
        if (auto ms = mlir::dyn_cast<cir::MemSetOp>(op);
            ms && ms->hasAttr("cir.auto_init")) {
          mlir::Value dst = ms.getDst();
          while (auto c = dst.getDefiningOp<cir::CastOp>())
            dst = c.getSrc();
          if (dst == initAddr || dst == endAddr)
            continue;
        }
        return false;
      }
      return true;
    };
    if (bo.sameBase(eo) && bo.offset.valid && eo.offset.valid &&
        !bo.offset.dependsOnAnyLoop() &&
        bo.offset.constant == eo.offset.constant &&
        bo.offset.sameSymbolic(eo.offset) && unchangedBetweenBeginEnd()) {
      s.container = bo;
      s.boundCall = ec;
    }
  }
  return true;
}

void LoopAnalysis::computeConstTripCount(LoopShape &s) {
  mlir::ModuleOp mod = func->getParentOfType<mlir::ModuleOp>();
  if (s.kind == LoopKind::Counted) {
    std::optional<llvm::APSInt> lb = constAPSInt(s.lowerBound);
    std::optional<llvm::APSInt> ub = constAPSInt(s.upperBound);
    if (!ub && s.boundCall && s.boundCall->member == ContainerMember::Size) {
      std::optional<uint64_t> extent;
      if (s.boundCall->family == ContainerFamily::Array)
        extent = getStdArrayExtent(pointeeOf(s.boundCall->object), mod);
      else if (s.boundCall->family == ContainerFamily::Span)
        extent = getStdSpanStaticExtent(pointeeOf(s.boundCall->object), mod);
      if (extent) {
        if (auto ubTy = mlir::dyn_cast<cir::IntType>(s.upperBound.getType());
            ubTy && ubTy.isUnsigned() &&
            llvm::isUIntN(ubTy.getWidth(), *extent))
          ub = llvm::APSInt(llvm::APInt(ubTy.getWidth(), *extent),
                            /*isUnsigned=*/true);
      }
    } else if (!ub) {
      if (auto ubCall = s.upperBound.getDefiningOp<cir::CallOp>()) {
        if (std::optional<uint64_t> extent =
                getStdBitsetSizeExtent(ubCall, mod)) {
          if (auto ubTy = mlir::dyn_cast<cir::IntType>(s.upperBound.getType());
              ubTy && ubTy.isUnsigned() &&
              llvm::isUIntN(ubTy.getWidth(), *extent))
            ub = llvm::APSInt(llvm::APInt(ubTy.getWidth(), *extent),
                              /*isUnsigned=*/true);
        }
      }
    }
    if (!lb || !ub)
      return;
    // Exact arithmetic, two bits wider than any operand, so that no bound,
    // step or sum wraps.
    unsigned w = std::max({lb->getBitWidth(), ub->getBitWidth(), 64u}) + 2;
    llvm::APInt l = lb->extend(w), u = ub->extend(w);
    unsigned ivWidth = s.ivType.getWidth();
    llvm::APInt ivMax = s.ivType.isSigned()
                            ? llvm::APInt::getSignedMaxValue(ivWidth).sext(w)
                            : llvm::APInt::getMaxValue(ivWidth).zext(w);
    if (s.narrowBound && u.sgt(ivMax))
      return;
    if (s.inclusive)
      ++u;
    // `i != n` does not stop at an n below the start.
    if (s.notEqual && u.slt(l))
      return;
    if (u.sle(l)) {
      s.constTripCount = 0;
      return;
    }
    llvm::APInt step(w, s.step, /*isSigned=*/true);
    llvm::APInt trip = (u - l + step - 1).sdiv(step);
    // The step after the last iteration must not wrap the induction
    // variable: an unsigned one would start again below the bound.
    if ((l + trip * step).sgt(ivMax) || !trip.isSignedIntN(64))
      return;
    s.constTripCount = trip.getSExtValue();
    return;
  }
  // std::array<T, N> or fixed-extent std::span<T, N>: begin(X) .. end(X).
  if (s.container && s.boundCall &&
      (s.boundCall->family == ContainerFamily::Array ||
       s.boundCall->family == ContainerFamily::Span)) {
    std::optional<uint64_t> n =
        s.boundCall->family == ContainerFamily::Array
            ? getStdArrayExtent(pointeeOf(s.boundCall->object), mod)
            : getStdSpanStaticExtent(pointeeOf(s.boundCall->object), mod);
    if (n && *n <= (uint64_t)std::numeric_limits<int64_t>::max())
      s.constTripCount = *n;
    return;
  }
  // C arrays: decay(a) .. ptr_stride(decay(a), N).
  mlir::Value b = s.initStore.getValue();
  mlir::Value e = s.endStore.getValue();
  auto ps = e.getDefiningOp<cir::PtrStrideOp>();
  if (!ps)
    return;
  std::optional<int64_t> n = constInt(ps.getStride());
  if (!n || *n < 0)
    return;
  auto sameDecay = [&](mlir::Value x, mlir::Value y) {
    if (x == y)
      return true;
    auto cx = x.getDefiningOp<cir::CastOp>();
    auto cy = y.getDefiningOp<cir::CastOp>();
    if (!cx || !cy || cx.getKind() != cir::CastKind::array_to_ptrdecay ||
        cy.getKind() != cir::CastKind::array_to_ptrdecay)
      return false;
    if (cx.getSrc() == cy.getSrc())
      return true;
    // The same array named twice, for example through the range-for's
    // reference local: compare where the two names point.
    Address ax = decompose(cx.getSrc()), ay = decompose(cy.getSrc());
    return ax.sameBase(ay) && ax.offset.valid && ay.offset.valid &&
           !ax.offset.dependsOnAnyLoop() &&
           ax.offset.constant == ay.offset.constant &&
           ax.offset.sameSymbolic(ay.offset);
  };
  if (sameDecay(ps.getBase(), b)) {
    s.constTripCount = *n;
    if (auto c = b.getDefiningOp<cir::CastOp>())
      if (c.getKind() == cir::CastKind::array_to_ptrdecay)
        s.container = decompose(c.getSrc());
  }
}

void LoopAnalysis::recognizeAll(
    llvm::DenseMap<mlir::Operation *, Reject> *rejects) {
  llvm::SmallVector<cir::ForOp> loops;
  func.walk<mlir::WalkOrder::PreOrder>(
      [&](cir::ForOp l) { loops.push_back(l); });
  for (cir::ForOp l : loops) {
    Reject why;
    if (!recognize(l, why) && rejects)
      (*rejects)[l.getOperation()] = why;
  }
}

llvm::SmallVector<AppendPerIteration>
LoopAnalysis::appendsPerIteration(const LoopShape &s) {
  llvm::SmallVector<AppendPerIteration> out;
  cir::ForOp loop = s.loop;
  Reject exits;
  if (!checkControlFlow(loop, exits))
    return out;
  // Every append call in the body, and whether it runs in every iteration.
  llvm::SmallVector<std::pair<cir::CallOp, bool>> appends;
  std::function<void(mlir::Region &, bool)> scan = [&](mlir::Region &r,
                                                       bool always) {
    for (mlir::Block &b : r)
      for (mlir::Operation &op : b) {
        if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
          mlir::Value obj;
          if (isVectorAppendCall(call, obj))
            appends.push_back({call, always});
        }
        for (mlir::Region &nested : op.getRegions()) {
          // A scope runs its body whenever it runs, and so do a try its try
          // region and a cleanup scope its body; handlers and cleanups run
          // only on unwind.
          bool first = &nested == &op.getRegion(0);
          bool inner =
              always &&
              (mlir::isa<cir::ScopeOp>(op) ||
               (first && mlir::isa<cir::TryOp, cir::CleanupScopeOp>(op)));
          scan(nested, inner);
        }
      }
  };
  scan(loop.getBody(), true);
  for (auto &[call, always] : appends) {
    if (!always)
      continue;
    mlir::Value objPtr;
    isVectorAppendCall(call, objPtr);
    Address obj = decompose(objPtr);
    if (obj.kind == BaseKind::Unknown || !obj.offset.valid ||
        obj.offset.dependsOnAnyLoop() || obj.offset.symbol)
      continue;
    unsigned same = 0;
    bool unknownOther = false;
    for (auto &[other, unused] : appends) {
      mlir::Value otherPtr;
      isVectorAppendCall(other, otherPtr);
      Address o = decompose(otherPtr);
      if (o.kind == BaseKind::Unknown)
        unknownOther = true;
      else if (o.sameBase(obj) && o.offset.valid &&
               o.offset.constant == obj.offset.constant &&
               o.offset.sameSymbolic(obj.offset) &&
               !o.offset.dependsOnAnyLoop())
        ++same;
    }
    if (same == 1 && !unknownOther)
      out.push_back({obj, call});
  }
  return out;
}

std::optional<LoopShape> LoopAnalysis::recognize(cir::ForOp loop, Reject &why) {
  why = Reject::None;
  bool inPlaceOnly = false;
  if (!checkControlFlow(loop, why)) {
    if (!allowInPlace || (why != Reject::Break && why != Reject::Return &&
                          why != Reject::Continue))
      return std::nullopt;
    inPlaceOnly = true;
    why = Reject::None;
  }
  LoopShape s;
  s.loop = loop;
  s.inPlaceOnly = inPlaceOnly;
  Reject countedWhy = Reject::None;
  bool ok = recognizeCounted(loop, s, countedWhy);
  if (!ok) {
    LoopShape r;
    r.loop = loop;
    Reject rangeWhy = Reject::None;
    r.inPlaceOnly = inPlaceOnly;
    if (recognizePointerRange(loop, r, rangeWhy)) {
      s = std::move(r);
      ok = true;
    } else {
      // Report the more specific of the two failures.
      why = countedWhy == Reject::StepShape ? rangeWhy : countedWhy;
      return std::nullopt;
    }
  }
  // Register before computing facts, so the analysis of the bound sees the
  // induction variables of this loop and of the loops around it.
  shapes[loop.getOperation()] = s;
  LoopShape &reg = shapes[loop.getOperation()];

  if (reg.kind == LoopKind::Counted && !reg.boundOps.empty()) {
    LoopEffects eff = effectsOf(loop);
    llvm::SmallVector<mlir::Operation *> hoist;
    Reject bw = Reject::None;
    if (!isInvariant(reg.upperBound, loop, eff, hoist, bw)) {
      why = bw == Reject::None ? Reject::BoundNotInvariant : bw;
      shapes.erase(loop.getOperation());
      return std::nullopt;
    }
    reg.boundOps.assign(hoist.begin(), hoist.end());
    sortInBlock(reg.boundOps);
  }
  // A bound that is a container's size(), read in the condition or before
  // the loop. Users check that the header stays unchanged where they need
  // the size to hold.
  if (reg.kind == LoopKind::Counted) {
    mlir::Value b = reg.upperBound;
    if (auto c = b.getDefiningOp<cir::CastOp>())
      if (reg.narrowBound && c.getKind() == cir::CastKind::integral)
        b = c.getSrc();
    if (auto call = b.getDefiningOp<cir::CallOp>())
      if (auto cc = classifyContainerCall(call))
        if (cc->member == ContainerMember::Size) {
          reg.container = decompose(cc->object);
          reg.boundCall = cc;
        }
  }
  computeConstTripCount(reg);
  return reg;
}

//===----------------------------------------------------------------------===//
// Addresses
//===----------------------------------------------------------------------===//

Affine LoopAnalysis::affineOf(mlir::Value v) {
  if (std::optional<int64_t> c = constInt(v))
    return Affine::constantOf(*c);
  mlir::Operation *def = v.getDefiningOp();
  if (!def) {
    Affine a = Affine::constantOf(0);
    a.symbol = v;
    a.symbolCoeff = 1;
    return a;
  }
  if (auto l = mlir::dyn_cast<cir::LoadOp>(def)) {
    for (auto &[loopOp, s] : shapes)
      if (s.kind == LoopKind::Counted &&
          s.ivAlloca.getResult() == l.getAddr() && isInsideOp(l, loopOp)) {
        Affine a = Affine::constantOf(0);
        a.terms.push_back({loopOp, 1});
        return a;
      }
  }
  if (auto c = mlir::dyn_cast<cir::CastOp>(def)) {
    if (c.getKind() == cir::CastKind::integral) {
      auto from = mlir::dyn_cast<cir::IntType>(c.getSrc().getType());
      auto to = mlir::dyn_cast<cir::IntType>(c.getType());
      if (from && to && to.getWidth() >= from.getWidth()) {
        Affine inner = affineOf(c.getSrc());
        // A signed source extends its value; an unsigned one is exact when
        // it is an induction variable, which never wraps inside the loop.
        if (from.isSigned() || to.getWidth() == from.getWidth() ||
            (inner.valid && inner.constant >= 0 && !inner.symbol &&
             inner.terms.size() <= 1 &&
             (inner.terms.empty() || inner.terms[0].second == 1)))
          return inner;
      }
    }
  }
  if (auto b = mlir::dyn_cast<cir::BinOp>(def)) {
    switch (b.getKind()) {
    case cir::BinOpKind::Add:
      return add(affineOf(b.getLhs()), affineOf(b.getRhs()));
    case cir::BinOpKind::Sub:
      return add(affineOf(b.getLhs()), affineOf(b.getRhs()), -1);
    case cir::BinOpKind::Mul:
      if (std::optional<int64_t> c = constInt(b.getRhs()))
        return scale(affineOf(b.getLhs()), *c);
      if (std::optional<int64_t> c = constInt(b.getLhs()))
        return scale(affineOf(b.getRhs()), *c);
      break;
    default:
      break;
    }
  }
  // A value no recognized loop computes: one symbol.
  bool inLoop = false;
  for (auto &[loopOp, s] : shapes)
    if (isInsideOp(def, loopOp)) {
      inLoop = true;
      break;
    }
  if (!inLoop) {
    Affine a = Affine::constantOf(0);
    a.symbol = v;
    a.symbolCoeff = 1;
    return a;
  }
  return Affine::invalid();
}

/// When `addr` is the address of a vector's `__begin_` member (through
/// `getVectorBeginPath`), the vector's address.
static mlir::Value vectorOfBeginAddress(mlir::Value addr,
                                        mlir::ModuleOp mod = {}) {
  llvm::SmallVector<unsigned, 4> idx;
  mlir::Value v = addr;
  for (unsigned depth = 0; depth < 4; ++depth) {
    auto gm = v.getDefiningOp<cir::GetMemberOp>();
    if (!gm)
      return {};
    idx.insert(idx.begin(), gm.getIndex());
    v = gm.getAddr();
    llvm::SmallVector<unsigned, 4> path = getVectorBeginPath(pointeeOf(v), mod);
    if (!path.empty())
      return path == idx ? v : mlir::Value();
  }
  return {};
}

thread_local CalleeFacts *LoopAnalysis::calleeFacts = nullptr;

namespace {
/// A local whose address is only loaded from and stored to.
bool isPlainLocal(cir::AllocaOp a) {
  if (a.getDynAllocSize())
    return false;
  for (mlir::OpOperand &use : a->getUses()) {
    mlir::Operation *user = use.getOwner();
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return false;
      continue;
    }
    auto st = mlir::dyn_cast<cir::StoreOp>(user);
    if (!st || st.getAddr() != a.getResult() || st.getIsVolatile() ||
        st.getMemOrder())
      return false;
  }
  return true;
}

/// The value stored into `local` by its one store, when that store is under
/// no condition or loop; null otherwise.
mlir::Value onceStoredValue(cir::AllocaOp local) {
  cir::StoreOp store;
  for (mlir::Operation *user : local->getUsers())
    if (auto st = mlir::dyn_cast<cir::StoreOp>(user)) {
      if (store)
        return {};
      store = st;
    }
  if (!store)
    return {};
  for (mlir::Operation *p = store->getParentOp();
       p && !mlir::isa<cir::FuncOp>(p); p = p->getParentOp())
    if (!mlir::isa<cir::ScopeOp>(p))
      return {};
  return store.getValue();
}

/// True if `f` runs the body the module holds and that body loads and stores
/// only its own plain locals, makes no call and cannot trap.
bool hasMemoryFreeBody(cir::FuncOp f) {
  if (f.isDeclaration() || f.getFunctionType().isVarArg())
    return false;
  switch (f.getLinkage()) {
  case cir::GlobalLinkageKind::InternalLinkage:
  case cir::GlobalLinkageKind::PrivateLinkage:
  case cir::GlobalLinkageKind::LinkOnceODRLinkage:
  case cir::GlobalLinkageKind::WeakODRLinkage:
    break;
  case cir::GlobalLinkageKind::ExternalLinkage:
    if (!f.getDsoLocal() &&
        f.getGlobalVisibilityAttr().getValue() != cir::VisibilityKind::Hidden)
      return false;
    break;
  default:
    return false;
  }
  unsigned ops = 0;
  bool ok = true;
  f.getBody().walk([&](mlir::Operation *op) {
    if (++ops > 40) {
      ok = false;
      return mlir::WalkResult::interrupt();
    }
    if (auto a = mlir::dyn_cast<cir::AllocaOp>(op)) {
      ok = isPlainLocal(a);
    } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      // A volatile or atomic access is one the analysis cannot see into.
      ok = ld.getAddr().getDefiningOp<cir::AllocaOp>() && !ld.getIsVolatile() &&
           !ld.getMemOrder();
    } else if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
      ok = st.getAddr().getDefiningOp<cir::AllocaOp>() && !st.getIsVolatile() &&
           !st.getMemOrder();
    } else if (auto b = mlir::dyn_cast<cir::BinOp>(op)) {
      ok = b.getKind() != cir::BinOpKind::Div &&
           b.getKind() != cir::BinOpKind::Rem;
    } else if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op)) {
      ok = !g.getTls();
    } else {
      ok = mlir::isa<cir::ConstantOp, cir::UnaryOp, cir::CastOp, cir::CmpOp,
                     cir::SelectOp, cir::GetMemberOp, cir::GetElementOp,
                     cir::PtrStrideOp, cir::ScopeOp, cir::YieldOp,
                     cir::ReturnOp, cir::TernaryOp>(op);
    }
    return ok ? mlir::WalkResult::advance() : mlir::WalkResult::interrupt();
  });
  return ok;
}
} // namespace

cir::FuncOp LoopAnalysis::memoryFreeCallee(cir::CallOp call) {
  if (!calleeFacts || !call.getCallee())
    return {};
  auto callee = calleeFacts->tables.lookupNearestSymbolFrom<cir::FuncOp>(
      call, call.getCalleeAttr());
  if (!callee)
    return {};
  auto [it, inserted] = calleeFacts->memoryFree.try_emplace(callee, false);
  if (inserted)
    it->second = hasMemoryFreeBody(callee);
  return it->second ? callee : cir::FuncOp();
}

std::optional<Address> LoopAnalysis::decomposeCall(cir::CallOp call) {
  cir::FuncOp f = memoryFreeCallee(call);
  if (!f)
    return std::nullopt;
  mlir::Block &entry = f.getBody().front();
  auto ret = mlir::dyn_cast<cir::ReturnOp>(entry.getTerminator());
  if (!ret || ret.getNumOperands() != 1 ||
      !mlir::isa<cir::PointerType>(ret.getOperand(0).getType()))
    return std::nullopt;
  // Through the callee's once-stored locals (parameter slots, the return
  // slot) to the value they hold.
  auto forward = [](mlir::Value v) -> mlir::Value {
    for (unsigned depth = 0; depth < 8; ++depth) {
      auto ld = v.getDefiningOp<cir::LoadOp>();
      if (!ld)
        return v;
      auto local = ld.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!local)
        return {};
      v = onceStoredValue(local);
      if (!v)
        return {};
    }
    return {};
  };
  auto argumentFor = [&](mlir::Value v) -> mlir::Value {
    auto arg = mlir::dyn_cast<mlir::BlockArgument>(v);
    if (!arg || arg.getOwner() != &entry ||
        arg.getArgNumber() >= call.getArgOperands().size())
      return {};
    return call.getArgOperands()[arg.getArgNumber()];
  };
  std::function<Affine(mlir::Value)> affineIn = [&](mlir::Value v) -> Affine {
    v = forward(v);
    if (!v)
      return Affine::invalid();
    if (mlir::Value a = argumentFor(v))
      return affineOf(a);
    if (std::optional<int64_t> c = constInt(v))
      return Affine::constantOf(*c);
    mlir::Operation *def = v.getDefiningOp();
    if (auto c = mlir::dyn_cast_if_present<cir::CastOp>(def)) {
      auto from = mlir::dyn_cast<cir::IntType>(c.getSrc().getType());
      auto to = mlir::dyn_cast<cir::IntType>(c.getType());
      if (c.getKind() == cir::CastKind::integral && from && to &&
          (to.getWidth() == from.getWidth() ||
           (from.isSigned() && to.getWidth() > from.getWidth())))
        return affineIn(c.getSrc());
      return Affine::invalid();
    }
    if (auto b = mlir::dyn_cast_if_present<cir::BinOp>(def)) {
      switch (b.getKind()) {
      case cir::BinOpKind::Add:
        return add(affineIn(b.getLhs()), affineIn(b.getRhs()));
      case cir::BinOpKind::Sub:
        return add(affineIn(b.getLhs()), affineIn(b.getRhs()), -1);
      case cir::BinOpKind::Mul: {
        auto constOperand = [&](mlir::Value x) -> std::optional<int64_t> {
          mlir::Value f = forward(x);
          return f ? constInt(f) : std::nullopt;
        };
        if (std::optional<int64_t> c = constOperand(b.getRhs()))
          return scale(affineIn(b.getLhs()), *c);
        if (std::optional<int64_t> c = constOperand(b.getLhs()))
          return scale(affineIn(b.getRhs()), *c);
        break;
      }
      default:
        break;
      }
    }
    return Affine::invalid();
  };
  std::function<std::optional<Address>(mlir::Value)> addressIn =
      [&](mlir::Value p) -> std::optional<Address> {
    p = forward(p);
    if (!p)
      return std::nullopt;
    if (mlir::Value a = argumentFor(p))
      return decompose(a);
    mlir::Operation *def = p.getDefiningOp();
    if (auto gm = mlir::dyn_cast_if_present<cir::GetMemberOp>(def)) {
      std::optional<Address> base = addressIn(gm.getAddr());
      auto rec = mlir::dyn_cast<cir::RecordType>(pointeeOf(gm.getAddr()));
      if (!base || !rec || rec.isIncomplete())
        return std::nullopt;
      int64_t off = rec.isUnion() ? 0 : rec.getElementOffset(dl, gm.getIndex());
      base->offset = add(base->offset, Affine::constantOf(off));
      if (!getContainerFamily(rec, func->getParentOfType<mlir::ModuleOp>()) &&
          !base->memberOf)
        base->memberOf = rec;
      return base;
    }
    if (auto ge = mlir::dyn_cast_if_present<cir::GetElementOp>(def)) {
      std::optional<Address> base = addressIn(ge.getBase());
      auto arr = mlir::dyn_cast<cir::ArrayType>(pointeeOf(ge.getBase()));
      if (!base || !arr)
        return std::nullopt;
      Affine idx = affineIn(ge.getIndex());
      base->offset = add(base->offset, idx, typeSize(arr.getElementType()));
      if (idx.valid && arr.getSize())
        base->subscripts.push_back({idx, arr.getSize()});
      return base;
    }
    if (auto ps = mlir::dyn_cast_if_present<cir::PtrStrideOp>(def)) {
      std::optional<Address> base = addressIn(ps.getBase());
      uint64_t sz = typeSize(pointeeOf(ps.getBase()));
      if (!base || !sz)
        return std::nullopt;
      base->offset = add(base->offset, affineIn(ps.getStride()), sz);
      return base;
    }
    if (auto c = mlir::dyn_cast_if_present<cir::CastOp>(def)) {
      if (c.getKind() == cir::CastKind::array_to_ptrdecay ||
          c.getKind() == cir::CastKind::bitcast)
        return addressIn(c.getSrc());
      return std::nullopt;
    }
    if (auto g = mlir::dyn_cast_if_present<cir::GetGlobalOp>(def)) {
      Address a;
      a.offset = Affine::constantOf(0);
      a.kind = BaseKind::Global;
      a.global = g.getNameAttr().getAttr();
      return a;
    }
    return std::nullopt;
  };
  return addressIn(ret.getOperand(0));
}

Address LoopAnalysis::decompose(mlir::Value p) {
  Address a;
  a.offset = Affine::constantOf(0);
  mlir::Operation *def = p.getDefiningOp();
  if (!def) {
    a.kind = BaseKind::Pointer;
    a.root = p;
    return a;
  }
  if (mlir::isa<cir::AllocaOp>(def)) {
    a.kind = BaseKind::Local;
    a.root = p;
    return a;
  }
  if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(def)) {
    if (g.getTls())
      return Address();
    a.kind = BaseKind::Global;
    a.global = g.getNameAttr().getAttr();
    return a;
  }
  if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(def)) {
    Address base = decompose(gm.getAddr());
    auto rec = mlir::dyn_cast<cir::RecordType>(pointeeOf(gm.getAddr()));
    if (!rec || rec.isIncomplete())
      return Address();
    int64_t off = rec.isUnion() ? 0 : rec.getElementOffset(dl, gm.getIndex());
    base.offset = add(base.offset, Affine::constantOf(off));
    if (!getContainerFamily(rec, func->getParentOfType<mlir::ModuleOp>()) &&
        !base.memberOf)
      base.memberOf = rec;
    return base;
  }
  if (auto ge = mlir::dyn_cast<cir::GetElementOp>(def)) {
    Address base = decompose(ge.getBase());
    auto arr = mlir::dyn_cast<cir::ArrayType>(pointeeOf(ge.getBase()));
    if (!arr)
      return Address();
    Affine idx = affineOf(ge.getIndex());
    base.offset = add(base.offset, idx, typeSize(arr.getElementType()));
    if (idx.valid && arr.getSize())
      base.subscripts.push_back({idx, arr.getSize()});
    return base;
  }
  if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
    Address base = decompose(ps.getBase());
    uint64_t sz = typeSize(pointeeOf(ps.getBase()));
    if (!sz)
      return Address();
    base.offset = add(base.offset, affineOf(ps.getStride()), sz);
    return base;
  }
  if (auto c = mlir::dyn_cast<cir::CastOp>(def)) {
    if (c.getKind() == cir::CastKind::array_to_ptrdecay ||
        c.getKind() == cir::CastKind::bitcast)
      return decompose(c.getSrc());
    return Address();
  }
  if (auto aa = mlir::dyn_cast<cir::AssumeAlignedOp>(def))
    return decompose(aa.getPointer());
  if (auto call = mlir::dyn_cast<cir::CallOp>(def))
    if (std::optional<Address> returned = decomposeCall(call))
      return *returned;
  mlir::Value iterAlloca;
  if (const LoopShape *cs = shapeReading(def, iterAlloca)) {
    // The current element of a recognized range: begin + iv.
    LoopShape *s = const_cast<LoopShape *>(cs);
    Address base = decompose(s->initStore.getValue());
    if (s->wrapIter) {
      auto call = s->initStore.getValue().getDefiningOp<cir::CallOp>();
      std::optional<ContainerCall> cc =
          call ? classifyContainerCall(call) : std::nullopt;
      if (cc && cc->member == ContainerMember::Begin)
        base = elementBaseOf(*cc);
      else
        return Address();
    }
    uint64_t sz = typeSize(s->elementPtrType.getPointee());
    if (!sz)
      return Address();
    Affine iv = Affine::constantOf(0);
    iv.terms.push_back({s->loop.getOperation(), 1});
    base.offset = add(base.offset, iv, sz);
    return base;
  }
  if (auto l = mlir::dyn_cast<cir::LoadOp>(def)) {
    // A reference or pointer local written once, before this read: the read
    // returns the stored value (`for (auto &x : v)` binds x this way). Not
    // when that value was read from a local that may hold another value by
    // now: a pointer read from a local stands for what the local holds in
    // the loop, and `auto &first = *cur; cur = &big;` leaves first with what
    // cur held before.
    if (mlir::Value stored = singleStoredValue(l)) {
      if (!readsRewrittenLocal(stored, dom))
        return decompose(stored);
      // A raw-pointer range-for (`for (auto &x : c)` on C arrays, `std::array`,
      // `std::span`, and `folly::fbvector`) binds `x` to a load of the loop's
      // pointer iterator. The iterator is stepped by the loop, so
      // `readsRewrittenLocal` rejects it even though `x` is local to the loop
      // body and `stored` is the exact per-iteration `begin + iv * sizeof(T)`
      // address.
      mlir::Value ivAlloca;
      if (const LoopShape *cs =
              shapeReading(stored.getDefiningOp(), ivAlloca)) {
        auto alloca = l.getAddr().getDefiningOp<cir::AllocaOp>();
        cir::StoreOp initStore = cs->initStore;
        if (alloca && cs->kind == LoopKind::PointerRange &&
            cir::ForOp(cs->loop).getBody().isAncestor(
                alloca->getParentRegion()) &&
            !readsRewrittenLocal(initStore.getValue(), dom))
          return decompose(stored);
      }
    }
    // The pointer inside a wrapper iterator that begin(X) initialized, while
    // the iterator has not moved: its local is stored once, by begin(), and
    // otherwise only read through that pointer. An increment is a call given
    // the iterator, or, inlined, a store to the pointer.
    if (auto gm = l.getAddr().getDefiningOp<cir::GetMemberOp>())
      if (auto it = gm.getAddr().getDefiningOp<cir::AllocaOp>())
        if (gm.getIndex() == 0 && isWrapIterType(it.getAllocaType(), nullptr)) {
          cir::StoreOp only;
          bool ok = true;
          for (mlir::Operation *u : it.getResult().getUsers()) {
            if (isAutoInit(u) ||
                mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
              continue;
            if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
              if (only || st.getAddr() != it.getResult())
                ok = false;
              only = st;
              continue;
            }
            auto member = mlir::dyn_cast<cir::GetMemberOp>(u);
            if (!member || member.getIndex() != 0 ||
                !llvm::all_of(member.getResult().getUsers(),
                              [](mlir::Operation *r) {
                                return mlir::isa<cir::LoadOp>(r);
                              }))
              ok = false;
          }
          if (ok && only &&
              dom.properlyDominates(only.getOperation(), l.getOperation()))
            if (auto call = only.getValue().getDefiningOp<cir::CallOp>())
              if (auto cc = classifyContainerCall(call))
                if (cc->member == ContainerMember::Begin &&
                    !readsRewrittenLocal(cc->object, dom))
                  return elementBaseOf(*cc);
        }
    // A vector's data pointer, read from its `__begin_` member.
    mlir::ModuleOp mod = func->getParentOfType<mlir::ModuleOp>();
    if (mlir::Value vec = vectorOfBeginAddress(l.getAddr(), mod)) {
      std::optional<ContainerFamily> fam =
          getContainerFamily(pointeeOf(vec), mod);
      if (fam && isVectorFamily(*fam)) {
        Address buf;
        buf.kind = BaseKind::ContainerBuffer;
        buf.family = *fam;
        buf.object = std::make_shared<Address>(decompose(vec));
        buf.offset = Affine::constantOf(0);
        buf.elementType = pointeeOf(l.getResult());
        return buf;
      }
    }
    // A pointer read from a local: the same pointer while the local is not
    // written (checked where it matters).
    if (l.getAddr().getDefiningOp<cir::AllocaOp>() &&
        mlir::isa<cir::PointerType>(l.getType())) {
      a.kind = BaseKind::Pointer;
      a.root = l.getAddr();
      return a;
    }
    // A pointer loaded once outside every loop and unstructured CFG (e.g. a
    // hoisted `std::span` / `cuda::std::span` / `folly::Range` data pointer
    // from `transformBounds`, or a struct-member pointer loaded before a loop):
    // the SSA result itself holds one fixed address for every iteration of
    // every loop it dominates. Distinct `cir.load` ops produce distinct SSA
    // roots (`sameBase == false`), so two loads across a mutation remain
    // conservatively aliased.
    if (mlir::isa<cir::PointerType>(l.getType())) {
      bool outsideLoops = true;
      for (mlir::Operation *cur = l.getOperation();
           cur && cur != func.getOperation(); cur = cur->getParentOp()) {
        mlir::Region *reg = cur->getParentRegion();
        mlir::Operation *parent = cur->getParentOp();
        if (!reg || !reg->hasOneBlock()) {
          outsideLoops = false;
          break;
        }
        if (parent != func.getOperation() &&
            !mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp, cir::SwitchOp,
                       cir::CaseOp, cir::TryOp, cir::CleanupScopeOp>(parent)) {
          outsideLoops = false;
          break;
        }
      }
      if (outsideLoops) {
        bool unstructured = false;
        func.walk([&](mlir::Operation *op) {
          if (mlir::isa<cir::LabelOp, cir::GotoOp, cir::IndirectBrOp,
                        cir::InlineAsmGotoOp, cir::AwaitOp, cir::EhSetjmpOp>(
                  op)) {
            unstructured = true;
            return mlir::WalkResult::interrupt();
          }
          return mlir::WalkResult::advance();
        });
        if (!unstructured) {
          a.kind = BaseKind::Pointer;
          a.root = l.getResult();
          return a;
        }
      }
    }
    return Address();
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    if (std::optional<ContainerCall> cc = classifyContainerCall(call)) {
      if (cc->member == ContainerMember::Data ||
          cc->member == ContainerMember::Begin) {
        if (!mlir::isa<cir::PointerType>(call.getResult().getType()))
          return Address();
        return elementBaseOf(*cc);
      }
      if (cc->member == ContainerMember::Index) {
        Address base = elementBaseOf(*cc);
        uint64_t sz = typeSize(pointeeOf(call.getResult()));
        if (!sz)
          return Address();
        base.offset = add(
            base.offset, affineOf(call.getArgOperands()[cc->indexOperand]), sz);
        return base;
      }
    }
  }
  return Address();
}

/// `v` is computed from a load of a local that may hold another value at a
/// later read: a local stored in more than one place, stored once but not
/// before that load (the store may run again after it, in a loop), or whose
/// address goes elsewhere.
static bool readsRewrittenLocal(mlir::Value v, mlir::DominanceInfo &dom,
                                unsigned depth) {
  if (depth > 8)
    return true;
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return false;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def))
    if (auto local = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
      cir::StoreOp only;
      for (mlir::Operation *u : local.getResult().getUsers()) {
        if (isAutoInit(u) ||
            mlir::isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
          continue;
        auto st = mlir::dyn_cast<cir::StoreOp>(u);
        if (!st || st.getAddr() != local.getResult() || only)
          return true;
        only = st;
      }
      return only &&
             !dom.properlyDominates(only.getOperation(), ld.getOperation());
    }
  for (mlir::Value o : def->getOperands())
    if (readsRewrittenLocal(o, dom, depth + 1))
      return true;
  return false;
}

mlir::Value LoopAnalysis::singleStoredValue(cir::LoadOp load) {
  auto alloca = load.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!alloca || isVolatileOrAtomic(load) ||
      !mlir::isa<cir::PointerType>(load.getType()))
    return {};
  cir::StoreOp only;
  for (mlir::OpOperand &use : alloca.getResult().getUses()) {
    mlir::Operation *u = use.getOwner();
    if (isAutoInit(u))
      continue;
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != alloca.getResult() || only || isVolatileOrAtomic(st))
        return {};
      only = st;
      continue;
    }
    if (mlir::isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    return {};
  }
  if (!only || !dom.properlyDominates(only.getOperation(), load.getOperation()))
    return {};
  return only.getValue();
}

/// The element type of a vector or string: the pointee of its `__begin_`
/// member.
static mlir::Type containerElementType(const ContainerCall &cc,
                                       mlir::ModuleOp mod = {}) {
  mlir::Type t = pointeeOf(cc.object);
  llvm::SmallVector<unsigned, 4> path = getVectorBeginPath(t, mod);
  if (path.empty())
    path = {0};
  for (unsigned i : path) {
    auto rec = mlir::dyn_cast_or_null<cir::RecordType>(t);
    if (!rec || rec.isIncomplete() || rec.getNumElements() <= i)
      return {};
    t = rec.getMembers()[i];
  }
  if (auto p = mlir::dyn_cast<cir::PointerType>(t))
    return p.getPointee();
  return {};
}

Address LoopAnalysis::elementBaseOf(const ContainerCall &cc) {
  Address object = decompose(cc.object);
  if (cc.family == ContainerFamily::Array)
    return object; // Elements are the object's own bytes, at offset 0.
  Address a;
  a.offset = Affine::constantOf(0);
  if (cc.family == ContainerFamily::Span)
    return Address(); // A span does not own its elements.
  a.kind = BaseKind::ContainerBuffer;
  a.family = cc.family;
  a.object = std::make_shared<Address>(object);
  a.elementType =
      containerElementType(cc, func->getParentOfType<mlir::ModuleOp>());
  return a;
}

//===----------------------------------------------------------------------===//
// Effects and aliasing
//===----------------------------------------------------------------------===//

/// Pure, deterministic, non-convergent, non-trapping, register-only LLVM
/// intrinsics that read and write no memory. Excludes time/preemption-varying
/// registers (`clock*`, `globaltimer`, `warpid`, `smid`, `rdtsc`, `rdrand`),
/// convergent/synchronizing ops (`barrier*`, `shfl*`, `vote*`, `mfence`), and
/// True when `v` is a constant boolean `false` (or integer `0`), used to guard
/// `llvm.abs`/`llvm.ctlz`/`llvm.cttz`'s poison-on-min/zero flag before 0-trip
/// speculative LICM.
static bool isConstantFalseFlag(mlir::Value v) {
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return false;
  if (auto b = mlir::dyn_cast<cir::BoolAttr>(c.getValue()))
    return !b.getValue();
  if (auto i = mlir::dyn_cast<cir::IntAttr>(c.getValue()))
    return i.getValue().isZero();
  return false;
}

static bool isPureIntrinsicScalarType(mlir::Type t) {
  return mlir::isa<cir::IntType, cir::BoolType, cir::SingleType,
                   cir::DoubleType, cir::FP16Type, cir::BF16Type,
                   cir::LongDoubleType>(t);
}

static bool isPureIntrinsicScalarOrVecType(mlir::Type t) {
  if (isPureIntrinsicScalarType(t))
    return true;
  if (auto vec = mlir::dyn_cast<cir::VectorType>(t))
    return isPureIntrinsicScalarType(vec.getElementType());
  return false;
}

static bool hasFloatElementType(mlir::Type t) {
  if (auto vec = mlir::dyn_cast<cir::VectorType>(t))
    t = vec.getElementType();
  return mlir::isa<cir::SingleType, cir::DoubleType, cir::FP16Type,
                   cir::BF16Type, cir::LongDoubleType>(t);
}

/// True when `op` is a pure, non-convergent, zero-poison scalar/vector
/// `cir.call_llvm_intrinsic` safe to speculate before a potentially 0-trip
/// loop. Rejects pointer/aggregate operands or results, constrained FP
/// (`strictfp`), sync/barrier/shuffle intrinsics, and `abs`/`ctlz`/`cttz`
/// with a non-false poison flag.
bool cir::loopopt::isPureLLVMIntrinsic(mlir::Operation *op) {
  auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op);
  if (!intr || intr->getNumResults() == 0 || hasStrictFPConstraints(intr))
    return false;
  if (!llvm::all_of(intr->getOperandTypes(), isPureIntrinsicScalarOrVecType) ||
      !llvm::all_of(intr->getResultTypes(), isPureIntrinsicScalarOrVecType))
    return false;
  bool usesFP = llvm::any_of(intr->getOperandTypes(), hasFloatElementType) ||
                llvm::any_of(intr->getResultTypes(), hasFloatElementType);
  if (usesFP && hasStrictFPFuncAttr(intr->getParentOfType<cir::FuncOp>()))
    return false;
  llvm::StringRef name = intr.getIntrinsicName();
  if (name == "abs" || name == "ctlz" || name == "cttz" ||
      name.starts_with("abs.") || name.starts_with("ctlz.") ||
      name.starts_with("cttz.")) {
    return intr->getNumOperands() >= 2 &&
           isConstantFalseFlag(intr->getOperand(1));
  }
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
  bool fastPath =
      llvm::StringSwitch<bool>(name)
          .Cases({"nvvm.read.ptx.sreg.tid.x",
                  "nvvm.read.ptx.sreg.tid.y",
                  "nvvm.read.ptx.sreg.tid.z",
                  "nvvm.read.ptx.sreg.ntid.x",
                  "nvvm.read.ptx.sreg.ntid.y",
                  "nvvm.read.ptx.sreg.ntid.z",
                  "nvvm.read.ptx.sreg.ctaid.x",
                  "nvvm.read.ptx.sreg.ctaid.y",
                  "nvvm.read.ptx.sreg.ctaid.z",
                  "nvvm.read.ptx.sreg.nctaid.x",
                  "nvvm.read.ptx.sreg.nctaid.y",
                  "nvvm.read.ptx.sreg.nctaid.z",
                  "nvvm.read.ptx.sreg.warpsize",
                  "nvvm.read.ptx.sreg.laneid",
                  "nvvm.read.ptx.sreg.lanemask.eq",
                  "nvvm.read.ptx.sreg.lanemask.lt",
                  "nvvm.read.ptx.sreg.lanemask.le",
                  "nvvm.read.ptx.sreg.lanemask.gt",
                  "nvvm.read.ptx.sreg.lanemask.ge",
                  "nvvm.read.ptx.sreg.clusterid.x",
                  "nvvm.read.ptx.sreg.clusterid.y",
                  "nvvm.read.ptx.sreg.clusterid.z",
                  "nvvm.read.ptx.sreg.nclusterid.x",
                  "nvvm.read.ptx.sreg.nclusterid.y",
                  "nvvm.read.ptx.sreg.nclusterid.z",
                  "nvvm.read.ptx.sreg.cluster.ctaid.x",
                  "nvvm.read.ptx.sreg.cluster.ctaid.y",
                  "nvvm.read.ptx.sreg.cluster.ctaid.z",
                  "nvvm.read.ptx.sreg.cluster.nctaid.x",
                  "nvvm.read.ptx.sreg.cluster.nctaid.y",
                  "nvvm.read.ptx.sreg.cluster.nctaid.z",
                  "nvvm.read.ptx.sreg.cluster.ctarank",
                  "nvvm.read.ptx.sreg.cluster.nctarank"},
                 true)
          .Cases({"nvvm.fma.rn.f",
                  "nvvm.fma.rz.f",
                  "nvvm.fma.rm.f",
                  "nvvm.fma.rp.f",
                  "nvvm.fma.rn.ftz.f",
                  "nvvm.fma.rz.ftz.f",
                  "nvvm.fma.rm.ftz.f",
                  "nvvm.fma.rp.ftz.f",
                  "nvvm.fma.rn.d",
                  "nvvm.fma.rz.d",
                  "nvvm.fma.rm.d",
                  "nvvm.fma.rp.d",
                  "nvvm.add.rn.f",
                  "nvvm.add.rn.ftz.f",
                  "nvvm.add.rn.d",
                  "nvvm.sub.rn.f",
                  "nvvm.sub.rn.ftz.f",
                  "nvvm.sub.rn.d",
                  "nvvm.mul.rn.f",
                  "nvvm.mul.rn.ftz.f",
                  "nvvm.mul.rn.d",
                  "nvvm.div.rn.f",
                  "nvvm.div.rn.ftz.f",
                  "nvvm.div.rn.d",
                  "nvvm.div.approx.f",
                  "nvvm.div.approx.ftz.f",
                  "nvvm.rcp.rn.f",
                  "nvvm.rcp.rn.ftz.f",
                  "nvvm.rcp.rn.d",
                  "nvvm.rcp.approx.ftz.d",
                  "nvvm.sqrt.rn.f",
                  "nvvm.sqrt.rn.ftz.f",
                  "nvvm.sqrt.rn.d",
                  "nvvm.sqrt.approx.f",
                  "nvvm.sqrt.approx.ftz.f",
                  "nvvm.rsqrt.approx.f",
                  "nvvm.rsqrt.approx.ftz.f",
                  "nvvm.rsqrt.approx.d",
                  "nvvm.fmax.f",
                  "nvvm.fmax.ftz.f",
                  "nvvm.fmax.d",
                  "nvvm.fmin.f",
                  "nvvm.fmin.ftz.f",
                  "nvvm.fmin.d",
                  "nvvm.fabs.f",
                  "nvvm.fabs.ftz.f",
                  "nvvm.fabs.d",
                  "nvvm.ceil.f",
                  "nvvm.ceil.ftz.f",
                  "nvvm.ceil.d",
                  "nvvm.floor.f",
                  "nvvm.floor.ftz.f",
                  "nvvm.floor.d",
                  "nvvm.trunc.f",
                  "nvvm.trunc.ftz.f",
                  "nvvm.trunc.d",
                  "nvvm.round.f",
                  "nvvm.round.ftz.f",
                  "nvvm.round.d",
                  "nvvm.sin.approx.f",
                  "nvvm.sin.approx.ftz.f",
                  "nvvm.cos.approx.f",
                  "nvvm.cos.approx.ftz.f",
                  "nvvm.ex2.approx.f",
                  "nvvm.ex2.approx.ftz.f",
                  "nvvm.ex2.approx.d",
                  "nvvm.lg2.approx.f",
                  "nvvm.lg2.approx.ftz.f",
                  "nvvm.lg2.approx.d",
                  "nvvm.saturate.f",
                  "nvvm.saturate.ftz.f",
                  "nvvm.saturate.d",
                  "nvvm.f2h.rn",
                  "nvvm.h2f",
                  "nvvm.clz.i",
                  "nvvm.clz.ll",
                  "nvvm.popc.i",
                  "nvvm.popc.ll",
                  "nvvm.brev32",
                  "nvvm.brev64",
                  "nvvm.mulhi.i",
                  "nvvm.mulhi.ui",
                  "nvvm.mulhi.ll",
                  "nvvm.mulhi.ull",
                  "nvvm.mul24.i",
                  "nvvm.mul24.ui",
                  "nvvm.prmt",
                  "nvvm.sad.s",
                  "nvvm.sad.u",
                  "nvvm.sad.ui"},
                 true)
          .Cases({"x86.sse2.pmovmskb.128", "x86.avx2.pmovmskb",
                  "x86.sse.movmsk.ps",     "x86.sse2.movmsk.pd",
                  "x86.avx.movmsk.ps.256", "x86.avx.movmsk.pd.256",
                  "x86.bmi.bzhi.32",       "x86.bmi.bzhi.64",
                  "x86.bmi.bextr.32",      "x86.bmi.bextr.64",
                  "x86.bmi.pdep.32",       "x86.bmi.pdep.64",
                  "x86.bmi.pext.32",       "x86.bmi.pext.64",
                  "x86.sse42.crc32.32.8",  "x86.sse42.crc32.32.16",
                  "x86.sse42.crc32.32.32", "x86.sse42.crc32.64.8",
                  "x86.sse42.crc32.64.64", "x86.ssse3.pshuf.b.128",
                  "x86.avx2.pshuf.b",      "x86.sse41.ptestz",
                  "x86.sse41.ptestc",      "x86.sse41.ptestnzc",
                  "x86.avx.ptestz.256",    "x86.avx.ptestc.256",
                  "x86.avx.ptestnzc.256",  "x86.sse2.psad.bw",
                  "x86.avx2.psad.bw",      "x86.pclmulqdq"},
                 true)
          .Cases({"aarch64.crc32b", "aarch64.crc32h", "aarch64.crc32w",
                  "aarch64.crc32x", "aarch64.crc32cb", "aarch64.crc32ch",
                  "aarch64.crc32cw", "aarch64.crc32cx", "aarch64.rbit",
                  "aarch64.neon.addv", "aarch64.neon.smaxv",
                  "aarch64.neon.sminv", "aarch64.neon.umaxv",
                  "aarch64.neon.uminv", "aarch64.neon.fmaxv",
                  "aarch64.neon.fminv", "aarch64.neon.tbl1",
                  "aarch64.neon.pmull", "aarch64.neon.pmull64"},
                 true)
          .Cases({"smin",
                  "smax",
                  "umin",
                  "umax",
                  "bswap",
                  "bitreverse",
                  "ctpop",
                  "fshl",
                  "fshr",
                  "fabs",
                  "copysign",
                  "fma",
                  "fmuladd",
                  "minnum",
                  "maxnum",
                  "minimum",
                  "maximum",
                  "floor",
                  "ceil",
                  "trunc",
                  "round",
                  "roundeven",
                  "rint",
                  "nearbyint",
                  "sqrt",
                  "sin",
                  "cos",
                  "exp",
                  "exp2",
                  "log",
                  "log2",
                  "log10",
                  "pow",
                  "powi",
                  "sadd.sat",
                  "ssub.sat",
                  "uadd.sat",
                  "usub.sat",
                  "sadd.with.overflow",
                  "ssub.with.overflow",
                  "smul.with.overflow",
                  "uadd.with.overflow",
                  "usub.with.overflow",
                  "umul.with.overflow"},
                 true)
          .Default(false);
  if (fastPath)
    return true;
  // Remaining `nvvm.read.ptx.sreg.*` registers (`warpid`, `smid`, `clock*`,
  // `globaltimer`, `pm*`, `envreg*`) can vary across GPU preemption or time
  // even when TableGen marks them `IntrNoMem`/`IntrSpeculatable`.
  if (name.starts_with("nvvm.read.ptx.sreg."))
    return false;
  // General LLVM TableGen fallback: accept any pure, speculatable,
  // non-convergent scalar/vector intrinsic (e.g. AVX-512, VNNI, AES-NI,
  // F16C, AArch64 NEON, NVVM conversions) whose TableGen attributes prove
  // zero memory effects, no unwinding, termination, and speculatability.
  llvm::Intrinsic::ID id =
      llvm::Intrinsic::lookupIntrinsicID(("llvm." + name).str());
  if (id == llvm::Intrinsic::not_intrinsic)
    return false;
  llvm::LLVMContext ctx;
  llvm::AttributeSet fn = llvm::Intrinsic::getFnAttributes(ctx, id);
  return !fn.hasAttribute(llvm::Attribute::Convergent) &&
         !fn.hasAttribute(llvm::Attribute::NoReturn) &&
         fn.getMemoryEffects() == llvm::MemoryEffects::none() &&
         fn.hasAttribute(llvm::Attribute::NoUnwind) &&
         fn.hasAttribute(llvm::Attribute::WillReturn) &&
         fn.hasAttribute(llvm::Attribute::NoFree) &&
         fn.hasAttribute(llvm::Attribute::NoSync) &&
         fn.hasAttribute(llvm::Attribute::NoCallback) &&
         fn.hasAttribute(llvm::Attribute::Speculatable);
}

static bool isScalarMathValueType(mlir::Type t) {
  return mlir::isa<cir::IntType, cir::BoolType, cir::SingleType,
                   cir::DoubleType, cir::FP16Type, cir::BF16Type,
                   cir::LongDoubleType>(t);
}

static bool isStdFloatValueType(mlir::Type t) {
  return mlir::isa<cir::SingleType, cir::DoubleType, cir::LongDoubleType>(t);
}

/// Strictly pure, zero-memory, zero-`errno` scalar math external declarations
/// (CUDA `libdevice` register-only ops and C99 no-`errno` scalar math).
static bool isPureScalarMathDeclName(llvm::StringRef name,
                                     mlir::TypeRange argTypes, mlir::Type retTy,
                                     bool isNVPTX) {
  unsigned n = argTypes.size();
  if (n < 1 || n > 4 || !isScalarMathValueType(retTy) ||
      !llvm::all_of(argTypes, isScalarMathValueType))
    return false;
  if (name.starts_with("__nv_")) {
    // Additional 16 mechanically-verified CUDA 12.4-13.5 `libdevice.10.bc`
    // pure scalar math functions (zero global/non-alloca stores; trig
    // reduction reads internal `@__cudart_i2opi_{d,f}` /
    // `@__cudart_sin_cos_coeffs` lookup tables which have zero stores
    // module-wide), gated strictly on NVPTX triples and exact signatures.
    if (isNVPTX) {
      auto isI32 = [](mlir::Type t) {
        auto it = mlir::dyn_cast<cir::IntType>(t);
        return it && it.getWidth() == 32;
      };
      if (n == 1 && mlir::isa<cir::DoubleType>(argTypes[0]) &&
          mlir::isa<cir::DoubleType>(retTy) &&
          llvm::StringSwitch<bool>(name)
              .Cases({"__nv_cospi", "__nv_sinpi", "__nv_lgamma", "__nv_tgamma",
                      "__nv_j0", "__nv_j1", "__nv_y0", "__nv_y1"},
                     true)
              .Default(false))
        return true;
      if (n == 1 && mlir::isa<cir::SingleType>(argTypes[0]) &&
          mlir::isa<cir::SingleType>(retTy) &&
          llvm::StringSwitch<bool>(name)
              .Cases({"__nv_j0f", "__nv_j1f", "__nv_y0f", "__nv_y1f"}, true)
              .Default(false))
        return true;
      if (n == 2 && isI32(argTypes[0]) &&
          mlir::isa<cir::DoubleType>(argTypes[1]) &&
          mlir::isa<cir::DoubleType>(retTy) &&
          (name == "__nv_jn" || name == "__nv_yn"))
        return true;
      if (n == 2 && isI32(argTypes[0]) &&
          mlir::isa<cir::SingleType>(argTypes[1]) &&
          mlir::isa<cir::SingleType>(retTy) &&
          (name == "__nv_jnf" || name == "__nv_ynf"))
        return true;
    }
    return llvm::StringSwitch<bool>(name)
        .Cases({"__nv_abs",
                "__nv_acos",
                "__nv_acosf",
                "__nv_acosh",
                "__nv_acoshf",
                "__nv_asin",
                "__nv_asinf",
                "__nv_asinh",
                "__nv_asinhf",
                "__nv_atan",
                "__nv_atan2",
                "__nv_atan2f",
                "__nv_atanf",
                "__nv_atanh",
                "__nv_atanhf",
                "__nv_brev",
                "__nv_brevll",
                "__nv_byte_perm",
                "__nv_cbrt",
                "__nv_cbrtf",
                "__nv_ceil",
                "__nv_ceilf",
                "__nv_clz",
                "__nv_clzll",
                "__nv_copysign",
                "__nv_copysignf",
                "__nv_cos",
                "__nv_cosf",
                "__nv_cosh",
                "__nv_coshf",
                "__nv_cospif",
                "__nv_cyl_bessel_i0",
                "__nv_cyl_bessel_i0f",
                "__nv_cyl_bessel_i1",
                "__nv_cyl_bessel_i1f",
                "__nv_dadd_rd",
                "__nv_dadd_rn",
                "__nv_dadd_ru",
                "__nv_dadd_rz",
                "__nv_ddiv_rd"},
               true)
        .Cases({"__nv_ddiv_rn",         "__nv_ddiv_ru",
                "__nv_ddiv_rz",         "__nv_dmul_rd",
                "__nv_dmul_rn",         "__nv_dmul_ru",
                "__nv_dmul_rz",         "__nv_double2float_rd",
                "__nv_double2float_rn", "__nv_double2float_ru",
                "__nv_double2float_rz", "__nv_double2hiint",
                "__nv_double2int_rd",   "__nv_double2int_rn",
                "__nv_double2int_ru",   "__nv_double2int_rz",
                "__nv_double2ll_rd",    "__nv_double2ll_rn",
                "__nv_double2ll_ru",    "__nv_double2ll_rz",
                "__nv_double2loint",    "__nv_double2uint_rd",
                "__nv_double2uint_rn",  "__nv_double2uint_ru",
                "__nv_double2uint_rz",  "__nv_double2ull_rd",
                "__nv_double2ull_rn",   "__nv_double2ull_ru",
                "__nv_double2ull_rz",   "__nv_double_as_longlong",
                "__nv_drcp_rd",         "__nv_drcp_rn",
                "__nv_drcp_ru",         "__nv_drcp_rz",
                "__nv_dsqrt_rd",        "__nv_dsqrt_rn",
                "__nv_dsqrt_ru",        "__nv_dsqrt_rz",
                "__nv_dsub_rd",         "__nv_dsub_rn"},
               true)
        .Cases({"__nv_dsub_ru",     "__nv_dsub_rz",    "__nv_erf",
                "__nv_erfc",        "__nv_erfcf",      "__nv_erfcinv",
                "__nv_erfcinvf",    "__nv_erfcx",      "__nv_erfcxf",
                "__nv_erff",        "__nv_erfinv",     "__nv_erfinvf",
                "__nv_exp",         "__nv_exp10",      "__nv_exp10f",
                "__nv_exp2",        "__nv_exp2f",      "__nv_expf",
                "__nv_expm1",       "__nv_expm1f",     "__nv_fabs",
                "__nv_fabsf",       "__nv_fadd_rd",    "__nv_fadd_rn",
                "__nv_fadd_ru",     "__nv_fadd_rz",    "__nv_fast_cosf",
                "__nv_fast_exp10f", "__nv_fast_expf",  "__nv_fast_fdividef",
                "__nv_fast_log10f", "__nv_fast_log2f", "__nv_fast_logf",
                "__nv_fast_powf",   "__nv_fast_sinf",  "__nv_fast_tanf",
                "__nv_fast_tanhf",  "__nv_fdim",       "__nv_fdimf",
                "__nv_fdiv_rd"},
               true)
        .Cases(
            {"__nv_fdiv_rn",       "__nv_fdiv_ru",       "__nv_fdiv_rz",
             "__nv_ffs",           "__nv_ffsll",         "__nv_finitef",
             "__nv_float2half_rn", "__nv_float2int_rd",  "__nv_float2int_rn",
             "__nv_float2int_ru",  "__nv_float2int_rz",  "__nv_float2ll_rd",
             "__nv_float2ll_rn",   "__nv_float2ll_ru",   "__nv_float2ll_rz",
             "__nv_float2uint_rd", "__nv_float2uint_rn", "__nv_float2uint_ru",
             "__nv_float2uint_rz", "__nv_float2ull_rd",  "__nv_float2ull_rn",
             "__nv_float2ull_ru",  "__nv_float2ull_rz",  "__nv_float_as_int",
             "__nv_float_as_uint", "__nv_floor",         "__nv_floorf",
             "__nv_fma",           "__nv_fma_rd",        "__nv_fma_rn",
             "__nv_fma_ru",        "__nv_fma_rz",        "__nv_fmaf",
             "__nv_fmaf_ieee_rd",  "__nv_fmaf_ieee_rn",  "__nv_fmaf_ieee_ru",
             "__nv_fmaf_ieee_rz",  "__nv_fmaf_rd",       "__nv_fmaf_rn",
             "__nv_fmaf_ru"},
            true)
        .Cases(
            {"__nv_fmaf_rz",      "__nv_fmax",          "__nv_fmaxf",
             "__nv_fmin",         "__nv_fminf",         "__nv_fmod",
             "__nv_fmodf",        "__nv_fmul_rd",       "__nv_fmul_rn",
             "__nv_fmul_ru",      "__nv_fmul_rz",       "__nv_frcp_rd",
             "__nv_frcp_rn",      "__nv_frcp_ru",       "__nv_frcp_rz",
             "__nv_frsqrt_rn",    "__nv_fsqrt_rd",      "__nv_fsqrt_rn",
             "__nv_fsqrt_ru",     "__nv_fsqrt_rz",      "__nv_fsub_rd",
             "__nv_fsub_rn",      "__nv_fsub_ru",       "__nv_fsub_rz",
             "__nv_hadd",         "__nv_half2float",    "__nv_hiloint2double",
             "__nv_hypot",        "__nv_hypotf",        "__nv_ilogb",
             "__nv_ilogbf",       "__nv_int2double_rn", "__nv_int2float_rd",
             "__nv_int2float_rn", "__nv_int2float_ru",  "__nv_int2float_rz",
             "__nv_int_as_float", "__nv_isfinited",     "__nv_isinfd",
             "__nv_isinff"},
            true)
        .Cases({"__nv_isnand",
                "__nv_isnanf",
                "__nv_ldexp",
                "__nv_ldexpf",
                "__nv_lgammaf",
                "__nv_ll2double_rd",
                "__nv_ll2double_rn",
                "__nv_ll2double_ru",
                "__nv_ll2double_rz",
                "__nv_ll2float_rd",
                "__nv_ll2float_rn",
                "__nv_ll2float_ru",
                "__nv_ll2float_rz",
                "__nv_llabs",
                "__nv_llmax",
                "__nv_llmin",
                "__nv_llrint",
                "__nv_llrintf",
                "__nv_llround",
                "__nv_llroundf",
                "__nv_log",
                "__nv_log10",
                "__nv_log10f",
                "__nv_log1p",
                "__nv_log1pf",
                "__nv_log2",
                "__nv_log2f",
                "__nv_logb",
                "__nv_logbf",
                "__nv_logf",
                "__nv_longlong_as_double",
                "__nv_max",
                "__nv_min",
                "__nv_mul24",
                "__nv_mul64hi",
                "__nv_mulhi",
                "__nv_nearbyint",
                "__nv_nearbyintf",
                "__nv_nextafter",
                "__nv_nextafterf"},
               true)
        .Cases({"__nv_norm3d",     "__nv_norm3df",     "__nv_norm4d",
                "__nv_norm4df",    "__nv_normcdf",     "__nv_normcdff",
                "__nv_normcdfinv", "__nv_normcdfinvf", "__nv_popc",
                "__nv_popcll",     "__nv_pow",         "__nv_powf",
                "__nv_powi",       "__nv_powif",       "__nv_rcbrt",
                "__nv_rcbrtf",     "__nv_rcp64h",      "__nv_remainder",
                "__nv_remainderf", "__nv_rhadd",       "__nv_rhypot",
                "__nv_rhypotf",    "__nv_rint",        "__nv_rintf",
                "__nv_rnorm3d",    "__nv_rnorm3df",    "__nv_rnorm4d",
                "__nv_rnorm4df",   "__nv_round",       "__nv_roundf",
                "__nv_rsqrt",      "__nv_rsqrtf",      "__nv_sad",
                "__nv_saturatef",  "__nv_scalbn",      "__nv_scalbnf",
                "__nv_signbitd",   "__nv_signbitf",    "__nv_sin",
                "__nv_sinf"},
               true)
        .Cases(
            {"__nv_sinh",          "__nv_sinhf",          "__nv_sinpif",
             "__nv_sqrt",          "__nv_sqrtf",          "__nv_tan",
             "__nv_tanf",          "__nv_tanh",           "__nv_tanhf",
             "__nv_tgammaf",       "__nv_trunc",          "__nv_truncf",
             "__nv_uhadd",         "__nv_uint2double_rn", "__nv_uint2float_rd",
             "__nv_uint2float_rn", "__nv_uint2float_ru",  "__nv_uint2float_rz",
             "__nv_uint_as_float", "__nv_ull2double_rd",  "__nv_ull2double_rn",
             "__nv_ull2double_ru", "__nv_ull2double_rz",  "__nv_ull2float_rd",
             "__nv_ull2float_rn",  "__nv_ull2float_ru",   "__nv_ull2float_rz",
             "__nv_ullmax",        "__nv_ullmin",         "__nv_umax",
             "__nv_umin",          "__nv_umul24",         "__nv_umul64hi",
             "__nv_umulhi",        "__nv_urhadd",         "__nv_usad"},
            true)
        .Default(false);
  }
  if (n == 1 && isStdFloatValueType(argTypes[0]) && isStdFloatValueType(retTy))
    return llvm::StringSwitch<bool>(name)
        .Cases({"fabs",      "fabsf",      "fabsl",      "floor",  "floorf",
                "floorl",    "ceil",       "ceilf",      "ceill",  "trunc",
                "truncf",    "truncl",     "round",      "roundf", "roundl",
                "nearbyint", "nearbyintf", "nearbyintl", "rint",   "rintf",
                "rintl",     "cbrt",       "cbrtf",      "cbrtl"},
               true)
        .Default(false);
  if (n == 2 && isStdFloatValueType(argTypes[0]) &&
      isStdFloatValueType(argTypes[1]) && isStdFloatValueType(retTy))
    return llvm::StringSwitch<bool>(name)
        .Cases({"copysign", "copysignf", "copysignl", "fmin", "fminf", "fminl",
                "fmax", "fmaxf", "fmaxl"},
               true)
        .Default(false);
  return false;
}

template <typename... Ops>
static bool hasPoisonFastMathImpl(mlir::Operation *op) {
  auto bad = [](auto typed) {
    cir::FastMathFlags fmf = typed.getFastMathFlags();
    return bitEnumContainsAny(fmf, cir::FastMathFlags::nnan |
                                       cir::FastMathFlags::ninf);
  };
  return ((mlir::isa<Ops>(op) && bad(mlir::cast<Ops>(op))) || ...);
}

bool cir::loopopt::hasPoisonFastMath(mlir::Operation *op) {
  if (auto fmfAttr = op->getAttrOfType<mlir::IntegerAttr>("cir.fmf")) {
    auto fmf = static_cast<cir::FastMathFlags>(fmfAttr.getInt());
    if (bitEnumContainsAny(fmf,
                           cir::FastMathFlags::nnan | cir::FastMathFlags::ninf))
      return true;
  }
  return hasPoisonFastMathImpl<
      cir::CastOp, cir::UnaryOp, cir::CmpOp, cir::VecCmpOp, cir::BinOp,
      cir::SelectOp, cir::LLVMIntrinsicCallOp, cir::SqrtOp, cir::ExpOp,
      cir::Exp2Op, cir::LogOp, cir::Log2Op, cir::Log10Op, cir::SinOp,
      cir::CosOp, cir::TanOp, cir::ASinOp, cir::ACosOp, cir::ATanOp,
      cir::ATan2Op, cir::SinhOp, cir::CoshOp, cir::TanhOp, cir::PowOp,
      cir::RintOp, cir::FMAOp, cir::FMulAddOp, cir::FAbsOp, cir::FloorOp,
      cir::CeilOp, cir::TruncOp, cir::RoundOp, cir::RoundEvenOp,
      cir::NearbyintOp, cir::CopysignOp, cir::FMaxNumOp, cir::FMinNumOp,
      cir::FMaximumOp, cir::FMinimumOp, cir::Exp10Op, cir::FModOp,
      cir::ComplexAddOp, cir::ComplexSubOp, cir::ComplexMulOp,
      cir::ComplexDivOp>(op);
}

static bool hasPoisonCallFpAttrs(cir::CallOp call, cir::FuncOp callee) {
  if (hasPoisonFastMath(call))
    return true;
  auto isFp = [](mlir::Type t) {
    return mlir::isa<cir::SingleType, cir::DoubleType, cir::FP16Type,
                     cir::BF16Type, cir::LongDoubleType>(t);
  };
  bool anyFp = isFp(call->getResult(0).getType()) ||
               llvm::any_of(call.getArgOperands(),
                            [&](mlir::Value v) { return isFp(v.getType()); });
  if (!anyFp)
    return false;
  auto hasNoFpClassDict = [](mlir::Attribute attr) {
    auto d = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(attr);
    return d && d.contains("cir.nofpclass");
  };
  auto hasNoNanOrInfExtra = [](cir::ExtraFuncAttributesAttr extra) {
    if (!extra)
      return false;
    mlir::DictionaryAttr d = extra.getElements();
    for (llvm::StringRef k : {"no-nans-fp-math", "no-infs-fp-math"})
      if (auto sa = mlir::dyn_cast_or_null<mlir::StringAttr>(d.get(k));
          sa && sa.getValue() == "true")
        return true;
    return false;
  };
  if (auto argAttrs =
          call->getAttrOfType<mlir::ArrayAttr>("cir.call_arg_attrs"))
    for (mlir::Attribute a : argAttrs)
      if (hasNoFpClassDict(a))
        return true;
  if (hasNoNanOrInfExtra(
          call->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs")))
    return true;
  if (callee) {
    if (auto ex = callee.getExtraAttrs(); ex && hasNoNanOrInfExtra(*ex))
      return true;
    if (auto argAttrs = callee.getArgAttrsAttr())
      for (mlir::Attribute a : argAttrs)
        if (hasNoFpClassDict(a))
          return true;
    if (auto resAttrs = callee.getResAttrsAttr())
      for (mlir::Attribute a : resAttrs)
        if (hasNoFpClassDict(a))
          return true;
  }
  return false;
}

bool cir::loopopt::hasStrictFPConstraints(mlir::Operation *op) {
  return op &&
         (op->hasAttr("cir.call_strictfp") || op->hasAttr("cir.fp_exception") ||
          op->hasAttr("cir.rounding_mode") ||
          op->hasAttr("fpExceptionBehavior") || op->hasAttr("roundingMode"));
}

bool cir::loopopt::hasStrictFPFuncAttr(cir::FuncOp fn) {
  return fn && fn.getExtraAttrs() &&
         fn.getExtraAttrs()->getElements().get("strictfp") != nullptr;
}

static bool isSafeVectorIndex(mlir::Value idx, cir::VectorType vecTy) {
  auto c = idx.getDefiningOp<cir::ConstantOp>();
  auto ia = c ? mlir::dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
  if (!ia)
    return false;
  llvm::APInt v = ia.getValue();
  return (!ia.isSigned() || !v.isNegative()) && v.ult(vecTy.getSize());
}

bool cir::loopopt::isPureMathOrBitBuiltinOp(mlir::Operation *op) {
  if (!op || op->getNumResults() != 1 || op->getNumRegions() != 0 ||
      hasStrictFPConstraints(op))
    return false;
  if (auto clz = mlir::dyn_cast<cir::BitClzOp>(op))
    return !clz.getPoisonZero();
  if (auto ctz = mlir::dyn_cast<cir::BitCtzOp>(op))
    return !ctz.getPoisonZero();
  if (auto abs = mlir::dyn_cast<cir::AbsOp>(op))
    return !abs.getPoison();
  if (auto ex = mlir::dyn_cast<cir::VecExtractOp>(op))
    return isSafeVectorIndex(ex.getIndex(), ex.getVec().getType());
  if (auto ins = mlir::dyn_cast<cir::VecInsertOp>(op))
    return isSafeVectorIndex(ins.getIndex(), ins.getVec().getType());
  if (auto shufDyn = mlir::dyn_cast<cir::VecShuffleDynamicOp>(op))
    return llvm::isPowerOf2_64(shufDyn.getVec().getType().getSize());
  if (auto vcmp = mlir::dyn_cast<cir::VecCmpOp>(op)) {
    if (!mlir::isa<cir::FPTypeInterface>(
            vcmp.getLhs().getType().getElementType()))
      return true;
    return !hasStrictFPFuncAttr(op->getParentOfType<cir::FuncOp>());
  }
  if (auto c3 = mlir::dyn_cast<cir::CmpThreeWayOp>(op)) {
    if (!mlir::isa<cir::FPTypeInterface>(c3.getLhs().getType()))
      return true;
    return !hasStrictFPFuncAttr(op->getParentOfType<cir::FuncOp>());
  }
  if (mlir::isa<cir::BitPopcountOp, cir::BitReverseOp, cir::ByteSwapOp,
                cir::BitFfsOp, cir::BitParityOp, cir::BitClrsbOp, cir::RotateOp,
                cir::FshlOp, cir::FshrOp, cir::SMaxOp, cir::SMinOp, cir::UMaxOp,
                cir::UMinOp, cir::SAddSatOp, cir::UAddSatOp, cir::SSubSatOp,
                cir::USubSatOp, cir::VecCreateOp, cir::VecSplatOp,
                cir::VecShuffleOp, cir::VecTernaryOp, cir::VecReduceAddOp,
                cir::VecReduceMulOp, cir::VecReduceAndOp, cir::VecReduceOrOp,
                cir::VecReduceXorOp, cir::VecReduceSMaxOp, cir::VecReduceSMinOp,
                cir::VecReduceUMaxOp, cir::VecReduceUMinOp,
                cir::ComplexCreateOp, cir::ComplexRealOp, cir::ComplexImagOp,
                cir::ExtractMemberOp, cir::InsertMemberOp, cir::FreezeOp>(op))
    return true;
  if (mlir::isa<cir::ComplexAddOp, cir::ComplexSubOp>(op)) {
    auto ct = mlir::dyn_cast<cir::ComplexType>(op->getResult(0).getType());
    if (!ct)
      return false;
    if (mlir::isa<cir::IntType>(ct.getElementType()))
      return true;
    return !hasStrictFPFuncAttr(op->getParentOfType<cir::FuncOp>());
  }
  if (auto cmul = mlir::dyn_cast<cir::ComplexMulOp>(op)) {
    auto ct = mlir::dyn_cast<cir::ComplexType>(cmul.getType());
    if (!ct)
      return false;
    if (mlir::isa<cir::IntType>(ct.getElementType()))
      return true;
    if (cmul.getRange() == cir::ComplexRangeKind::Full ||
        !mlir::isa<cir::SingleType, cir::DoubleType, cir::FP16Type,
                   cir::BF16Type>(ct.getElementType()))
      return false;
    return !hasStrictFPFuncAttr(op->getParentOfType<cir::FuncOp>());
  }
  if (auto cdiv = mlir::dyn_cast<cir::ComplexDivOp>(op)) {
    auto ct = mlir::dyn_cast<cir::ComplexType>(cdiv.getType());
    if (!ct || cdiv.getRange() == cir::ComplexRangeKind::Full ||
        !mlir::isa<cir::SingleType, cir::DoubleType, cir::FP16Type,
                   cir::BF16Type>(ct.getElementType()))
      return false;
    return !hasStrictFPFuncAttr(op->getParentOfType<cir::FuncOp>());
  }
  if (hasStrictFPFuncAttr(op->getParentOfType<cir::FuncOp>()))
    return false;
  return mlir::isa<
      cir::SqrtOp, cir::ExpOp, cir::Exp2Op, cir::Exp10Op, cir::LogOp,
      cir::Log2Op, cir::Log10Op, cir::SinOp, cir::CosOp, cir::TanOp,
      cir::ASinOp, cir::ACosOp, cir::ATanOp, cir::ATan2Op, cir::SinhOp,
      cir::CoshOp, cir::TanhOp, cir::PowOp, cir::PowiOp, cir::FModOp,
      cir::LdexpOp, cir::RintOp, cir::FMAOp, cir::FMulAddOp, cir::FAbsOp,
      cir::FloorOp, cir::CeilOp, cir::TruncOp, cir::RoundOp, cir::RoundEvenOp,
      cir::NearbyintOp, cir::CopysignOp, cir::FMaxNumOp, cir::FMinNumOp,
      cir::FMaximumOp, cir::FMinimumOp, cir::SignBitOp, cir::IsFPClassOp,
      cir::VecReduceFMaxOp, cir::VecReduceFMinOp, cir::VecReduceFMaximumOp,
      cir::VecReduceFMinimumOp>(op);
}

bool cir::loopopt::isSafeFloatDivOp(cir::BinOp bin) {
  if (!bin || bin.getKind() != cir::BinOpKind::Div ||
      hasStrictFPConstraints(bin) ||
      hasStrictFPFuncAttr(bin->getParentOfType<cir::FuncOp>()))
    return false;
  mlir::Type ty = bin.getType();
  if (auto vec = mlir::dyn_cast<cir::VectorType>(ty))
    ty = vec.getElementType();
  return mlir::isa<cir::SingleType, cir::DoubleType, cir::FP16Type,
                   cir::BF16Type>(ty);
}

bool cir::loopopt::isSafeConstantIntDivOrRemOp(cir::BinOp bin) {
  if (!bin || (bin.getKind() != cir::BinOpKind::Div &&
               bin.getKind() != cir::BinOpKind::Rem))
    return false;
  auto c = bin.getRhs().getDefiningOp<cir::ConstantOp>();
  if (!c)
    return false;
  auto isSafeLane = [](cir::IntAttr ia, bool isSigned) {
    llvm::APInt v = ia.getValue();
    return !v.isZero() && (!isSigned || !v.isAllOnes());
  };
  if (auto ty = mlir::dyn_cast<cir::IntType>(bin.getType())) {
    if (ty.getWidth() == 0)
      return false;
    auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
    return ia && isSafeLane(ia, ty.isSigned());
  }
  if (auto vecTy = mlir::dyn_cast<cir::VectorType>(bin.getType())) {
    auto elemTy = mlir::dyn_cast<cir::IntType>(vecTy.getElementType());
    if (!elemTy || elemTy.getWidth() == 0)
      return false;
    auto cva = mlir::dyn_cast<cir::ConstVectorAttr>(c.getValue());
    if (!cva || cva.getElts().size() != vecTy.getSize())
      return false;
    for (mlir::Attribute elt : cva.getElts()) {
      auto ia = mlir::dyn_cast<cir::IntAttr>(elt);
      if (!ia || !isSafeLane(ia, elemTy.isSigned()))
        return false;
    }
    return true;
  }
  return false;
}

bool cir::loopopt::isSafeConstantShift(cir::ShiftOp sh) {
  auto c = sh.getAmount().getDefiningOp<cir::ConstantOp>();
  if (!c)
    return false;
  auto isSafeAmt = [](cir::IntAttr ia, unsigned elemWidth) {
    llvm::APInt v = ia.getValue();
    return (!ia.isSigned() || !v.isNegative()) && v.ult(elemWidth);
  };
  if (auto ty = mlir::dyn_cast<cir::IntType>(sh.getType())) {
    if (ty.getWidth() == 0)
      return false;
    auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
    return ia && isSafeAmt(ia, ty.getWidth());
  }
  if (auto vecTy = mlir::dyn_cast<cir::VectorType>(sh.getType())) {
    auto elemTy = mlir::dyn_cast<cir::IntType>(vecTy.getElementType());
    if (!elemTy || elemTy.getWidth() == 0)
      return false;
    auto cva = mlir::dyn_cast<cir::ConstVectorAttr>(c.getValue());
    if (!cva || cva.getElts().size() != vecTy.getSize())
      return false;
    for (mlir::Attribute elt : cva.getElts()) {
      auto ia = mlir::dyn_cast<cir::IntAttr>(elt);
      if (!ia || !isSafeAmt(ia, elemTy.getWidth()))
        return false;
    }
    return true;
  }
  return false;
}

static bool hasArgAttrNamed(cir::CallOp call, cir::FuncOp callee,
                            llvm::StringRef attrName) {
  auto hasInArray = [&](mlir::ArrayAttr arr) {
    if (!arr)
      return false;
    for (mlir::Attribute a : arr)
      if (auto d = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(a);
          d && d.contains(attrName))
        return true;
    return false;
  };
  if (hasInArray(call->getAttrOfType<mlir::ArrayAttr>("cir.call_arg_attrs")))
    return true;
  if (callee && hasInArray(callee.getArgAttrsAttr()))
    return true;
  return false;
}

static bool hasNoBuiltinExtra(cir::ExtraFuncAttributesAttr extra,
                              llvm::StringRef name) {
  if (!extra)
    return false;
  mlir::DictionaryAttr d = extra.getElements();
  if (d.get("nobuiltin") || d.get("no-builtins"))
    return true;
  std::string perFn = ("no-builtin-" + name).str();
  return d.get(perFn) != nullptr;
}

static bool hasNoBuiltinForCall(cir::CallOp call, cir::FuncOp callee,
                                llvm::StringRef name) {
  if (call->hasAttr("nobuiltin"))
    return true;
  if (auto ce = call.getExtraAttrs(); ce && hasNoBuiltinExtra(*ce, name))
    return true;
  if (auto parent = call->getParentOfType<cir::FuncOp>())
    if (auto pe = parent.getExtraAttrs(); pe && hasNoBuiltinExtra(*pe, name))
      return true;
  if (callee)
    if (auto fe = callee.getExtraAttrs(); fe && hasNoBuiltinExtra(*fe, name))
      return true;
  return false;
}

static bool hasStrictFPExtra(cir::ExtraFuncAttributesAttr extra) {
  if (!extra)
    return false;
  return extra.getElements().get("strictfp") != nullptr;
}

static bool hasConvergentExtra(cir::ExtraFuncAttributesAttr extra) {
  if (!extra)
    return false;
  return extra.getElements().get("convergent") != nullptr;
}

static bool isSpeculatablePureMemoryNoneFunc(cir::FuncOp callee) {
  if (!callee)
    return false;
  auto extra = callee.getExtraAttrs();
  if (!extra)
    return false;
  mlir::DictionaryAttr d = extra->getElements();
  if (!d.get("speculatable") || !d.get("nothrow") || !d.get("willreturn") ||
      !d.get("nofree") || !d.get("nosync") || d.get("convergent") ||
      d.get("strictfp"))
    return false;
  auto mem = mlir::dyn_cast_or_null<mlir::DenseI32ArrayAttr>(d.get("memory"));
  if (!mem || mem.size() != 4)
    return false;
  return llvm::all_of(mem.asArrayRef(), [](int32_t loc) { return loc == 0; });
}

bool cir::loopopt::isPureScalarMathCall(cir::CallOp call, mlir::ModuleOp mod,
                                        unsigned depth) {
  if (depth > 4 || !mod || !call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call->getNumResults() != 1 ||
      call->hasAttr("strictfp") || hasStrictFPConstraints(call) ||
      hasStrictFPFuncAttr(call->getParentOfType<cir::FuncOp>()))
    return false;
  auto callExtra = call.getExtraAttrs();
  if (callExtra && hasStrictFPExtra(*callExtra))
    return false;
  mlir::Type retTy = call->getResult(0).getType();
  if (!isScalarMathValueType(retTy) ||
      !llvm::all_of(call.getArgOperands(), [](mlir::Value v) {
        return isScalarMathValueType(v.getType());
      }))
    return false;
  auto sym = call.getCalleeAttr();
  if (!sym)
    return false;
  auto callee = mod.lookupSymbol<cir::FuncOp>(sym);
  if (callee &&
      (callee.getFunctionType().isVarArg() || hasStrictFPFuncAttr(callee) ||
       (callee.getExtraAttrs() && hasStrictFPExtra(*callee.getExtraAttrs()))))
    return false;
  if (hasPoisonCallFpAttrs(call, callee) ||
      hasArgAttrNamed(call, callee, "cir.range"))
    return false;
  bool isConvergent =
      call->hasAttr("convergent") ||
      (callExtra && hasConvergentExtra(*callExtra)) ||
      (callee && (callee->hasAttr("convergent") ||
                  (callee.getExtraAttrs() &&
                   hasConvergentExtra(*callee.getExtraAttrs()))));
  if (!isConvergent && isSpeculatablePureMemoryNoneFunc(callee))
    return true;
  if (!callee || callee.isDeclaration()) {
    if (hasNoBuiltinForCall(call, callee, sym.getValue()))
      return false;
    bool isNVPTX = false;
    if (auto tripleAttr = mod->getAttrOfType<mlir::StringAttr>("cir.triple"))
      isNVPTX = llvm::Triple(llvm::Triple::normalize(tripleAttr.getValue()))
                    .isNVPTX();
    // In CUDA device mode (`-fconvergent-functions`, default on NVPTX), CIRGen
    // stamps `convergent` on every external device call site. The 332 verified
    // pure scalar CUDA `libdevice.10.bc` functions contain zero warp-sync,
    // barrier, shuffle, vote, fence, or inline-asm ops across CUDA 12.4-13.5,
    // so they remain safe to hoist on NVPTX despite the default attribute; all
    // other convergent calls stay conservatively pinned inside the loop.
    if (isConvergent && !(isNVPTX && sym.getValue().starts_with("__nv_")))
      return false;
    return isPureScalarMathDeclName(
        sym.getValue(), call.getArgOperands().getTypes(), retTy, isNVPTX);
  }
  if (isConvergent)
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
  if (!callee.getBody().hasOneBlock())
    return false;
  mlir::Block &block = callee.getBody().front();
  if (!mlir::isa<cir::ReturnOp>(block.getTerminator()))
    return false;
  for (mlir::Operation &op : block.without_terminator()) {
    if (auto inner = mlir::dyn_cast<cir::CallOp>(op)) {
      if (inner.getCalleeAttr() == sym ||
          !isPureScalarMathCall(inner, mod, depth + 1))
        return false;
      continue;
    }
    if (op.getNumRegions() != 0 || hasPoisonFastMath(&op) ||
        hasStrictFPConstraints(&op))
      return false;
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::ConstantOp,
                  cir::CmpOp, cir::SelectOp>(op) ||
        isPureMathOrBitBuiltinOp(&op))
      continue;
    if (auto sh = mlir::dyn_cast<cir::ShiftOp>(op)) {
      if (!isSafeConstantShift(sh))
        return false;
      continue;
    }
    if (auto a = mlir::dyn_cast<cir::AllocaOp>(op)) {
      if (mlir::isa<cir::RecordType, cir::ArrayType>(a.getAllocaType()))
        return false;
      continue;
    }
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || slot->getBlock() != &block || isVolatileOrAtomic(ld))
        return false;
      continue;
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
      auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || slot->getBlock() != &block || isVolatileOrAtomic(st))
        return false;
      continue;
    }
    if (auto u = mlir::dyn_cast<cir::UnaryOp>(op)) {
      if ((u.getKind() != cir::UnaryOpKind::Plus &&
           u.getKind() != cir::UnaryOpKind::Minus &&
           u.getKind() != cir::UnaryOpKind::Not) ||
          u.getNoSignedWrap())
        return false;
      continue;
    }
    if (auto bin = mlir::dyn_cast<cir::BinOp>(op)) {
      if (bin.getNoSignedWrap() || bin.getNoUnsignedWrap())
        return false;
      if (bin.getKind() == cir::BinOpKind::Rem &&
          !isSafeConstantIntDivOrRemOp(bin))
        return false;
      if (bin.getKind() == cir::BinOpKind::Div && !isSafeFloatDivOp(bin) &&
          !isSafeConstantIntDivOrRemOp(bin))
        return false;
      continue;
    }
    if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
      cir::CastKind k = cast.getKind();
      if (k != cir::CastKind::integral && k != cir::CastKind::bitcast &&
          k != cir::CastKind::int_to_bool && k != cir::CastKind::bool_to_int &&
          k != cir::CastKind::int_to_float && k != cir::CastKind::floating)
        return false;
      continue;
    }
    if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op)) {
      if (intr->getNumResults() != 1 || !isPureLLVMIntrinsic(intr))
        return false;
      continue;
    }
    return false;
  }
  return true;
}

static bool isKnownMemoryFree(mlir::Operation *op) {
  if (cir::loopopt::hasStrictFPConstraints(op))
    return false;
  if (mlir::isa<cir::ConstantOp, cir::BinOp, cir::UnaryOp, cir::CastOp,
                cir::CmpOp, cir::SelectOp, cir::ShiftOp, cir::PtrStrideOp,
                cir::GetMemberOp, cir::GetElementOp, cir::ComplexRealPtrOp,
                cir::ComplexImagPtrOp, cir::AllocaOp, cir::LifetimeStartOp,
                cir::LifetimeEndOp, cir::ScopeOp, cir::IfOp, cir::YieldOp,
                cir::ConditionOp, cir::TernaryOp, cir::PtrDiffOp, cir::ForOp,
                cir::WhileOp, cir::DoWhileOp, cir::BreakOp, cir::ContinueOp,
                cir::ReturnOp, cir::SwitchOp, cir::CaseOp, cir::PrefetchOp,
                cir::AssumeOp, cir::AssumeAlignedOp, cir::AssumeSepStorageOp,
                cir::AssumeDereferenceableOp, cir::ExpectOp, cir::BitClzOp,
                cir::BitCtzOp, cir::AbsOp, cir::VecExtractOp, cir::VecInsertOp,
                cir::VecShuffleDynamicOp>(op) ||
      cir::loopopt::isPureMathOrBitBuiltinOp(op))
    return true;
  if (isPureLLVMIntrinsic(op))
    return true;
  return mlir::isMemoryEffectFree(op);
}

LoopEffects LoopAnalysis::effectsOf(cir::ForOp loop) {
  LoopEffects eff;
  // Induction-variable traffic of this loop and the recognized loops in it.
  llvm::SmallPtrSet<mlir::Operation *, 8> ivTraffic;
  for (auto &[l, s] : shapes) {
    if (!loop->isAncestor(l))
      continue;
    for (mlir::Operation *r : s.ivReads)
      ivTraffic.insert(r);
    for (mlir::Block &b : s.loop.getStep())
      for (mlir::Operation &op : b)
        ivTraffic.insert(&op);
    for (mlir::Block &b : s.loop.getCond())
      for (mlir::Operation &op : b)
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
          if (ld.getAddr() == s.ivAlloca.getResult() ||
              (s.endAlloca && ld.getAddr() == s.endAlloca.getResult()))
            ivTraffic.insert(&op);
    if (s.kind == LoopKind::PointerRange)
      for (mlir::Block &b : s.loop.getCond())
        for (mlir::Operation &op : b)
          if (auto call = mlir::dyn_cast<cir::CallOp>(op))
            if (classifyWrapIterCall(call))
              ivTraffic.insert(&op);
  }
  auto privateTo = [&](const Address &a) {
    if (a.kind != BaseKind::Local)
      return false;
    mlir::Value root = a.root;
    return isInsideValue(root, loop.getOperation()) &&
           loop.getBody().isAncestor(root.getParentRegion());
  };
  auto addAccess = [&](mlir::Operation *op, mlir::Value addr, mlir::Type ty,
                       bool write) {
    Access acc;
    acc.op = op;
    acc.addr = decompose(addr);
    acc.size = typeSize(ty);
    acc.type = ty;
    acc.write = write;
    acc.iterationPrivate = privateTo(acc.addr);
    eff.accesses.push_back(acc);
  };
  loop->walk([&](mlir::Operation *op) {
    if (op == loop.getOperation() || ivTraffic.contains(op))
      return;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      addAccess(op, ld.getAddr(), ld.getType(), /*write=*/false);
      if (ld.getIsVolatile() || ld.getMemOrder())
        eff.unknownCall = true;
      return;
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
      addAccess(op, st.getAddr(), st.getValue().getType(), /*write=*/true);
      if (st.getIsVolatile() || st.getMemOrder())
        eff.unknownCall = true;
      return;
    }
    if (auto cp = mlir::dyn_cast<cir::CopyOp>(op)) {
      mlir::Type ty = pointeeOf(cp.getDst());
      addAccess(op, cp.getSrc(), ty, /*write=*/false);
      addAccess(op, cp.getDst(), ty, /*write=*/true);
      if (cp.getIsVolatile())
        eff.unknownCall = true;
      return;
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (!classifyContainerCall(call) && !classifyWrapIterCall(call) &&
          memoryFreeCallee(call)) {
        ++eff.numFactCalls;
        return;
      }
      ++eff.numCalls;
      if (std::optional<ContainerCall> cc = classifyContainerCall(call)) {
        if (!isNoThrowContainerCall(call))
          eff.mayThrow = true;
        eff.headerReads.push_back(decompose(cc->object));
        return;
      }
      if (isPureScalarMathCall(call, func->getParentOfType<mlir::ModuleOp>()))
        return;
      if (!call.getNothrow())
        eff.mayThrow = true;
      if (classifyWrapIterCall(call)) {
        // A wrapper iterator that is not a recognized loop's: reads only the
        // iterator object, which is a local.
        return;
      }
      switch (call.getSideEffect()) {
      case cir::SideEffect::Const:
        return;
      case cir::SideEffect::Pure:
        eff.unknownRead = true;
        return;
      default:
        eff.unknownCall = true;
        ++eff.numUnknownCalls;
        return;
      }
    }
    if (mlir::isa<cir::TrapOp, cir::UnreachableOp>(op)) {
      eff.mayThrow = true;
      return;
    }
    if (mlir::isa<cir::TryOp>(op)) {
      eff.mayThrow = true;
      return;
    }
    if (auto asmOp = mlir::dyn_cast<cir::InlineAsmOp>(op)) {
      if (!asmOp.getSideEffects() && asmOp->hasAttr("cir.asm_readnone")) {
        // Non-volatile memory(none) inline asm (e.g., CUDA PTX bf16/fp16
        // conversions or pure register CPU instructions) accesses no memory.
        // Mark `mayThrow` so fusion, interchange, and speculative hoisting
        // remain conservative while disjoint-memory parallelization fires.
        eff.mayThrow = true;
        return;
      }
    }
    if (!isKnownMemoryFree(op)) {
      eff.unknownCall = true;
      ++eff.numUnknownCalls;
    }
  });
  return eff;
}

/// True if two byte ranges [a, a+sa) and [b, b+sb) at constant offsets
/// overlap.
static bool rangesOverlap(int64_t a, int64_t sa, int64_t b, int64_t sb) {
  return a < b + sb && b < a + sa;
}

bool LoopAnalysis::ownDistinctBuffers(const Address &a, const Address &b) {
  if (a.kind == BaseKind::Unknown || b.kind == BaseKind::Unknown)
    return false;
  auto constOff = [](const Address &x) -> std::optional<int64_t> {
    if (!x.offset.valid || x.offset.dependsOnAnyLoop() || x.offset.symbol)
      return std::nullopt;
    return x.offset.constant;
  };
  if (a.sameBase(b)) {
    std::optional<int64_t> oa = constOff(a), ob = constOff(b);
    // Different members of one object.
    return oa && ob && *oa != *ob;
  }
  auto isObject = [](const Address &x) {
    return x.kind == BaseKind::Local || x.kind == BaseKind::Global;
  };
  if (isObject(a) && isObject(b))
    return true;
  if (a.kind == BaseKind::Local && isNonEscapingLocal(a.root))
    return true;
  if (b.kind == BaseKind::Local && isNonEscapingLocal(b.root))
    return true;
  return false;
}

bool LoopAnalysis::mayAlias(const Access &a, const Access &b) {
  const Address &x = a.addr, &y = b.addr;
  if (x.kind == BaseKind::Unknown || y.kind == BaseKind::Unknown) {
    // An unknown pointer cannot reach a local whose address never escapes.
    const Address &k = x.kind == BaseKind::Unknown ? y : x;
    if (k.kind == BaseKind::Local && isNonEscapingLocal(k.root))
      return false;
    return true;
  }
  if (x.sameBase(y)) {
    if (!x.offset.valid || !y.offset.valid || !x.offset.sameSymbolic(y.offset))
      return true;
    Affine d = add(x.offset, y.offset, -1);
    if (d.dependsOnAnyLoop())
      return true; // Different iterations may meet: callers ask per loop.
    return rangesOverlap(x.offset.constant, a.size, y.offset.constant, b.size);
  }
  // A buffer of scalar elements wider than a byte holds only those
  // elements: no record object, so no container header and no member of a
  // record, lives in it. (Byte buffers can provide storage for objects.)
  auto scalarBuffer = [&](const Address &buf) {
    if (buf.kind != BaseKind::ContainerBuffer ||
        buf.family != ContainerFamily::Vector || !buf.elementType ||
        mlir::isa<cir::RecordType, cir::ArrayType>(buf.elementType))
      return false;
    return typeSize(buf.elementType) > 1;
  };
  if (objectModel &&
      ((scalarBuffer(x) && (b.isContainerHeader || y.memberOf)) ||
       (scalarBuffer(y) && (a.isContainerHeader || x.memberOf))))
    return false;
  // A vector's buffer was allocated after the complete object that holds the
  // vector, so it holds neither the vector's header nor a member reached
  // from the same root at a fixed offset. (A string's characters may live in
  // the string object itself.)
  auto inOwner = [](const Address &buf, const Address &o, bool header) {
    if (buf.kind != BaseKind::ContainerBuffer || !buf.object ||
        buf.family != ContainerFamily::Vector)
      return false;
    const Address &obj = *buf.object;
    auto fixed = [](const Affine &f) {
      return f.valid && !f.dependsOnAnyLoop() && !f.symbol;
    };
    if (obj.kind == BaseKind::Unknown || o.kind != obj.kind ||
        o.root != obj.root || o.global != obj.global || !fixed(o.offset) ||
        !fixed(obj.offset))
      return false;
    if (header && o.offset.constant == obj.offset.constant)
      return true;
    return o.memberOf && obj.memberOf;
  };
  if (inOwner(x, y, b.isContainerHeader) || inOwner(y, x, a.isContainerHeader))
    return false;
  auto ownsUniqueBuffer = [](ContainerFamily f) {
    return f == ContainerFamily::Vector || f == ContainerFamily::BasicString ||
           f == ContainerFamily::SmallVector;
  };
  if (x.kind == BaseKind::ContainerBuffer &&
      y.kind == BaseKind::ContainerBuffer) {
    if (!ownsUniqueBuffer(x.family) || !ownsUniqueBuffer(y.family) ||
        !x.object || !y.object)
      return true;
    // An inline-capable container stored inside another container's buffer
    // (at any nesting depth) overlaps that outer buffer.
    auto nestedIn = [&](const Address &inner, const Address &outer) {
      if (inner.family != ContainerFamily::BasicString &&
          inner.family != ContainerFamily::SmallVector)
        return false;
      for (const Address *cur = inner.object.get();
           cur && cur->kind == BaseKind::ContainerBuffer;
           cur = cur->object.get()) {
        if (cur->sameBase(outer))
          return true;
        if (!cur->object || !outer.object ||
            !ownDistinctBuffers(*cur->object, *outer.object))
          return true;
      }
      return false;
    };
    if (nestedIn(x, y) || nestedIn(y, x))
      return true;
    return !ownDistinctBuffers(*x.object, *y.object);
  }
  auto bufferVsNonBuffer = [&](const Address &buf, const Address &other) {
    // A vector's elements live in a heap block that std::allocator returned;
    // no local or global object overlaps it.
    if (buf.family == ContainerFamily::Vector) {
      if (other.kind == BaseKind::Local || other.kind == BaseKind::Global)
        return false;
      return true;
    }
    // An inline-capable container's elements may sit inside the object itself,
    // so any access to the same Local/Global base (even at a non-zero byte
    // offset such as reinterpret_cast<char *>(&s) + 16) may overlap its inline
    // buffer.
    if (buf.family == ContainerFamily::BasicString ||
        buf.family == ContainerFamily::SmallVector) {
      if (other.kind == BaseKind::Local || other.kind == BaseKind::Global)
        return !buf.object || buf.object->sameBase(other) ||
               !ownDistinctBuffers(*buf.object, other);
      return true;
    }
    // An aliased vector (e.g. folly::fbvector with attach/relinquish) or span
    // may alias any escaped buffer.
    return !(other.kind == BaseKind::Local && isNonEscapingLocal(other.root));
  };
  if (x.kind == BaseKind::ContainerBuffer)
    return bufferVsNonBuffer(x, y);
  if (y.kind == BaseKind::ContainerBuffer)
    return bufferVsNonBuffer(y, x);
  auto isObject = [](const Address &o) {
    return o.kind == BaseKind::Local || o.kind == BaseKind::Global;
  };
  if (isObject(x) && isObject(y))
    return false; // Different locals or globals.
  // A pointer may point anywhere except into a local that never escapes.
  const Address &obj = isObject(x) ? x : y;
  if (obj.kind == BaseKind::Local && isNonEscapingLocal(obj.root))
    return false;
  return true;
}

bool LoopAnalysis::isContainerHeaderAddress(mlir::Value addr) {
  mlir::ModuleOp mod = func->getParentOfType<mlir::ModuleOp>();
  while (auto gm = addr.getDefiningOp<cir::GetMemberOp>()) {
    if (getContainerFamily(pointeeOf(gm.getAddr()), mod))
      return true;
    addr = gm.getAddr();
  }
  return false;
}

bool LoopAnalysis::loadMayChange(cir::LoadOp load, const LoopEffects &eff,
                                 cir::ForOp loop) {
  return mayBeWritten(decompose(load.getAddr()), typeSize(load.getType()), eff,
                      loop, isContainerHeaderAddress(load.getAddr()));
}

bool LoopAnalysis::mayBeWritten(const Address &a, int64_t size,
                                const LoopEffects &eff, cir::ForOp loop,
                                bool isHeader) {
  if (a.kind == BaseKind::Unknown)
    return true;
  // The induction variables of this loop and the loops in it change.
  if (a.kind == BaseKind::Local)
    for (auto &[l, s] : shapes)
      if (loop->isAncestor(l) && s.ivAlloca.getResult() == a.root)
        return true;
  Access probe;
  probe.addr = a;
  probe.size = size;
  probe.isContainerHeader = isHeader;
  for (const Access &w : eff.accesses) {
    if (!w.write || w.iterationPrivate)
      continue;
    if (mayAlias(w, probe))
      return true;
  }
  if (eff.unknownCall &&
      !(a.kind == BaseKind::Local && isNonEscapingLocal(a.root)))
    return true;
  if (a.kind == BaseKind::Pointer && a.root.getDefiningOp<cir::AllocaOp>()) {
    // A pointer value read from a local: the local must not change either.
    Address holder;
    holder.kind = BaseKind::Local;
    holder.root = a.root;
    holder.offset = Affine::constantOf(0);
    if (mayBeWritten(holder, 8, eff, loop))
      return true;
  }
  return false;
}

bool LoopAnalysis::containerHeaderInvariant(const Address &object,
                                            const LoopEffects &eff,
                                            cir::ForOp loop) {
  if (object.kind == BaseKind::Unknown)
    return false;
  // The header is the container object's own bytes.
  return !mayBeWritten(object, /*size=*/64, eff, loop, /*isHeader=*/true);
}

/// True when `call` (already classified as a `ContainerCall`) cannot throw,
/// trap, or mutate non-local memory: either the call is marked `nothrow`, or
/// it is a direct non-exception empty-cleanup call to a non-interposable
/// defined function whose body (walking direct non-interposable helpers up to
/// depth 4) consists strictly of allowlisted straight-line read-only ops and
/// entry-block alloca stores. This covers audited container methods that omit
/// `noexcept` (such as `folly::Range::size()` and `operator[]` under
/// `-DNDEBUG`) while rejecting atomics, copies, longjmp, loops, traps, and
/// external calls.
bool LoopAnalysis::isNoThrowContainerCallBody(cir::FuncOp fn, unsigned depth) {
  if (!fn || fn.isDeclaration() || fn.getAliasee() || depth > 4 ||
      fn->hasAttr("cir.ifunc") || fn.getBody().empty())
    return false;
  if (depth == 0)
    if (auto it = noThrowCache.find(fn.getOperation());
        it != noThrowCache.end())
      return it->second;
  cir::GlobalLinkageKind linkage = fn.getLinkage();
  auto record = [&](bool result) {
    if (depth == 0)
      noThrowCache[fn.getOperation()] = result;
    return result;
  };
  if (cir::isInterposableLinkage(linkage) ||
      linkage == cir::GlobalLinkageKind::AvailableExternallyLinkage)
    return record(false);
  if (linkage == cir::GlobalLinkageKind::ExternalLinkage && !fn.getDsoLocal() &&
      fn.getGlobalVisibility() == cir::VisibilityKind::Default)
    return record(false);
  mlir::Block *entry = &fn.getBody().front();
  auto isTerminateOnlyCatch = [](mlir::Region &r) {
    if (!r.hasOneBlock())
      return false;
    mlir::Block &b = r.front();
    if (!mlir::isa<cir::UnreachableOp>(b.getTerminator()))
      return false;
    for (mlir::Operation &op : b.without_terminator()) {
      if (mlir::isa<cir::CatchParamOp>(op))
        continue;
      if (auto c = mlir::dyn_cast<cir::CallOp>(op);
          c && !c.isIndirect() &&
          c.getCalleeAttr().getValue() == "_ZSt9terminatev")
        continue;
      return false;
    }
    return true;
  };
  auto isTrivialYieldRegion = [](mlir::Region &r) {
    if (r.empty())
      return true;
    return r.hasOneBlock() && r.front().without_terminator().empty() &&
           mlir::isa<cir::YieldOp>(r.front().getTerminator());
  };
  std::function<bool(mlir::Region &, bool)> checkRegion =
      [&](mlir::Region &region, bool insideSyntheticTerminateTry) -> bool {
    bool ok = true;
    region.walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
      if (!ok)
        return mlir::WalkResult::interrupt();
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
                    cir::CmpOp, cir::SelectOp, cir::ExpectOp, cir::GetMemberOp,
                    cir::BaseClassAddrOp, cir::GetElementOp, cir::PtrStrideOp,
                    cir::PtrDiffOp, cir::GetBitfieldOp, cir::ScopeOp, cir::IfOp,
                    cir::TernaryOp, cir::YieldOp, cir::ReturnOp,
                    cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        return mlir::WalkResult::advance();
      // A `cir.get_global` with memory effects stands for the initializer call
      // that LoweringPrepare puts in front of it.
      if (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(op))
        return mlir::WalkResult::advance();
      if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
        if (tryOp.getSynthetic() && tryOp.getHandlerRegions().size() == 1 &&
            isTerminateOnlyCatch(tryOp.getHandlerRegions().front()) &&
            checkRegion(tryOp.getTryRegion(),
                        /*insideSyntheticTerminateTry=*/true))
          return mlir::WalkResult::skip();
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      if (auto bin = mlir::dyn_cast<cir::BinOp>(op)) {
        if (bin.getKind() != cir::BinOpKind::Div &&
            bin.getKind() != cir::BinOpKind::Rem)
          return mlir::WalkResult::advance();
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (!ld.getIsVolatile() && !ld.getMemOrder())
          return mlir::WalkResult::advance();
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        auto alloca = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (alloca && alloca->getBlock() == entry && !st.getIsVolatile() &&
            !st.getMemOrder())
          return mlir::WalkResult::advance();
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      if (auto c = mlir::dyn_cast<cir::CallOp>(op)) {
        bool allowedException =
            !c.getException() || (insideSyntheticTerminateTry &&
                                  isTrivialYieldRegion(c.getCleanup()));
        if (!c.isIndirect() && allowedException &&
            isTrivialYieldRegion(c.getCleanup())) {
          auto callee = symbolTable.lookupNearestSymbolFrom<cir::FuncOp>(
              c, c.getCalleeAttr());
          if (isNoThrowContainerCallBody(callee, depth + 1))
            return mlir::WalkResult::skip();
        }
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      ok = false;
      return mlir::WalkResult::interrupt();
    });
    return ok;
  };
  return record(
      checkRegion(fn.getBody(), /*insideSyntheticTerminateTry=*/false));
}

bool LoopAnalysis::isNoThrowContainerCall(cir::CallOp call) {
  if (call.getNothrow())
    return true;
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty())
    return false;
  auto callee = symbolTable.lookupNearestSymbolFrom<cir::FuncOp>(
      call, call.getCalleeAttr());
  return isNoThrowContainerCallBody(callee);
}

bool LoopAnalysis::isInvariant(
    mlir::Value v, cir::ForOp loop, const LoopEffects &eff,
    llvm::SmallVectorImpl<mlir::Operation *> &toHoist, Reject &why) {
  if (!isInsideValue(v, loop.getOperation()))
    return true;
  mlir::Operation *def = v.getDefiningOp();
  if (!def || def->getBlock() != &loop.getCond().front()) {
    why = Reject::BoundNotInvariant;
    return false;
  }
  if (llvm::is_contained(toHoist, def))
    return true;
  auto operandsInvariant = [&]() {
    for (mlir::Value o : def->getOperands())
      if (!isInvariant(o, loop, eff, toHoist, why))
        return false;
    return true;
  };
  if (mlir::isa<cir::ConstantOp>(def)) {
    toHoist.push_back(def);
    return true;
  }
  if (mlir::isa<cir::BinOp, cir::UnaryOp, cir::CastOp, cir::CmpOp,
                cir::SelectOp, cir::GetMemberOp, cir::GetElementOp,
                cir::PtrStrideOp, cir::PtrDiffOp>(def) ||
      (mlir::isa<cir::GetGlobalOp>(def) && mlir::isMemoryEffectFree(def)) ||
      cir::loopopt::isPureMathOrBitBuiltinOp(def)) {
    if (!operandsInvariant())
      return false;
    toHoist.push_back(def);
    return true;
  }
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (ld.getIsVolatile() || ld.getMemOrder() ||
        !isInvariant(ld.getAddr(), loop, eff, toHoist, why))
      return false;
    if (loadMayChange(ld, eff, loop)) {
      why = Reject::BoundNotInvariant;
      return false;
    }
    toHoist.push_back(def);
    return true;
  }
  if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(def)) {
    if (intr->getNumResults() != 1 || !isPureLLVMIntrinsic(intr) ||
        !operandsInvariant()) {
      why = Reject::BoundNotInvariant;
      return false;
    }
    toHoist.push_back(def);
    return true;
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    mlir::ModuleOp mod = func->getParentOfType<mlir::ModuleOp>();
    if (getStdBitsetSizeExtent(call, mod)) {
      if (!operandsInvariant())
        return false;
      toHoist.push_back(def);
      return true;
    }
    // An element access such as the `m[i]` of `j < m[i].size()` is
    // invariant too when its index is and the container keeps its buffer:
    // it names the same element in every iteration. Evaluated before the
    // loop, its check runs where the first condition would have run it.
    std::optional<ContainerCall> cc = classifyContainerCall(call);
    if (!cc || !isNoThrowContainerCall(call)) {
      why = Reject::BoundNotInvariant;
      return false;
    }
    if (!operandsInvariant())
      return false;
    bool fixedSize =
        cc->member == ContainerMember::Size &&
        (cc->family == ContainerFamily::Array ||
         (cc->family == ContainerFamily::Span &&
          getStdSpanStaticExtent(pointeeOf(cc->object), mod).has_value()));
    if (!fixedSize &&
        !containerHeaderInvariant(decompose(cc->object), eff, loop)) {
      why = Reject::BoundContainerMayChange;
      return false;
    }
    toHoist.push_back(def);
    return true;
  }
  why = Reject::BoundNotInvariant;
  return false;
}
