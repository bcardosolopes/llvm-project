//===- LoopOpt.cpp - Structured C++ loop transforms on ClangIR ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Loops a transform changes are raised into `scf.for` with their CIR body
// kept: the induction variable becomes a signless integer block argument and
// one `builtin.unrealized_conversion_cast` bridges it into CIR's integer
// type. MLIR's loop utilities then work on the loop (full unroll, sibling
// fusion), and the result is lowered back to `cir.for` with a local
// induction variable, the form CIRGen emits, so flattening, mem2reg and the
// LLVM path see nothing new. Loops no transform changes are not touched.
//
//===----------------------------------------------------------------------===//

#include "LoopAnalysis.h"
#include "PassDetail.h"
#include "StdLibrary.h"
#include "StdLibraryModel.h"
#include "StructuredInliner.h"

#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/Dialect/SCF/Utils/Utils.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/PatternMatch.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <limits>

using namespace mlir;
using namespace cir;
using namespace cir::loopopt;

namespace mlir {
#define GEN_PASS_DEF_LOOPOPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

// Named apart from the pass (`cir-loop-opt`), which cir-opt registers as its
// own command-line flag.
static llvm::cl::list<std::string> clLoopOpt(
    "clangir-loop-opt", llvm::cl::CommaSeparated, llvm::cl::Hidden,
    llvm::cl::desc("Run the ClangIR structured-loop transforms: bounds, "
                   "interchange, licm, unroll, fuse, parallel, census, "
                   "remarks or all; object-model and array-bounds add "
                   "language rules, callee-facts reads small callees, "
                   "inline inlines callees where the transforms then fire"));

static llvm::cl::opt<bool>
    clLoopOptRemarks("clangir-loop-opt-remarks", llvm::cl::Hidden,
                     llvm::cl::desc("Emit a remark per loop for "
                                    "-clangir-loop-opt"));

static llvm::cl::opt<std::string> clLoopOptCensusFile(
    "clangir-loop-opt-census-file", llvm::cl::Hidden,
    llvm::cl::desc("Append one JSON line per loop to this file"));

namespace {

std::optional<int64_t> constIntOf(mlir::Value v) {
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

mlir::Type pointee(mlir::Value v) {
  auto p = mlir::dyn_cast<cir::PointerType>(v.getType());
  return p ? p.getPointee() : mlir::Type();
}

//===----------------------------------------------------------------------===//
// The bridge between CIR integers and SCF's signless integers
//===----------------------------------------------------------------------===//

mlir::IntegerType signlessOf(cir::IntType t) {
  return mlir::IntegerType::get(t.getContext(), t.getWidth());
}

mlir::Value toSignless(mlir::OpBuilder &b, mlir::Location loc, mlir::Value v) {
  auto ty = mlir::cast<cir::IntType>(v.getType());
  if (std::optional<int64_t> c = constIntOf(v))
    return mlir::arith::ConstantIntOp::create(b, loc, signlessOf(ty), *c);
  return mlir::UnrealizedConversionCastOp::create(b, loc, signlessOf(ty), v)
      .getResult(0);
}

/// A signless integer computed only from arith constants, folded at its own
/// width, where it wraps as the arith ops do.
std::optional<llvm::APInt> foldSignless(mlir::Value v) {
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return std::nullopt;
  if (auto c = mlir::dyn_cast<mlir::arith::ConstantOp>(def))
    if (auto i = mlir::dyn_cast<mlir::IntegerAttr>(c.getValue()))
      return i.getValue();
  auto bin = [&](auto fn) -> std::optional<llvm::APInt> {
    std::optional<llvm::APInt> l = foldSignless(def->getOperand(0));
    std::optional<llvm::APInt> r = foldSignless(def->getOperand(1));
    if (!l || !r || l->getBitWidth() != r->getBitWidth())
      return std::nullopt;
    return fn(*l, *r);
  };
  using llvm::APInt;
  if (mlir::isa<mlir::arith::AddIOp>(def))
    return bin([](const APInt &a, const APInt &b) { return a + b; });
  if (mlir::isa<mlir::arith::SubIOp>(def))
    return bin([](const APInt &a, const APInt &b) { return a - b; });
  if (mlir::isa<mlir::arith::MulIOp>(def))
    return bin([](const APInt &a, const APInt &b) { return a * b; });
  return std::nullopt;
}

/// The CIR integer of type `ty` that a signless value stands for.
mlir::Value toCIR(mlir::OpBuilder &b, mlir::Location loc, mlir::Value v,
                  cir::IntType ty) {
  if (std::optional<llvm::APInt> c = foldSignless(v))
    return cir::ConstantOp::create(
        b, loc, cir::IntAttr::get(ty, c->zextOrTrunc(ty.getWidth())));
  if (auto cast = v.getDefiningOp<mlir::UnrealizedConversionCastOp>())
    if (cast->getNumOperands() == 1 && cast->getOperand(0).getType() == ty)
      return cast->getOperand(0);
  return mlir::UnrealizedConversionCastOp::create(b, loc, ty, v).getResult(0);
}

/// Replace every bridge cast in `func` by plain CIR, and drop the arith ops
/// left dead. Returns false if a bridge could not be removed, which would be
/// a bug in a transform: the caller fails the pass.
bool removeBridges(cir::FuncOp func) {
  bool changed = true;
  while (changed) {
    changed = false;
    llvm::SmallVector<mlir::UnrealizedConversionCastOp> casts;
    func.walk([&](mlir::UnrealizedConversionCastOp c) { casts.push_back(c); });
    for (mlir::UnrealizedConversionCastOp c : casts) {
      if (c->getNumOperands() != 1 || c->getNumResults() != 1)
        return false;
      mlir::Value in = c->getOperand(0);
      mlir::Value out = c->getResult(0);
      auto outTy = mlir::dyn_cast<cir::IntType>(out.getType());
      if (outTy) {
        mlir::OpBuilder b(c);
        if (std::optional<llvm::APInt> k = foldSignless(in)) {
          out.replaceAllUsesWith(cir::ConstantOp::create(
              b, c.getLoc(),
              cir::IntAttr::get(outTy, k->zextOrTrunc(outTy.getWidth()))));
          c.erase();
          changed = true;
          continue;
        }
        if (auto inner = in.getDefiningOp<mlir::UnrealizedConversionCastOp>())
          if (inner->getNumOperands() == 1 &&
              inner->getOperand(0).getType() == outTy) {
            out.replaceAllUsesWith(inner->getOperand(0));
            c.erase();
            changed = true;
            continue;
          }
      }
      if (out.use_empty()) {
        c.erase();
        changed = true;
      }
    }
    llvm::SmallVector<mlir::Operation *> dead;
    func.walk([&](mlir::Operation *op) {
      if (op->getDialect() &&
          mlir::isa<mlir::arith::ArithDialect>(op->getDialect()) &&
          op->use_empty())
        dead.push_back(op);
    });
    for (mlir::Operation *op : dead) {
      op->erase();
      changed = true;
    }
  }
  // Constants the raised bounds no longer use.
  llvm::SmallVector<cir::ConstantOp> deadConsts;
  func.walk([&](cir::ConstantOp c) {
    if (c->use_empty())
      deadConsts.push_back(c);
  });
  for (cir::ConstantOp c : deadConsts)
    c.erase();
  bool clean = true;
  func.walk([&](mlir::Operation *op) {
    if (mlir::isa<mlir::UnrealizedConversionCastOp, mlir::scf::ForOp>(op) ||
        (op->getDialect() &&
         mlir::isa<mlir::arith::ArithDialect>(op->getDialect())))
      clean = false;
  });
  return clean;
}

//===----------------------------------------------------------------------===//
// Raising to scf.for and lowering back
//===----------------------------------------------------------------------===//

struct RaisedLoop {
  mlir::scf::ForOp loop;
  cir::IntType ivType;
  mlir::DictionaryAttr loopHint;
  std::string ivName;
  uint64_t ivAlign = 0;
  bool nsw = false;
};

/// Move a recognized `cir.for` into an `scf.for` with the same body. The
/// bound computation moves before the loop first.
RaisedLoop raise(LoopShape &s, cir::IntType rangeIVType = {}) {
  cir::ForOp loop = s.loop;
  mlir::MLIRContext *ctx = loop.getContext();
  mlir::Location loc = loop.getLoc();
  CIRBaseBuilderTy b(*ctx);
  b.setInsertionPoint(loop);

  RaisedLoop r;
  r.loopHint = loop.getLoopHintAttr();
  for (mlir::Operation *op : s.boundOps)
    op->moveBefore(loop);

  mlir::Value lb, ub;
  int64_t step = 1;
  mlir::Value beginPtr;
  if (s.kind == LoopKind::Counted) {
    r.ivType = s.ivType;
    r.ivName = s.ivAlloca.getName().str();
    r.ivAlign = s.ivAlloca.getAlignment().value_or(0);
    r.nsw = s.ivType.isSigned();
    lb = s.lowerBound;
    ub = s.upperBound;
    if (s.narrowBound) {
      // The condition compares the extended induction variable with a wider
      // bound. The loop runs from lb while i < n, and i cannot pass the
      // largest value of its type without overflowing, which is undefined:
      // clamp n to [lb, max] in the wide type before narrowing it, so that a
      // negative or wide n does not wrap to a positive one. An inclusive
      // bound gets its 1 added after narrowing, so it is clamped to
      // [lb - 1, max - 1]. The start is a constant at least 0. An unsigned
      // n is never below 0, and lb - 1 = -1 would wrap to its largest value,
      // so it gets the lower clamp only above 0.
      auto wideTy = mlir::cast<cir::IntType>(ub.getType());
      int64_t shift = s.inclusive ? 1 : 0;
      llvm::APInt ivMax = llvm::APInt::getSignedMaxValue(s.ivType.getWidth())
                              .sext(wideTy.getWidth()) -
                          shift;
      std::optional<int64_t> lbC = constIntOf(lb), ubC = constIntOf(ub);
      assert(lbC && *lbC >= 0 && "a narrow bound's loop starts at a constant");
      if (ubC) {
        int64_t clamped = std::min(std::max(*ubC, *lbC - shift),
                                   (int64_t)ivMax.getSExtValue());
        ub = b.getConstantInt(loc, s.ivType, clamped);
      } else {
        int64_t lowest = *lbC - shift;
        if (wideTy.isSigned() || lowest > 0) {
          mlir::Value lbWide = b.getConstantInt(loc, wideTy, lowest);
          mlir::Value below =
              b.createCompare(loc, cir::CmpOpKind::lt, ub, lbWide);
          ub = b.createSelect(loc, below, lbWide, ub);
        }
        mlir::Value maxWide =
            cir::ConstantOp::create(b, loc, cir::IntAttr::get(wideTy, ivMax));
        mlir::Value above =
            b.createCompare(loc, cir::CmpOpKind::gt, ub, maxWide);
        ub = b.createSelect(loc, above, maxWide, ub);
        ub = b.createIntCast(ub, s.ivType);
      }
    }
    if (s.inclusive && constIntOf(ub)) {
      ub = b.getConstantInt(loc, s.ivType, *constIntOf(ub) + 1);
    } else if (s.inclusive) {
      mlir::Value one = b.getConstantInt(loc, s.ivType, 1);
      ub = s.ivType.isSigned()
               ? b.createAdd(loc, ub, one, OverflowBehavior::NoSignedWrap)
               : b.createAdd(loc, ub, one);
    }
    step = s.step;
  } else {
    auto s64 = cir::IntType::get(ctx, 64, /*isSigned=*/true);
    // A range fused with a counted loop takes that loop's induction type; the
    // element count end - begin fits it, as the counted loop's own bound does.
    cir::IntType ivTy = rangeIVType ? rangeIVType : s64;
    r.ivType = ivTy;
    r.ivName = "loop.idx";
    r.ivAlign = ivTy.getWidth() / 8;
    r.nsw = ivTy.isSigned();
    auto elemPtr = [&](cir::AllocaOp iter) -> mlir::Value {
      if (!s.wrapIter)
        return b.createLoad(loc, iter.getResult());
      auto rec = mlir::cast<cir::RecordType>(iter.getAllocaType());
      mlir::Value field =
          b.createGetMember(loc, cir::PointerType::get(rec.getMembers()[0]),
                            iter.getResult(), "__i_", 0);
      return b.createLoad(loc, field);
    };
    beginPtr = elemPtr(s.ivAlloca);
    lb = b.getConstantInt(loc, ivTy, 0);
    if (s.constTripCount) {
      ub = b.getConstantInt(loc, ivTy, *s.constTripCount);
    } else {
      mlir::Value endPtr = elemPtr(s.endAlloca);
      ub = cir::PtrDiffOp::create(b, loc, s64, endPtr, beginPtr);
      if (ivTy != s64)
        ub = b.createIntCast(ub, ivTy);
    }
  }
  mlir::Value lbS = toSignless(b, loc, lb);
  mlir::Value ubS = toSignless(b, loc, ub);
  mlir::Value stepS =
      mlir::arith::ConstantIntOp::create(b, loc, signlessOf(r.ivType), step);
  auto f = mlir::scf::ForOp::create(b, loc, lbS, ubS, stepS, mlir::ValueRange{},
                                    nullptr, r.ivType.isUnsigned());
  b.setInsertionPointToStart(f.getBody());
  mlir::Value iv = mlir::UnrealizedConversionCastOp::create(b, loc, r.ivType,
                                                            f.getInductionVar())
                       .getResult(0);
  mlir::Value elem;
  if (s.kind == LoopKind::PointerRange)
    elem = b.createPtrStride(loc, beginPtr, iv, cir::GEPNoWrapFlags::inbounds);

  mlir::Block &body = loop.getBody().front();
  mlir::Operation *term = f.getBody()->getTerminator();
  for (mlir::Operation &op : llvm::make_early_inc_range(body))
    if (!mlir::isa<cir::YieldOp>(op))
      op.moveBefore(term);
  for (mlir::Operation *read : s.ivReads) {
    if (!f->isAncestor(read))
      continue;
    read->getResult(0).replaceAllUsesWith(s.kind == LoopKind::Counted ? iv
                                                                      : elem);
    read->erase();
  }
  s.ivReads.clear();
  loop.erase();
  if (s.kind == LoopKind::Counted) {
    // The induction variable's local is now dead.
    cir::AllocaOp a = s.ivAlloca;
    for (mlir::Operation *user : llvm::make_early_inc_range(a->getUsers())) {
      // An auto-init bitcast feeds a memset.
      for (mlir::Operation *u : llvm::make_early_inc_range(user->getUsers()))
        u->erase();
      user->erase();
    }
    a.erase();
  }
  r.loop = f;
  return r;
}

/// Lower an `scf.for` with a CIR body back to `cir.for`, the shape CIRGen
/// emits for `for (T i = lb; i < ub; i += step)`.
void lowerBack(RaisedLoop &r) {
  mlir::scf::ForOp f = r.loop;
  mlir::MLIRContext *ctx = f.getContext();
  mlir::Location loc = f.getLoc();
  CIRBaseBuilderTy b(*ctx);
  b.setInsertionPoint(f);
  cir::IntType ty = r.ivType;
  mlir::Value lb = toCIR(b, loc, f.getLowerBound(), ty);
  mlir::Value ub = toCIR(b, loc, f.getUpperBound(), ty);
  mlir::Value step = toCIR(b, loc, f.getStep(), ty);
  auto ptrTy = cir::PointerType::get(ty);
  auto iv = cir::AllocaOp::create(
      b, loc, ptrTy, ty, r.ivName,
      b.getI64IntegerAttr(r.ivAlign ? r.ivAlign : ty.getWidth() / 8));
  b.createStore(loc, lb, iv);
  mlir::Block *bodyBlock = nullptr;
  auto forOp = b.createFor(
      loc,
      [&](mlir::OpBuilder &ob, mlir::Location l) {
        CIRBaseBuilderTy cb(ob);
        mlir::Value i = cb.createLoad(l, iv);
        mlir::Value c = cb.createCompare(l, cir::CmpOpKind::lt, i, ub);
        cir::ConditionOp::create(ob, l, c);
      },
      [&](mlir::OpBuilder &ob, mlir::Location l) {
        bodyBlock = ob.getBlock();
        cir::YieldOp::create(ob, l);
      },
      [&](mlir::OpBuilder &ob, mlir::Location l) {
        CIRBaseBuilderTy cb(ob);
        mlir::Value i = cb.createLoad(l, iv);
        mlir::Value n =
            r.nsw ? cb.createAdd(l, i, step, OverflowBehavior::NoSignedWrap)
                  : cb.createAdd(l, i, step);
        cb.createStore(l, n, iv);
        cir::YieldOp::create(ob, l);
      });
  if (r.loopHint)
    forOp.setLoopHintAttr(r.loopHint);
  b.setInsertionPointToStart(bodyBlock);
  mlir::Value i = b.createLoad(loc, iv);
  mlir::Value iS =
      mlir::UnrealizedConversionCastOp::create(b, loc, signlessOf(ty), i)
          .getResult(0);
  f.getInductionVar().replaceAllUsesWith(iS);
  mlir::Operation *term = bodyBlock->getTerminator();
  for (mlir::Operation &op :
       llvm::make_early_inc_range(f.getBody()->without_terminator()))
    op.moveBefore(term);
  f.erase();
}

//===----------------------------------------------------------------------===//
// The pass
//===----------------------------------------------------------------------===//

struct Stats {
  unsigned loops = 0, recognized = 0, counted = 0, ranges = 0;
  unsigned boundsHoisted = 0, checkedIndexRemoved = 0;
  unsigned unrolled = 0, fused = 0, interchanged = 0, parallel = 0;
  unsigned loadsHoisted = 0;
  /// Each full unroll: the loop's location and its unrolled and rolled
  /// cost estimates.
  struct Unroll {
    mlir::Location loc;
    int64_t unrolled, rolled;
  };
  llvm::SmallVector<Unroll> unrollLog;
};

struct LoopOptPass : public impl::LoopOptBase<LoopOptPass> {
  using LoopOptBase::LoopOptBase;

  bool doBounds = false, doUnroll = false, doFuse = false,
       doInterchange = false, doParallel = false, doCensus = false,
       doLicm = false, objectModel = false, doInline = false,
       arrayBounds = false, doCalleeFacts = false;
  bool remarksOn = false;
  std::string censusFile;
  Stats stats;

  void setFromCommandLine() {
    for (const std::string &t : clLoopOpt)
      transforms.push_back(t);
    remarks = clLoopOptRemarks;
    censusFile = clLoopOptCensusFile;
    if (cir::structuredInlinePolicyFromCommandLine() ==
        cir::StructuredInlinePolicy::Fires)
      transforms.push_back("inline");
    inlineThreshold = cir::structuredInlineThresholdFromCommandLine();
  }

  void runOnOperation() override;
  void runOnFunction(cir::FuncOp func, const mlir::DataLayout &dl);
  bool inlineWhereTransformsFire(cir::FuncOp func, const mlir::DataLayout &dl,
                                 mlir::SymbolTable &symbols);
  unsigned evaluate(cir::FuncOp f, const mlir::DataLayout &dl,
                    mlir::SymbolTable &symbols,
                    const llvm::DenseMap<mlir::Attribute, int64_t> &rolled);
  llvm::DenseMap<mlir::Attribute, int64_t>
  rolledCosts(cir::FuncOp f, const mlir::DataLayout &dl);

  bool transformBounds(cir::FuncOp func, const mlir::DataLayout &dl);
  bool transformUnroll(cir::FuncOp func, const mlir::DataLayout &dl);
  bool transformFuse(cir::FuncOp func, const mlir::DataLayout &dl);
  bool transformParallel(cir::FuncOp func, const mlir::DataLayout &dl);
  bool transformInterchange(cir::FuncOp func, const mlir::DataLayout &dl);
  bool transformLicm(cir::FuncOp func, const mlir::DataLayout &dl);
  void census(cir::FuncOp func, const mlir::DataLayout &dl);

  void remark(mlir::Operation *op, const llvm::Twine &msg) {
    if (remarksOn)
      mlir::emitRemark(op->getLoc()) << "[CIR-PASS:cir-loop-opt] " << msg;
  }
  void missed(mlir::Operation *op, const llvm::Twine &msg) {
    if (remarksOn)
      mlir::emitRemark(op->getLoc())
          << "[CIR-PASS-MISSED:cir-loop-opt] " << msg;
  }
};

/// All `cir.for` ops of `func`, outermost first.
llvm::SmallVector<cir::ForOp> forLoops(cir::FuncOp func) {
  llvm::SmallVector<cir::ForOp> loops;
  func.walk<mlir::WalkOrder::PreOrder>(
      [&](cir::ForOp l) { loops.push_back(l); });
  return loops;
}

/// Recognize every loop of `func`, outermost first.
void recognizeAll(
    LoopAnalysis &la, cir::FuncOp func,
    llvm::DenseMap<mlir::Operation *, Reject> *rejects = nullptr) {
  for (cir::ForOp l : forLoops(func)) {
    Reject why;
    if (!la.recognize(l, why) && rejects)
      (*rejects)[l.getOperation()] = why;
  }
}

bool containsLoop(cir::ForOp l) {
  bool found = false;
  l.getBody().walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::LoopOpInterface>(op))
      found = true;
  });
  return found;
}

//===----------------------------------------------------------------------===//
// bounds: invariant container bounds and checked-index removal
//===----------------------------------------------------------------------===//

/// Clone the computation of `v` before `loop` when it is a pure computation
/// or a load from a local the loop does not write.
mlir::Value materializeBefore(mlir::Value v, cir::ForOp loop, LoopAnalysis &la,
                              const LoopEffects &eff, mlir::IRMapping &map) {
  if (map.contains(v))
    return map.lookup(v);
  mlir::Operation *def = v.getDefiningOp();
  if (!def || !loop->isAncestor(def))
    return v;
  if (def->getNumRegions() != 0)
    return {};
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (ld.getIsVolatile() || ld.getMemOrder() ||
        la.loadMayChange(ld, eff, loop))
      return {};
  } else if (!mlir::isa<cir::ConstantOp, cir::GetMemberOp, cir::CastOp,
                        cir::PtrStrideOp, cir::GetElementOp, cir::BinOp>(def)) {
    return {};
  }
  for (mlir::Value o : def->getOperands())
    if (!materializeBefore(o, loop, la, eff, map))
      return {};
  mlir::OpBuilder b(loop);
  mlir::Operation *c = b.clone(*def, map);
  return c->getResult(0);
}

/// `std::array<T, N>::operator[](i)` checks i < N. With i an affine
/// function of one counted loop's induction variable whose whole range stays
/// inside [0, N), the check always passes: use the element address.
unsigned removeArrayChecks(LoopShape &s, LoopAnalysis &la) {
  if (s.kind != LoopKind::Counted || !s.constTripCount ||
      *s.constTripCount <= 0)
    return 0;
  std::optional<int64_t> lb = constIntOf(s.lowerBound);
  if (!lb)
    return 0;
  // In 128 bits, where no product or sum of 64-bit values overflows.
  __int128 first = *lb,
           last = first + (__int128)(*s.constTripCount - 1) * s.step;
  llvm::SmallVector<cir::CallOp> calls;
  s.loop.getBody().walk([&](cir::CallOp call) {
    if (call.getException() || !call.getCleanup().empty() ||
        call->hasAttr("cir.share_synthetic_cleanup"))
      return;
    std::optional<ContainerCall> cc = classifyContainerCall(call);
    if (!cc || cc->member != ContainerMember::Index ||
        cc->family != ContainerFamily::Array)
      return;
    auto rec = mlir::dyn_cast_or_null<cir::RecordType>(pointee(cc->object));
    if (!rec || rec.isIncomplete() || rec.getNumElements() != 1 ||
        !mlir::isa<cir::ArrayType>(rec.getMembers()[0]))
      return;
    std::optional<uint64_t> n = getStdArrayExtent(
        pointee(cc->object), call->getParentOfType<mlir::ModuleOp>());
    Affine idx = la.affineOf(call.getArgOperands()[cc->indexOperand]);
    if (!n || !idx.valid || idx.symbol || idx.terms.size() != 1 ||
        idx.terms[0].first != s.loop.getOperation())
      return;
    __int128 c = idx.terms[0].second;
    __int128 lo = std::min(c * first, c * last) + idx.constant;
    __int128 hi = std::max(c * first, c * last) + idx.constant;
    if (lo < 0 || hi >= (__int128)*n)
      return;
    calls.push_back(call);
  });
  for (cir::CallOp call : calls) {
    CIRBaseBuilderTy b(*call.getContext());
    b.setInsertionPoint(call);
    mlir::Value object = call.getArgOperands()[0];
    auto rec = mlir::cast<cir::RecordType>(pointee(object));
    auto arrTy = mlir::cast<cir::ArrayType>(rec.getMembers()[0]);
    llvm::StringRef fieldName = "__elems_";
    if (auto ast = rec.getAst())
      if (const clang::RecordDecl *rd = ast.getRawDecl())
        if (auto fi = rd->field_begin();
            fi != rd->field_end() && fi->getIdentifier())
          fieldName = fi->getName();
    mlir::Value elems = b.createGetMember(
        call.getLoc(), cir::PointerType::get(arrTy), object, fieldName, 0);
    mlir::Value first =
        b.createCast(call.getLoc(), cir::CastKind::array_to_ptrdecay, elems,
                     cir::PointerType::get(arrTy.getElementType()));
    mlir::Value elem =
        b.createPtrStride(call.getLoc(), first, call.getArgOperands()[1],
                          cir::GEPNoWrapFlags::inbounds);
    if (elem.getType() != call.getResult().getType())
      elem = b.createBitcast(call.getLoc(), elem, call.getResult().getType());
    call.getResult().replaceAllUsesWith(elem);
    call.erase();
  }
  return calls.size();
}

bool LoopOptPass::transformBounds(cir::FuncOp func,
                                  const mlir::DataLayout &dl) {
  LoopAnalysis la(func, dl, objectModel);
  la.allowInPlace = true;
  recognizeAll(la, func);
  bool changed = false;
  for (auto &[op, s] : la.shapes) {
    if (s.kind != LoopKind::Counted)
      continue;
    if (unsigned n = removeArrayChecks(s, la)) {
      stats.checkedIndexRemoved += n;
      changed = true;
      remark(op, llvm::Twine("replaced ") + llvm::Twine(n) +
                     " checked std::array operator[] call(s) by element "
                     "addresses");
    }
    cir::ForOp loop = s.loop;
    if (!s.boundOps.empty()) {
      for (mlir::Operation *b : s.boundOps)
        b->moveBefore(loop);
      ++stats.boundsHoisted;
      changed = true;
      remark(loop, "moved the loop bound out of the condition");
    }
    if (!s.boundCall || s.boundCall->member != ContainerMember::Size ||
        (!isVectorFamily(s.boundCall->family) &&
         s.boundCall->family != ContainerFamily::Span &&
         s.boundCall->family != ContainerFamily::BasicString &&
         s.boundCall->family != ContainerFamily::SmallVector) ||
        s.inclusive || s.step < 1)
      continue;
    if (mlir::Operation *objDef = s.boundCall->object.getDefiningOp();
        objDef && loop->isProperAncestor(objDef))
      continue;
    std::optional<int64_t> lb = constIntOf(s.lowerBound);
    if (!(lb && *lb >= 0) && !s.ivType.isUnsigned())
      continue;
    mlir::ModuleOp mod = func->getParentOfType<mlir::ModuleOp>();
    llvm::SmallVector<unsigned, 4> beginPath;
    if (isVectorFamily(s.boundCall->family))
      beginPath = getVectorBeginPath(pointee(s.boundCall->object), mod);
    else if (s.boundCall->family == ContainerFamily::Span)
      beginPath = getSpanBeginPath(pointee(s.boundCall->object), mod);
    else if (s.boundCall->family == ContainerFamily::BasicString)
      beginPath = getBasicStringBeginPath(pointee(s.boundCall->object), mod);

    cir::PointerType dataPtrTy;
    cir::FuncOp dataCallee;
    if (!beginPath.empty()) {
      // Resolve the pointer type at the end of `beginPath` so we only rewrite
      // calls whose result type matches the stored element pointer type.
      mlir::Type leafTy = pointee(s.boundCall->object);
      for (unsigned idx : beginPath) {
        auto rec = mlir::dyn_cast_or_null<cir::RecordType>(leafTy);
        if (!rec || rec.isIncomplete() || idx >= rec.getNumElements()) {
          leafTy = {};
          break;
        }
        leafTy = rec.getMembers()[idx];
      }
      dataPtrTy = mlir::dyn_cast_or_null<cir::PointerType>(leafTy);
      if (!dataPtrTy)
        continue;
    } else if (s.boundCall->family == ContainerFamily::SmallVector ||
               s.boundCall->family == ContainerFamily::BasicString) {
      // Inline-buffered containers without a fixed data-pointer field
      // (`folly::small_vector`, `libc++` `std::basic_string`): hoist a
      // verified non-throwing `data()` (or pointer-returning `begin()`)
      // defined in the module once before the loop.
      auto rec =
          mlir::dyn_cast_or_null<cir::RecordType>(pointee(s.boundCall->object));
      std::optional<cir::stdlib::StdRecordInfo> recInfo =
          rec ? cir::stdlib::classifyStdRecord(rec, mod) : std::nullopt;
      if (!recInfo || !cir::stdlib::isAudited(recInfo->family))
        continue;
      mlir::Type objPtrTy = s.boundCall->object.getType();
      for (cir::FuncOp cand : mod.getOps<cir::FuncOp>()) {
        llvm::StringRef sym = cand.getSymName();
        if (cand.isDeclaration() || cand.getAliasee() || sym.contains('.') ||
            cand.getNumArguments() != 1 ||
            cand.getArgumentTypes()[0] != objPtrTy)
          continue;
        auto retPtr = mlir::dyn_cast<cir::PointerType>(
            cand.getFunctionType().getReturnType());
        if (!retPtr)
          continue;
        std::optional<cir::stdlib::StdFnTag> tag =
            cir::stdlib::classifyFunction(cand);
        if (!tag || tag->family != recInfo->family ||
            (tag->member != cir::stdlib::StdMember::Data &&
             tag->member != cir::stdlib::StdMember::Begin))
          continue;
        if (!la.isNoThrowContainerCallBody(cand))
          continue;
        const auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            cir::stdlib::getFunctionDecl(cand));
        bool isConst = md && md->isConst();
        if (!dataCallee || isConst) {
          dataCallee = cand;
          dataPtrTy = retPtr;
          if (isConst)
            break;
        }
      }
      if (!dataCallee || !dataPtrTy)
        continue;
    } else {
      continue;
    }
    LoopEffects eff = la.effectsOf(loop);
    if (!la.containerHeaderInvariant(*s.container, eff, loop))
      continue;
    // Every `X[i]` on the bounding container with i the induction variable.
    llvm::SmallVector<cir::CallOp> checked;
    loop.getBody().walk([&](cir::CallOp call) {
      if (call.getException() || !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup"))
        return;
      std::optional<ContainerCall> cc = classifyContainerCall(call);
      if (!cc || cc->member != ContainerMember::Index ||
          cc->family != s.boundCall->family || call.getNumResults() != 1 ||
          call.getResult().getType() != dataPtrTy)
        return;
      Address obj = la.decompose(cc->object);
      if (!obj.sameBase(*s.container) || !obj.offset.valid ||
          !s.container->offset.valid ||
          obj.offset.constant != s.container->offset.constant ||
          !obj.offset.sameSymbolic(s.container->offset) ||
          obj.offset.dependsOnAnyLoop())
        return;
      Affine idx = la.affineOf(call.getArgOperands()[cc->indexOperand]);
      if (!idx.valid || idx.constant != 0 || idx.symbol ||
          idx.terms.size() != 1 || idx.terms[0].first != loop.getOperation() ||
          idx.terms[0].second != 1)
        return;
      checked.push_back(call);
    });
    if (checked.empty())
      continue;
    CIRBaseBuilderTy b(*func.getContext());
    b.setInsertionPoint(loop);
    mlir::Value data;
    if (!beginPath.empty()) {
      mlir::Value field = s.boundCall->object;
      for (auto [n, i] : llvm::enumerate(beginPath)) {
        auto rec = mlir::cast<cir::RecordType>(pointee(field));
        llvm::StringRef fieldName =
            n + 1 == beginPath.size() ? "__begin_" : "__layout_";
        if (auto ast = rec.getAst())
          if (const clang::RecordDecl *rd = ast.getRawDecl()) {
            unsigned k = 0;
            for (const clang::FieldDecl *fd : rd->fields()) {
              if (k == i && fd->getIdentifier()) {
                fieldName = fd->getName();
                break;
              }
              ++k;
            }
          }
        field = b.createGetMember(loop.getLoc(),
                                  cir::PointerType::get(rec.getMembers()[i]),
                                  field, fieldName, i);
      }
      data = b.createLoad(loop.getLoc(), field);
    } else {
      auto call =
          b.createCallOp(loop.getLoc(), dataCallee, {s.boundCall->object});
      call.setNothrow(true);
      data = call.getResult();
    }
    for (cir::CallOp call : checked) {
      b.setInsertionPoint(call);
      mlir::Value idx = call.getArgOperands()[1];
      mlir::Value elem = b.createPtrStride(call.getLoc(), data, idx,
                                           cir::GEPNoWrapFlags::inbounds);
      if (elem.getType() != call.getResult().getType())
        elem = b.createBitcast(call.getLoc(), elem, call.getResult().getType());
      call.getResult().replaceAllUsesWith(elem);
      call.erase();
      ++stats.checkedIndexRemoved;
    }
    changed = true;
    remark(loop, llvm::Twine("replaced ") + llvm::Twine(checked.size()) +
                     " checked operator[] call(s) by element addresses");
  }
  return changed;
}

//===----------------------------------------------------------------------===//
// unroll: fixed-trip loops whose unrolled body is no larger
//===----------------------------------------------------------------------===//

bool isPromotableScalar(mlir::Value root);

struct UnrollCost {
  int64_t rolled = 0;
  int64_t unrolled = 0;
};

UnrollCost unrollCost(LoopShape &s, LoopAnalysis &la, int64_t trip) {
  UnrollCost c;
  int64_t body = 0, bodyAfter = 0;
  llvm::SmallPtrSet<mlir::Operation *, 8> ivReads(s.ivReads.begin(),
                                                  s.ivReads.end());
  auto isLocalArray = [&](mlir::Value addr) {
    Address a = la.decompose(addr);
    if (a.kind != BaseKind::Local || !la.isNonEscapingLocal(a.root))
      return false;
    auto al = a.root.getDefiningOp<cir::AllocaOp>();
    return al && mlir::isa<cir::ArrayType>(al.getAllocaType()) &&
           a.offset.valid && a.offset.dependsOnAnyLoop();
  };
  // Values that change from one iteration to the next: the induction
  // variable and everything computed from it or from memory.
  llvm::DenseSet<mlir::Value> variant;
  s.loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    bool v = ivReads.contains(op) || mlir::isa<cir::LoadOp, cir::CallOp>(op) ||
             op->getNumRegions() != 0;
    for (mlir::Value o : op->getOperands())
      if (variant.contains(o))
        v = true;
    if (v)
      for (mlir::Value r : op->getResults())
        variant.insert(r);
  });
  s.loop.getBody().walk([&](mlir::Operation *op) {
    if (op->getNumResults() == 1 && !variant.contains(op->getResult(0)) &&
        mlir::isMemoryEffectFree(op) && op->getNumRegions() == 0)
      return; // Loop-invariant: hoisted, computed once either way.
    if (ivReads.contains(op) ||
        mlir::isa<cir::ConstantOp, cir::AllocaOp, cir::LifetimeStartOp,
                  cir::LifetimeEndOp, cir::YieldOp, cir::ScopeOp,
                  cir::GetMemberOp>(op))
      return;
    if (auto c = mlir::dyn_cast<cir::CastOp>(op)) {
      if (c.getKind() == cir::CastKind::array_to_ptrdecay ||
          c.getKind() == cir::CastKind::bitcast ||
          c.getKind() == cir::CastKind::integral)
        return;
    }
    int64_t cost = 1;
    int64_t after = 1;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      cost = after = 1 + call.getArgOperands().size();
    } else if (mlir::isa<cir::PtrStrideOp, cir::GetElementOp>(op)) {
      // Address arithmetic on the induction variable folds into an
      // immediate offset once the index is a constant.
      mlir::Value idx = mlir::isa<cir::PtrStrideOp>(op)
                            ? mlir::cast<cir::PtrStrideOp>(op).getStride()
                            : mlir::cast<cir::GetElementOp>(op).getIndex();
      Affine a = la.affineOf(idx);
      if (a.valid && a.coeffOf(s.loop.getOperation()) != 0 && !a.symbol)
        after = 0;
    } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (isPromotableScalar(ld.getAddr()))
        cost = after = 0; // SROA makes it a register either way.
      else if (isLocalArray(ld.getAddr()))
        after = 0; // The array splits into registers.
    } else if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (isPromotableScalar(st.getAddr()))
        cost = after = 0;
      else if (isLocalArray(st.getAddr()))
        after = 0;
    } else if (mlir::isa<cir::IfOp, cir::TernaryOp>(op)) {
      cost = after = 2;
    }
    body += cost;
    bodyAfter += after;
  });
  // The loop's own code: start value, increment, compare and branch.
  c.rolled = body + 4;
  c.unrolled = bodyAfter * trip;
  return c;
}

bool LoopOptPass::transformUnroll(cir::FuncOp func,
                                  const mlir::DataLayout &dl) {
  LoopAnalysis la(func, dl, objectModel);
  recognizeAll(la, func);
  // Innermost loops only, so one unroll does not copy another loop.
  llvm::SmallVector<mlir::Operation *> todo;
  llvm::DenseMap<mlir::Operation *, UnrollCost> unrollCosts;
  for (auto &[op, s] : la.shapes) {
    if (!s.constTripCount || containsLoop(s.loop))
      continue;
    int64_t trip = *s.constTripCount;
    if (trip > (int64_t)unrollMaxTrip)
      continue;
    UnrollCost c = unrollCost(s, la, trip);
    if (c.unrolled > c.rolled + (int64_t)unrollSlack) {
      missed(op, llvm::Twine("not unrolled: ") + llvm::Twine(trip) +
                     " iterations cost " + llvm::Twine(c.unrolled) +
                     " against " + llvm::Twine(c.rolled));
      continue;
    }
    todo.push_back(op);
    unrollCosts[op] = c;
  }
  bool changed = false, raised = false;
  for (mlir::Operation *op : todo) {
    LoopShape &s = la.shapes[op];
    int64_t trip = *s.constTripCount;
    mlir::Location loc = s.loop.getLoc();
    RaisedLoop r = raise(s);
    raised = true;
    if (trip == 0) {
      r.loop.erase();
    } else if (mlir::failed(mlir::loopUnrollFull(r.loop))) {
      lowerBack(r);
      continue;
    }
    ++stats.unrolled;
    stats.unrollLog.push_back(
        {loc, unrollCosts[op].unrolled, unrollCosts[op].rolled});
    changed = true;
    if (remarksOn)
      mlir::emitRemark(loc) << "[CIR-PASS:cir-loop-opt] fully unrolled a loop "
                            << "of " << trip << " iterations";
  }
  // A loop that did not unroll was lowered back, which leaves bridge casts
  // and arith ops too.
  if (raised && !removeBridges(func)) {
    func.emitError("cir-loop-opt: bridge casts left after unrolling");
    signalPassFailure();
  }
  return changed;
}

//===----------------------------------------------------------------------===//
// fuse: adjacent loops over the same iteration space
//===----------------------------------------------------------------------===//

/// The loop of a scope that holds one recognized loop and its setup.
struct ScopedLoop {
  cir::ScopeOp scope;
  LoopShape *shape = nullptr;
  llvm::SmallVector<mlir::Operation *> setup;   // before the loop
  llvm::SmallVector<mlir::Operation *> trailer; // after it, before the yield
};

std::optional<ScopedLoop> scopedLoop(mlir::Operation *op, LoopAnalysis &la) {
  auto scope = mlir::dyn_cast<cir::ScopeOp>(op);
  if (!scope || !scope.getScopeRegion().hasOneBlock() || scope.getNumResults())
    return std::nullopt;
  ScopedLoop sl;
  sl.scope = scope;
  mlir::Block &block = scope.getScopeRegion().front();
  for (mlir::Operation &o : block) {
    if (auto f = mlir::dyn_cast<cir::ForOp>(o)) {
      if (sl.shape)
        return std::nullopt;
      auto it = la.shapes.find(f.getOperation());
      if (it == la.shapes.end())
        return std::nullopt;
      sl.shape = &it->second;
      continue;
    }
    if (mlir::isa<cir::YieldOp>(o))
      continue;
    (sl.shape ? sl.trailer : sl.setup).push_back(&o);
  }
  if (!sl.shape)
    return std::nullopt;
  for (mlir::Operation *t : sl.trailer)
    if (!mlir::isa<cir::LifetimeEndOp>(t))
      return std::nullopt;
  return sl;
}

/// True if `x` (computed before or in the first loop's condition) and `y`
/// (computed before or in the second loop's condition) hold the same value:
/// one SSA value, equal constants, or two reads of one local that nothing in
/// between writes.
bool sameBoundValue(mlir::Value x, mlir::Value y, LoopAnalysis &la,
                    const LoopEffects &first, cir::ForOp firstLoop,
                    llvm::ArrayRef<mlir::Operation *> between) {
  if (x == y)
    return true;
  std::optional<int64_t> cx = constIntOf(x), cy = constIntOf(y);
  if (cx || cy)
    return cx && cy && *cx == *cy;
  // Two size() calls on one container whose header nothing changes in
  // between.
  if (auto callX = x.getDefiningOp<cir::CallOp>())
    if (auto callY = y.getDefiningOp<cir::CallOp>()) {
      std::optional<ContainerCall> ccx = classifyContainerCall(callX);
      std::optional<ContainerCall> ccy = classifyContainerCall(callY);
      if (!ccx || !ccy || ccx->member != ContainerMember::Size ||
          ccy->member != ContainerMember::Size)
        return false;
      Address ox = la.decompose(ccx->object), oy = la.decompose(ccy->object);
      if (!ox.sameBase(oy) || !ox.offset.valid || !oy.offset.valid ||
          ox.offset.dependsOnAnyLoop() ||
          ox.offset.constant != oy.offset.constant ||
          !ox.offset.sameSymbolic(oy.offset) ||
          !la.containerHeaderInvariant(ox, first, firstLoop))
        return false;
      for (mlir::Operation *op : between)
        if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
          Address a = la.decompose(st.getAddr());
          if (a.kind == BaseKind::Unknown || a.sameBase(ox))
            return false;
        }
      return true;
    }
  auto lx = x.getDefiningOp<cir::LoadOp>();
  auto ly = y.getDefiningOp<cir::LoadOp>();
  if (!lx || !ly || lx.getType() != ly.getType() || isVolatileOrAtomic(lx) ||
      isVolatileOrAtomic(ly))
    return false;
  Address ax = la.decompose(lx.getAddr()), ay = la.decompose(ly.getAddr());
  if (ax.kind != BaseKind::Local || !ax.sameBase(ay) || !ax.offset.valid ||
      !ay.offset.valid || ax.offset.dependsOnAnyLoop() ||
      ax.offset.constant != ay.offset.constant ||
      !ax.offset.sameSymbolic(ay.offset))
    return false;
  if (la.loadMayChange(lx, first, firstLoop))
    return false;
  for (mlir::Operation *op : between)
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op))
      if (la.decompose(st.getAddr()).sameBase(ax))
        return false;
  return true;
}

/// A short description of a loop's iteration space for remarks: its kind,
/// start, bound and step.
std::string describeValue(mlir::Value v) {
  if (!v)
    return "none";
  if (std::optional<int64_t> c = constIntOf(v))
    return std::to_string(*c);
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return "arg";
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    mlir::Value a = ld.getAddr();
    if (a.getDefiningOp<cir::AllocaOp>())
      return "local";
    if (a.getDefiningOp<cir::GetMemberOp>())
      return "member";
    if (a.getDefiningOp<cir::GetGlobalOp>())
      return "global";
    return "load";
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    if (std::optional<ContainerCall> cc = classifyContainerCall(call))
      return cc->member == ContainerMember::Size ? "size" : "container";
    return "call";
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(def))
    return "(" + describeValue(cast.getSrc()) + ")";
  if (auto bin = mlir::dyn_cast<cir::BinOp>(def))
    return describeValue(bin.getLhs()) + "#" + describeValue(bin.getRhs());
  return def->getName().stripDialect().str();
}

std::string describeSpace(const LoopShape &s) {
  if (s.kind == LoopKind::PointerRange)
    return s.constTripCount ? "range " + std::to_string(*s.constTripCount)
                            : (s.container ? "range container" : "range");
  std::string out = describeValue(s.lowerBound) + ".." +
                    (s.inclusive ? "=" : "") + describeValue(s.upperBound);
  if (s.step != 1)
    out += " by " + std::to_string(s.step);
  return out;
}

/// Two iteration spaces that run the same number of times from the same
/// start by the same step.
bool sameIterationSpace(LoopShape &a, LoopShape &b, LoopAnalysis &la,
                        const LoopEffects &ea,
                        llvm::ArrayRef<mlir::Operation *> between) {
  if (a.kind == LoopKind::Counted && b.kind == LoopKind::Counted &&
      a.step == b.step && a.inclusive == b.inclusive &&
      a.narrowBound == b.narrowBound && a.ivType == b.ivType &&
      sameBoundValue(a.lowerBound, b.lowerBound, la, ea, a.loop, between) &&
      sameBoundValue(a.upperBound, b.upperBound, la, ea, a.loop, between))
    return true;
  if (a.kind == LoopKind::Counted && b.kind == LoopKind::Counted &&
      a.ivType != b.ivType)
    return false;
  if (a.constTripCount && b.constTripCount)
    return *a.constTripCount == *b.constTripCount &&
           (a.kind == LoopKind::PointerRange ||
            constIntOf(a.lowerBound) == std::optional<int64_t>(0)) &&
           (b.kind == LoopKind::PointerRange ||
            constIntOf(b.lowerBound) == std::optional<int64_t>(0)) &&
           (a.kind == LoopKind::PointerRange || a.step == 1) &&
           (b.kind == LoopKind::PointerRange || b.step == 1);
  // Both bounded by one vector's size: size() for a counted loop from 0 by
  // 1, end() - begin() for a range.
  auto overVector = [](LoopShape &s) {
    if (!s.container || !s.boundCall || !isVectorFamily(s.boundCall->family))
      return false;
    if (s.kind == LoopKind::PointerRange)
      return s.boundCall->member == ContainerMember::End;
    return s.boundCall->member == ContainerMember::Size && !s.inclusive &&
           s.step == 1 && constIntOf(s.lowerBound) == std::optional<int64_t>(0);
  };
  if (overVector(a) && overVector(b)) {
    const Address &x = *a.container, &y = *b.container;
    return x.sameBase(y) && x.offset.valid && y.offset.valid &&
           !x.offset.dependsOnAnyLoop() &&
           x.offset.constant == y.offset.constant &&
           x.offset.sameSymbolic(y.offset);
  }
  return false;
}

/// True if a write in `writes` may change the header of a container whose
/// const members `reads` calls.
bool headerReadConflicts(const LoopEffects &reads, const LoopEffects &writes,
                         LoopAnalysis &la) {
  for (const Address &obj : reads.headerReads) {
    Access probe;
    probe.addr = obj;
    probe.size = 64;
    probe.isContainerHeader = true;
    for (const Access &w : writes.accesses)
      if (w.write && !w.iterationPrivate && la.mayAlias(w, probe))
        return true;
  }
  return false;
}

/// True if the dependences between `a` (first loop) and `b` (second loop)
/// allow running iteration i of b right after iteration i of a: every
/// location both touch, with one writing, is touched by a at an iteration no
/// later than b's.
bool fusionLegal(const LoopEffects &ea, cir::ForOp la_, const LoopEffects &eb,
                 cir::ForOp lb_, LoopAnalysis &la, std::string &why) {
  if (ea.unknownCall || eb.unknownCall) {
    why = "a loop makes a call the analysis cannot see into";
    return false;
  }
  if (ea.mayThrow || eb.mayThrow) {
    why = "a loop may throw";
    return false;
  }
  if (headerReadConflicts(ea, eb, la) || headerReadConflicts(eb, ea, la)) {
    why = "a loop writes a container header the other reads";
    return false;
  }
  for (const Access &x : ea.accesses) {
    if (x.iterationPrivate)
      continue;
    for (const Access &y : eb.accesses) {
      if (y.iterationPrivate || (!x.write && !y.write))
        continue;
      Access xs = x, ys = y;
      // Compare as if both ran under one induction variable.
      int64_t cx = x.addr.offset.valid ? x.addr.offset.coeffOf(la_) : 0;
      int64_t cy = y.addr.offset.valid ? y.addr.offset.coeffOf(lb_) : 0;
      bool oneBase =
          x.addr.sameBase(y.addr) || sameOrDisjointBuffers(x.addr, y.addr);
      if (oneBase && x.addr.offset.valid && y.addr.offset.valid &&
          x.addr.offset.sameSymbolic(y.addr.offset) &&
          x.addr.offset.terms.size() == 1 && y.addr.offset.terms.size() == 1 &&
          cx == cy && cx > 0 && x.size <= cx && y.size <= cx) {
        int64_t dx = x.addr.offset.constant, dy = y.addr.offset.constant;
        if (dy - dx + y.size <= cx)
          continue;
        why = "the second loop reads ahead of what the first writes";
        return false;
      }
      // Loop-independent addresses: compare directly.
      if (x.addr.offset.valid && y.addr.offset.valid &&
          !x.addr.offset.dependsOnAnyLoop() &&
          !y.addr.offset.dependsOnAnyLoop()) {
        if (!la.mayAlias(xs, ys))
          continue;
        why = "both loops touch one fixed location";
        return false;
      }
      // Different objects never meet.
      Access xc = x, yc = y;
      xc.addr.offset = Affine::constantOf(0);
      yc.addr.offset = Affine::constantOf(0);
      if (!x.addr.sameBase(y.addr) && x.addr.kind != BaseKind::Unknown &&
          y.addr.kind != BaseKind::Unknown) {
        xc.size = yc.size = INT64_MAX / 4;
        if (!la.mayAlias(xc, yc))
          continue;
      }
      why = "a dependence the analysis cannot order";
      return false;
    }
  }
  return true;
}

/// True if `op`, from the second loop's setup, can move before the first
/// loop.
bool setupMovable(mlir::Operation *op, const LoopEffects &ea, cir::ForOp first,
                  LoopAnalysis &la) {
  if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::LifetimeStartOp,
                cir::GetMemberOp, cir::CastOp, cir::PtrStrideOp, cir::BinOp>(
          op))
    return true;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
    return !ld.getIsVolatile() && !ld.getMemOrder() &&
           !la.loadMayChange(ld, ea, first);
  if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
    // A store into a local of the second scope, which the first loop cannot
    // see.
    auto al = st.getAddr().getDefiningOp<cir::AllocaOp>();
    return al && !first->isAncestor(al) && !isVolatileOrAtomic(st) &&
           al->getParentOp() == op->getParentOp();
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
    std::optional<ContainerCall> cc = classifyContainerCall(call);
    return cc && call.getNothrow() &&
           la.containerHeaderInvariant(la.decompose(cc->object), ea, first);
  }
  return false;
}

/// True if `op`, which sits after the first loop, can move before it: it
/// touches nothing the loop touches.
bool independentOfLoop(mlir::Operation *op, const LoopEffects &ea,
                       cir::ForOp first, LoopAnalysis &la) {
  for (mlir::Region &r : op->getRegions())
    if (!r.empty())
      return false;
  auto touchedBy = [&](const Access &probe) {
    for (const Access &a : ea.accesses)
      if (!a.iterationPrivate && (a.write || probe.write) &&
          la.mayAlias(a, probe))
        return true;
    return ea.unknownCall && !(probe.addr.kind == BaseKind::Local &&
                               la.isNonEscapingLocal(probe.addr.root));
  };
  if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::LifetimeStartOp>(op))
    return true;
  if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(op)) {
    Access probe;
    probe.addr = la.decompose(le.getAddr());
    probe.size = INT64_MAX / 4;
    probe.write = true;
    return !touchedBy(probe);
  }
  if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
    if (st.getIsVolatile() || st.getMemOrder())
      return false;
    Access probe;
    probe.addr = la.decompose(st.getAddr());
    probe.size = la.typeSize(st.getValue().getType());
    probe.type = st.getValue().getType();
    probe.write = true;
    return probe.addr.kind != BaseKind::Unknown && !touchedBy(probe);
  }
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
    return !ld.getIsVolatile() && !ld.getMemOrder() &&
           !la.loadMayChange(ld, ea, first);
  if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
    std::optional<ContainerCall> cc = classifyContainerCall(call);
    return cc && call.getNothrow() &&
           la.containerHeaderInvariant(la.decompose(cc->object), ea, first);
  }
  return mlir::isMemoryEffectFree(op);
}

bool LoopOptPass::transformFuse(cir::FuncOp func, const mlir::DataLayout &dl) {
  bool changed = false;
  // One fusion per round: the analysis is rebuilt after each.
  for (unsigned round = 0; round < 64; ++round) {
    LoopAnalysis la(func, dl, objectModel);
    recognizeAll(la, func);
    std::optional<std::pair<ScopedLoop, ScopedLoop>> pair;
    llvm::SmallVector<mlir::Operation *> between;
    func.walk([&](mlir::Block *block) {
      if (pair)
        return mlir::WalkResult::interrupt();
      std::optional<ScopedLoop> prev;
      std::optional<LoopEffects> prevEff;
      between.clear();
      for (mlir::Operation &op : *block) {
        std::optional<ScopedLoop> cur = scopedLoop(&op, la);

        if (!cur && prev) {
          // Code between the two loops that can run before the first one.
          if (!prevEff)
            prevEff = la.effectsOf(prev->shape->loop);
          if (independentOfLoop(&op, *prevEff, prev->shape->loop, la)) {
            between.push_back(&op);
            continue;
          }
          prev.reset();
          prevEff.reset();
          between.clear();
          continue;
        }
        if (prev && cur && !prevEff)
          prevEff = la.effectsOf(prev->shape->loop);
        bool nested =
            prev && cur &&
            (containsLoop(prev->shape->loop) || containsLoop(cur->shape->loop));
        bool same = prev && cur && !nested &&
                    sameIterationSpace(*prev->shape, *cur->shape, la, *prevEff,
                                       between);
        if (prev && cur && !nested && !same)
          missed(cur->shape->loop,
                 "not fused with the loop before: the iteration spaces are "
                 "not proven equal (" +
                     describeSpace(*prev->shape) + " / " +
                     describeSpace(*cur->shape) + ")");
        if (same) {
          LoopEffects ea = la.effectsOf(prev->shape->loop);
          LoopEffects eb = la.effectsOf(cur->shape->loop);
          std::string why;
          bool ok =
              fusionLegal(ea, prev->shape->loop, eb, cur->shape->loop, la, why);
          if (ok)
            for (mlir::Operation *s : cur->setup)
              if (!setupMovable(s, ea, prev->shape->loop, la)) {
                ok = false;
                why = "the second loop's setup depends on the first loop";
                break;
              }
          if (ok)
            for (mlir::Operation *s : cur->shape->boundOps)
              if (!setupMovable(s, ea, prev->shape->loop, la)) {
                ok = false;
                why = "the second loop's bound depends on the first loop";
                break;
              }
          if (ok) {
            pair = {*prev, *cur};
            return mlir::WalkResult::interrupt();
          }
          missed(cur->shape->loop, "not fused with the loop before: " + why);
        }
        prev = cur;
        prevEff.reset();
        between.clear();
      }
      return mlir::WalkResult::advance();
    });
    if (!pair)
      break;
    ScopedLoop &a = pair->first, &b = pair->second;
    cir::ForOp first = a.shape->loop;
    mlir::Location loc = b.shape->loop.getLoc();
    // The second scope's setup moves before the first loop, its loop right
    // after the first, its lifetime ends after both.
    for (mlir::Operation *op : between)
      op->moveBefore(a.scope);
    for (mlir::Operation *s : b.setup)
      s->moveBefore(first);
    b.shape->loop->moveAfter(first);
    mlir::Operation *after = b.shape->loop.getOperation();
    for (mlir::Operation *t : b.trailer) {
      t->moveAfter(after);
      after = t;
    }
    b.scope.erase();
    // Both loops need one induction type; a range takes the counted loop's.
    cir::IntType rangeTy;
    if (a.shape->kind == LoopKind::Counted)
      rangeTy = a.shape->ivType;
    else if (b.shape->kind == LoopKind::Counted)
      rangeTy = b.shape->ivType;
    RaisedLoop ra = raise(*a.shape, rangeTy);
    RaisedLoop rb = raise(*b.shape, rangeTy);
    mlir::IRRewriter rewriter(func.getContext());
    if (ra.ivType != rb.ivType) {
      // sameIterationSpace makes this unreachable; keep the loops intact.
      lowerBack(ra);
      lowerBack(rb);
    } else {
      mlir::scf::ForOp fused =
          mlir::fuseIndependentSiblingForLoops(ra.loop, rb.loop, rewriter);
      RaisedLoop rf = rb;
      rf.loop = fused;
      lowerBack(rf);
      ++stats.fused;
      if (remarksOn)
        mlir::emitRemark(loc)
            << "[CIR-PASS:cir-loop-opt] fused with the loop before";
    }
    if (!removeBridges(func)) {
      func.emitError("cir-loop-opt: bridge casts left after fusion");
      signalPassFailure();
      return changed;
    }
    changed = true;
  }
  return changed;
}

//===----------------------------------------------------------------------===//
// parallel: iterations that touch disjoint memory
//===----------------------------------------------------------------------===//

/// A scalar local whose every use is a plain load, store or lifetime marker:
/// SROA always turns it into SSA values before the vectorizer runs.
bool isPromotableScalar(mlir::Value root) {
  auto al = root.getDefiningOp<cir::AllocaOp>();
  if (!al || mlir::isa<cir::RecordType, cir::ArrayType>(al.getAllocaType()))
    return false;
  for (mlir::OpOperand &use : root.getUses()) {
    mlir::Operation *u = use.getOwner();
    if (u->hasAttr("cir.auto_init"))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(u))
      if (!isVolatileOrAtomic(ld))
        continue;
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u))
      if (st.getAddr() == root && st.getValue() != root &&
          !isVolatileOrAtomic(st))
        continue;
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    return false;
  }
  return true;
}

bool parallelLegal(const LoopEffects &e, cir::ForOp loop, LoopAnalysis &la,
                   std::string &why) {
  if (e.unknownCall || e.unknownRead) {
    why = "a call the analysis cannot see into";
    return false;
  }
  if (headerReadConflicts(e, e, la)) {
    why = "the loop writes a container header it reads";
    return false;
  }
  for (size_t i = 0; i < e.accesses.size(); ++i) {
    const Access &x = e.accesses[i];
    if (x.iterationPrivate ||
        (x.addr.kind == BaseKind::Local && isPromotableScalar(x.addr.root)))
      continue;
    for (size_t j = i; j < e.accesses.size(); ++j) {
      const Access &y = e.accesses[j];
      if (y.iterationPrivate || (!x.write && !y.write) ||
          (y.addr.kind == BaseKind::Local && isPromotableScalar(y.addr.root)))
        continue;
      int64_t c = x.addr.offset.valid ? x.addr.offset.coeffOf(loop) : 0;
      bool oneBase =
          x.addr.sameBase(y.addr) || sameOrDisjointBuffers(x.addr, y.addr);
      if (oneBase && x.addr.offset.valid && y.addr.offset.valid &&
          x.addr.offset.sameSymbolic(y.addr.offset) && c != 0 &&
          y.addr.offset.coeffOf(loop) == c && x.size <= std::abs(c) &&
          y.size <= std::abs(c)) {
        Affine d = add(x.addr.offset, y.addr.offset, -1);
        // Same location in the same iteration only.
        if (d.valid && !d.dependsOnAnyLoop() && !d.symbol && d.constant == 0)
          continue;
        if (d.valid && !d.dependsOnAnyLoop() && !d.symbol &&
            std::abs(d.constant) + std::max(x.size, y.size) <= std::abs(c) &&
            std::abs(d.constant) >= std::max(x.size, y.size))
          continue;
      }
      if (!x.addr.sameBase(y.addr) && x.addr.kind != BaseKind::Unknown &&
          y.addr.kind != BaseKind::Unknown) {
        Access xc = x, yc = y;
        xc.addr.offset = Affine::constantOf(0);
        yc.addr.offset = Affine::constantOf(0);
        xc.size = yc.size = INT64_MAX / 4;
        if (!la.mayAlias(xc, yc))
          continue;
      }
      why = "a dependence between iterations";
      return false;
    }
  }
  return true;
}

bool LoopOptPass::transformParallel(cir::FuncOp func,
                                    const mlir::DataLayout &dl) {
  LoopAnalysis la(func, dl, objectModel);
  recognizeAll(la, func);
  bool changed = false;
  for (auto &[op, s] : la.shapes) {
    if (containsLoop(s.loop))
      continue;
    mlir::DictionaryAttr hint = s.loop.getLoopHintAttr();
    if (hint && hint.get("parallel"))
      continue;
    LoopEffects e = la.effectsOf(s.loop);
    std::string why;
    if (!parallelLegal(e, s.loop, la, why)) {
      missed(op, "not marked parallel: " + why);
      continue;
    }
    llvm::SmallVector<mlir::NamedAttribute> entries;
    if (hint)
      entries.append(hint.begin(), hint.end());
    mlir::Builder b(func.getContext());
    entries.push_back(b.getNamedAttr("parallel", b.getBoolAttr(true)));
    s.loop.setLoopHintAttr(b.getDictionaryAttr(entries));
    ++stats.parallel;
    changed = true;
    remark(op, "iterations touch disjoint memory: marked parallel");
  }
  return changed;
}

//===----------------------------------------------------------------------===//
// interchange: perfect 2-deep nests whose inner loop strides further
//===----------------------------------------------------------------------===//

/// The inner loop of a perfect nest rooted at `o`: o's body holds only
/// scopes, and the scopes hold only the inner loop, its induction-variable
/// local with its lifetime markers and start value, constants, and reads
/// that compute the inner loop's bound.
LoopShape *perfectInner(LoopShape &o, LoopAnalysis &la) {
  LoopShape *inner = nullptr;
  bool ok = true;
  llvm::SmallVector<mlir::Operation *> boundOps;
  o.loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (auto f = mlir::dyn_cast<cir::ForOp>(op)) {
      auto it = la.shapes.find(op);
      if (inner || it == la.shapes.end())
        ok = false;
      else
        inner = &it->second;
      return mlir::WalkResult::skip();
    }
    if (mlir::isa<cir::LoopOpInterface>(op)) {
      ok = false;
      return mlir::WalkResult::interrupt();
    }
    if (mlir::isa<cir::ScopeOp, cir::YieldOp, cir::AllocaOp, cir::ConstantOp,
                  cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
      return mlir::WalkResult::advance();
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op))
      if (st.getAddr().getDefiningOp<cir::AllocaOp>() &&
          o.loop->isAncestor(st.getAddr().getDefiningOp()))
        return mlir::WalkResult::advance(); // Checked below: the inner start.
    // A read or pure op that only computes the inner loop's bound (the
    // bounds transform puts it there): checked below.
    if (mlir::isa<cir::LoadOp, cir::CastOp, cir::BinOp, cir::UnaryOp,
                  cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp,
                  cir::PtrDiffOp, cir::CallOp>(op) ||
        (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(op))) {
      boundOps.push_back(op);
      return mlir::WalkResult::advance();
    }
    ok = false;
    return mlir::WalkResult::interrupt();
  });
  if (!ok || !inner || inner->kind != LoopKind::Counted)
    return nullptr;
  // Every such op feeds only the inner loop's condition or another of them.
  llvm::SmallPtrSet<mlir::Operation *, 8> feeds(boundOps.begin(),
                                                boundOps.end());
  for (mlir::Operation *op : boundOps) {
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
      if (ld.getIsVolatile() || ld.getMemOrder())
        return nullptr;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      std::optional<ContainerCall> cc = classifyContainerCall(call);
      if (!cc || !call.getNothrow() ||
          (cc->member != ContainerMember::Size &&
           cc->member != ContainerMember::Empty))
        return nullptr;
    }
    for (mlir::Operation *user : op->getUsers())
      if (!feeds.contains(user) &&
          !inner->loop.getCond().isAncestor(user->getParentRegion()))
        return nullptr;
  }
  // The only local is the inner induction variable: a local of the outer
  // body that the inner loop reads would not survive the swap.
  bool localsOk = true;
  o.loop.getBody().walk([&](cir::AllocaOp a) {
    if (!inner->loop->isAncestor(a) && a != inner->ivAlloca)
      localsOk = false;
  });
  if (!localsOk)
    return nullptr;
  // The only store is the inner loop's start value.
  bool storesOk = true;
  o.loop.getBody().walk([&](cir::StoreOp st) {
    if (inner->loop->isAncestor(st))
      return;
    if (st != inner->initStore)
      storesOk = false;
  });
  return storesOk ? inner : nullptr;
}

std::optional<int64_t> readableBytes(const Address &a, cir::FuncOp func,
                                     LoopAnalysis &la);

/// Whether a*x + b*y == c has an integer solution with x and y of opposite
/// signs, |x| <= xMax and |y| <= yMax. A negative bound is no bound.
bool oppositeSignSolution(int64_t a, int64_t b, int64_t c, int64_t xMax,
                          int64_t yMax) {
  using I = __int128;
  const I inf = (I)1 << 100;
  I X = xMax < 0 ? inf : xMax, Y = yMax < 0 ? inf : yMax;
  auto floorDiv = [](I n, I d) {
    I q = n / d;
    return (n % d != 0 && ((n < 0) != (d < 0))) ? q - 1 : q;
  };
  auto ceilDiv = [&](I n, I d) { return -floorDiv(-n, d); };
  if (a == 0 && b == 0)
    return c == 0 && X > 0 && Y > 0;
  if (a == 0 || b == 0) {
    // One variable is fixed; the other is free in its bound.
    I k = a == 0 ? b : a, other = a == 0 ? X : Y, bound = a == 0 ? Y : X;
    if (c % k)
      return false;
    I v = (I)c / k;
    return v != 0 && (v < 0 ? -v : v) <= bound && other > 0;
  }
  // a*x0 + b*y0 == g.
  I r0 = a, r1 = b, s0 = 1, s1 = 0, t0 = 0, t1 = 1;
  while (r1 != 0) {
    I q = floorDiv(r0, r1);
    I r2 = r0 - q * r1, s2 = s0 - q * s1, t2 = t0 - q * t1;
    r0 = r1, r1 = r2, s0 = s1, s1 = s2, t0 = t1, t1 = t2;
  }
  I g = r0 < 0 ? -r0 : r0;
  if (r0 < 0)
    s0 = -s0, t0 = -t0;
  if ((I)c % g)
    return false;
  I x0 = s0 * ((I)c / g), y0 = t0 * ((I)c / g);
  // All solutions: x = x0 + p*t, y = y0 + q*t.
  I p = (I)b / g, q = -(I)a / g;
  // t such that lo <= v0 + k*t <= hi.
  auto range = [&](I v0, I k, I lo, I hi, I &tlo, I &thi) {
    I l = k > 0 ? ceilDiv(lo - v0, k) : ceilDiv(hi - v0, k);
    I h = k > 0 ? floorDiv(hi - v0, k) : floorDiv(lo - v0, k);
    tlo = std::max(tlo, l);
    thi = std::min(thi, h);
  };
  for (int sign = 0; sign < 2; ++sign) {
    I tlo = -inf * 4, thi = inf * 4;
    // x in [1, X] and y in [-Y, -1], or x in [-X, -1] and y in [1, Y].
    if (sign == 0) {
      range(x0, p, 1, X, tlo, thi);
      range(y0, q, -Y, -1, tlo, thi);
    } else {
      range(x0, p, -X, -1, tlo, thi);
      range(y0, q, 1, Y, tlo, thi);
    }
    if (tlo <= thi)
      return true;
  }
  return false;
}

/// The ops computing `v` inside `outer` can move before it: pure arithmetic,
/// and loads and container accessors that the nest cannot change and that
/// may run even when `outer` runs zero times.
bool hoistableOutOf(mlir::Value v, cir::ForOp outer, LoopAnalysis &la,
                    const LoopEffects &eff, cir::FuncOp func,
                    llvm::SmallPtrSetImpl<mlir::Operation *> &ok) {
  mlir::Operation *def = v.getDefiningOp();
  if (!def || !outer->isAncestor(def) || ok.contains(def))
    return true;
  auto operands = [&]() {
    for (mlir::Value o : def->getOperands())
      if (!hoistableOutOf(o, outer, la, eff, func, ok))
        return false;
    return true;
  };
  // `size` bytes at `addr` are readable even where the nest would not run.
  auto speculatable = [&](mlir::Value addr, int64_t size) {
    Address a = la.decompose(addr);
    std::optional<int64_t> bytes;
    if (a.kind == BaseKind::Global) {
      // An extern_weak global may be absent: its address may be null.
      auto g = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
          func, a.global);
      if (g && g.getLinkage() != cir::GlobalLinkageKind::ExternalWeakLinkage)
        bytes = (int64_t)la.typeSize(g.getSymType());
    } else {
      bytes = readableBytes(a, func, la);
    }
    return bytes && size > 0 && a.offset.valid &&
           !a.offset.dependsOnAnyLoop() && !a.offset.symbol &&
           a.offset.constant >= 0 && a.offset.constant + size <= *bytes;
  };
  if (auto bin = mlir::dyn_cast<cir::BinOp>(def)) {
    if (bin.getKind() == cir::BinOpKind::Div ||
        bin.getKind() == cir::BinOpKind::Rem)
      return false;
  } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (ld.getIsVolatile() || ld.getMemOrder() ||
        la.loadMayChange(ld, eff, outer) ||
        !speculatable(ld.getAddr(), (int64_t)la.typeSize(ld.getType())))
      return false;
  } else if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    std::optional<ContainerCall> cc = classifyContainerCall(call);
    if (!cc || !call.getNothrow() ||
        (cc->member != ContainerMember::Size &&
         cc->member != ContainerMember::Empty) ||
        !la.containerHeaderInvariant(la.decompose(cc->object), eff, outer) ||
        !speculatable(cc->object, (int64_t)la.typeSize(pointee(cc->object))))
      return false;
  } else if (!mlir::isa<cir::ConstantOp, cir::CastOp, cir::UnaryOp,
                        cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp,
                        cir::PtrDiffOp>(def) &&
             !(mlir::isa<cir::GetGlobalOp>(def) &&
               mlir::isMemoryEffectFree(def))) {
    return false;
  }
  if (!operands())
    return false;
  ok.insert(def);
  return true;
}

/// The largest distance, in iterations, between two iterations of `l`: from
/// a constant trip count, else, with `arrayBounds`, from the subscripts of
/// the accesses in every iteration of the nest. -1 when unbounded.
int64_t iterationSpan(LoopShape &l, LoopShape &innermost, LoopAnalysis &la,
                      bool arrayBounds) {
  if (l.constTripCount)
    return std::max<int64_t>(*l.constTripCount - 1, 0);
  if (!arrayBounds)
    return -1;
  int64_t best = -1;
  mlir::Operation *L = l.loop.getOperation();
  innermost.loop.getBody().walk<mlir::WalkOrder::PreOrder>(
      [&](mlir::Operation *op) {
        if (mlir::isa<cir::LoopOpInterface>(op) ||
            (op->getNumRegions() && !mlir::isa<cir::ScopeOp>(op)))
          return mlir::WalkResult::skip();
        mlir::Value addr;
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
          addr = ld.getAddr();
        else if (auto st = mlir::dyn_cast<cir::StoreOp>(op))
          addr = st.getAddr();
        if (!addr)
          return mlir::WalkResult::advance();
        for (const Address::Subscript &sub : la.decompose(addr).subscripts) {
          int64_t c;
          if (llvm::MulOverflow(sub.index.coeffOf(L), l.step, c) || c == 0 ||
              c == std::numeric_limits<int64_t>::min() || sub.extent == 0)
            continue;
          int64_t span = (int64_t)(sub.extent - 1) / std::abs(c);
          best = best < 0 ? span : std::min(best, span);
        }
        return mlir::WalkResult::advance();
      });
  return best;
}

/// Whether interchanging `o` and its perfect inner loop `i` is legal and
/// pays: every dependence keeps its order, and the inner loop's accesses
/// stride further than the outer loop's. Trip counts may be symbolic; a
/// dependence is then tested over every distance the loops allow.
bool interchangeLegal(LoopShape &o, LoopShape &i, LoopAnalysis &la,
                      cir::FuncOp func, bool arrayBounds, std::string &why,
                      int &score,
                      llvm::SmallPtrSetImpl<mlir::Operation *> &hoist) {
  score = 0;
  if (o.inclusive || i.inclusive || o.step < 1 || i.step < 1) {
    why = "an inclusive bound or a step below one";
    return false;
  }
  if ((o.constTripCount && *o.constTripCount < 2) ||
      (i.constTripCount && *i.constTripCount < 2)) {
    why = "a loop with fewer than two iterations";
    return false;
  }
  LoopEffects eo = la.effectsOf(o.loop);
  for (mlir::Value v : {i.lowerBound, i.upperBound})
    if (!hoistableOutOf(v, o.loop, la, eo, func, hoist)) {
      why = "the inner bounds change with the outer loop";
      return false;
    }
  LoopEffects e = la.effectsOf(i.loop);
  if (e.unknownCall || e.unknownRead || e.mayThrow) {
    why = "a call the analysis cannot see into, or one that may throw";
    return false;
  }
  int64_t spanO = iterationSpan(o, i, la, arrayBounds);
  int64_t spanI = iterationSpan(i, i, la, arrayBounds);
  mlir::Operation *O = o.loop.getOperation(), *I = i.loop.getOperation();
  // Element-sized accesses with offsets c_o * io + c_i * ii + d.
  struct Ref {
    const Access *a;
    int64_t co, ci, d;
  };
  llvm::SmallVector<Ref> refs;
  for (const Access &a : e.accesses) {
    if (a.iterationPrivate)
      continue;
    const Affine &off = a.addr.offset;
    if (!off.valid || off.symbol || a.addr.kind == BaseKind::Unknown) {
      why = "an address that is not affine in the nest";
      return false;
    }
    for (auto &[l, c] : off.terms)
      if (l != O && l != I && c != 0) {
        why = "an address that depends on an enclosing loop";
        return false;
      }
    // Per iteration rather than per unit of the induction variable.
    int64_t co, ci;
    if (llvm::MulOverflow(off.coeffOf(O), o.step, co) ||
        llvm::MulOverflow(off.coeffOf(I), i.step, ci) ||
        co == std::numeric_limits<int64_t>::min() ||
        ci == std::numeric_limits<int64_t>::min()) {
      why = "an address that is not affine in the nest";
      return false;
    }
    refs.push_back({&a, co, ci, off.constant});
  }
  // Iteration (xo, xi) of x meets iteration (yo, yi) of y when
  // co*xo + ci*xi + dx == co*yo + ci*yi + dy, for the same element size.
  // Interchange is illegal when such a pair has the outer index moving one
  // way and the inner the other.
  for (size_t p = 0; p < refs.size(); ++p)
    for (size_t q = p; q < refs.size(); ++q) {
      const Ref &x = refs[p], &y = refs[q];
      if (!x.a->write && !y.a->write)
        continue;
      bool oneBase = x.a->addr.sameBase(y.a->addr) ||
                     sameOrDisjointBuffers(x.a->addr, y.a->addr);
      if (!oneBase) {
        Access xc = *x.a, yc = *y.a;
        xc.addr.offset = Affine::constantOf(0);
        yc.addr.offset = Affine::constantOf(0);
        xc.size = yc.size = INT64_MAX / 4;
        if (!la.mayAlias(xc, yc))
          continue;
        why = "two bases that may overlap";
        return false;
      }
      if (x.co != y.co || x.ci != y.ci || x.a->size != y.a->size) {
        why = "accesses with different strides to one base";
        return false;
      }
      int64_t sz = x.a->size, co = x.co, ci = x.ci, dd;
      if (llvm::SubOverflow(y.d, x.d, dd)) {
        why = "an address that is not affine in the nest";
        return false;
      }
      if (sz <= 0 || co % sz || ci % sz || dd % sz) {
        why = "accesses not aligned to their element";
        return false;
      }
      if (oppositeSignSolution(co / sz, ci / sz, dd / sz, spanO, spanI)) {
        why = spanO < 0 || spanI < 0
                  ? "a dependence that interchange may reverse (a trip "
                    "count is not bounded)"
                  : "a dependence that interchange would reverse";
        return false;
      }
    }
  for (const Ref &r : refs) {
    if (r.a->addr.kind == BaseKind::Local && isPromotableScalar(r.a->addr.root))
      continue;
    int64_t ao = std::abs(r.co), ai = std::abs(r.ci);
    if (ai > ao)
      ++score;
    else if (ao > ai)
      --score;
  }
  if (score <= 0) {
    why = "the inner loop already has the shorter strides";
    return false;
  }
  return true;
}

bool LoopOptPass::transformInterchange(cir::FuncOp func,
                                       const mlir::DataLayout &dl) {
  bool changed = false;
  llvm::SmallPtrSet<mlir::Operation *, 8> hoist;
  for (unsigned round = 0; round < 64; ++round) {
    LoopAnalysis la(func, dl, objectModel);
    recognizeAll(la, func);
    LoopShape *outer = nullptr, *inner = nullptr;
    for (auto &[op, s] : la.shapes) {
      if (s.kind != LoopKind::Counted)
        continue;
      LoopShape *in = perfectInner(s, la);
      if (!in || containsLoop(in->loop))
        continue;
      std::string why;
      int score = 0;
      hoist.clear();
      if (!interchangeLegal(s, *in, la, func, arrayBounds, why, score, hoist)) {
        missed(op, "not interchanged: " + why);
        continue;
      }
      outer = &s;
      inner = in;
      break;
    }
    if (!outer)
      break;
    mlir::Location loc = outer->loop.getLoc();
    // Raise the outer loop, then the inner one inside it.
    RaisedLoop ro = raise(*outer);
    RaisedLoop ri = raise(*inner);
    mlir::scf::ForOp so = ro.loop, si = ri.loop;
    mlir::OpBuilder b(so);
    mlir::IRMapping map;
    // The inner bounds become the outer ones: their computation, checked
    // movable by interchangeLegal, and the casts raise added, move before
    // the nest.
    std::function<mlir::Value(mlir::Value)> hoistBound =
        [&](mlir::Value v) -> mlir::Value {
      mlir::Operation *def = v.getDefiningOp();
      if (!def || !so->isAncestor(def))
        return v;
      if (map.contains(v))
        return map.lookup(v);
      if (def->getNumRegions() ||
          !(hoist.contains(def) ||
            mlir::isa<mlir::arith::ConstantOp, mlir::UnrealizedConversionCastOp,
                      cir::ConstantOp, cir::CastOp>(def)))
        return {};
      for (mlir::Value o : def->getOperands())
        if (!hoistBound(o))
          return {};
      b.clone(*def, map);
      return map.lookup(v);
    };
    mlir::Value lbI = hoistBound(si.getLowerBound());
    mlir::Value ubI = hoistBound(si.getUpperBound());
    mlir::Value stI = hoistBound(si.getStep());
    if (!lbI || !ubI || !stI) {
      // Not expected after interchangeLegal: leave the nest as it was.
      lowerBack(ri);
      lowerBack(ro);
      if (!removeBridges(func)) {
        func.emitError("cir-loop-opt: bridge casts left after interchange");
        signalPassFailure();
      }
      return changed;
    }
    auto newOuter =
        mlir::scf::ForOp::create(b, loc, lbI, ubI, stI, mlir::ValueRange{},
                                 nullptr, si.getUnsignedCmp());
    b.setInsertionPoint(newOuter.getBody()->getTerminator());
    auto newInner = mlir::scf::ForOp::create(
        b, loc, so.getLowerBound(), so.getUpperBound(), so.getStep(),
        mlir::ValueRange{}, nullptr, so.getUnsignedCmp());
    si.getInductionVar().replaceAllUsesWith(newOuter.getInductionVar());
    so.getInductionVar().replaceAllUsesWith(newInner.getInductionVar());
    mlir::Operation *term = newInner.getBody()->getTerminator();
    for (mlir::Operation &op :
         llvm::make_early_inc_range(si.getBody()->without_terminator()))
      op.moveBefore(term);
    // The outer loop's bridge casts sat at the top of its body; they now read
    // the new inner induction variable, so they move into its body.
    for (mlir::Operation *user :
         llvm::make_early_inc_range(newInner.getInductionVar().getUsers()))
      if (!newInner->isAncestor(user))
        user->moveBefore(&newInner.getBody()->front());
    // What remains of the old nest is scopes, lifetime markers and
    // constants; the constants the body still uses move out first.
    llvm::SmallVector<mlir::Operation *> consts;
    so.getBody()->walk([&](mlir::Operation *op) {
      if (mlir::isa<cir::ConstantOp, mlir::arith::ConstantOp>(op) &&
          !newOuter->isAncestor(op))
        consts.push_back(op);
    });
    for (mlir::Operation *c : consts)
      if (!c->use_empty())
        c->moveBefore(newOuter);
    so.erase();
    RaisedLoop rNewOuter = ri, rNewInner = ro;
    rNewOuter.loop = newOuter;
    rNewInner.loop = newInner;
    lowerBack(rNewOuter);
    lowerBack(rNewInner);
    if (!removeBridges(func)) {
      func.emitError("cir-loop-opt: bridge casts left after interchange");
      signalPassFailure();
      return changed;
    }
    ++stats.interchanged;
    changed = true;
    if (remarksOn)
      mlir::emitRemark(loc) << "[CIR-PASS:cir-loop-opt] interchanged a "
                               "loop nest so the inner loop strides less";
  }
  return changed;
}

//===----------------------------------------------------------------------===//
// licm: loads the loop cannot change, from memory that is always readable
//===----------------------------------------------------------------------===//

/// Bytes known readable at `a`'s base whenever the function runs: a local or
/// global, or an argument with a dereferenceable attribute (`this`, a
/// reference).
std::optional<int64_t> readableBytes(const Address &a, cir::FuncOp func,
                                     LoopAnalysis &la) {
  if (a.kind == BaseKind::Local) {
    auto al = a.root.getDefiningOp<cir::AllocaOp>();
    if (!al)
      return std::nullopt;
    return la.typeSize(al.getAllocaType());
  }
  if (a.kind == BaseKind::Pointer) {
    auto arg = mlir::dyn_cast<mlir::BlockArgument>(a.root);
    if (!arg || arg.getOwner() != &func.getBody().front())
      return std::nullopt;
    auto attr = func.getArgAttrOfType<mlir::IntegerAttr>(arg.getArgNumber(),
                                                         "cir.dereferenceable");
    if (!attr)
      return std::nullopt;
    return attr.getInt();
  }
  return std::nullopt;
}

/// Pure, register-only LLVM intrinsics in `loop`'s body that run in every
/// iteration (not inside a nested loop, if, ternary, try, switch, or
/// multi-block scope).
llvm::SmallVector<cir::LLVMIntrinsicCallOp>
everyIterationPureIntrinsics(cir::ForOp loop) {
  llvm::SmallVector<cir::LLVMIntrinsicCallOp> out;
  if (!loop.getBody().hasOneBlock())
    return out;
  loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
      if (!scope.getScopeRegion().hasOneBlock())
        return mlir::WalkResult::skip();
      return mlir::WalkResult::advance();
    }
    if (op != loop.getOperation() &&
        (mlir::isa<cir::LoopOpInterface>(op) || op->getNumRegions() != 0))
      return mlir::WalkResult::skip();
    if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op);
        intr && intr->getNumResults() == 1 && isPureLLVMIntrinsic(intr))
      out.push_back(intr);
    return mlir::WalkResult::advance();
  });
  return out;
}

/// If `ld` reads an unescaped, non-volatile, non-atomic scalar `alloca` inside
/// `loop` that has a single store in the exact same block before `ld` with
/// matching type, return the stored value.
mlir::Value singleStoreLoopLocalValue(cir::LoadOp ld, cir::ForOp loop) {
  if (isVolatileOrAtomic(ld))
    return {};
  auto alloca = ld.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!alloca || !loop->isAncestor(alloca) ||
      mlir::isa<cir::RecordType, cir::ArrayType>(alloca.getAllocaType()))
    return {};
  cir::StoreOp singleStore;
  for (mlir::Operation *u : alloca.getResult().getUsers()) {
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != alloca.getResult() || isVolatileOrAtomic(st) ||
          singleStore)
        return {};
      singleStore = st;
    } else if (auto l = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (l.getAddr() != alloca.getResult() || isVolatileOrAtomic(l))
        return {};
    } else if (!mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return {};
    }
  }
  if (!singleStore || singleStore->getBlock() != ld->getBlock() ||
      !singleStore->isBeforeInBlock(ld) ||
      singleStore.getValue().getType() != ld.getType())
    return {};
  return singleStore.getValue();
}

template <typename... Ops> void stripPoisonFastMathImpl(mlir::Operation *op) {
  auto clear = [](auto typed) {
    cir::FastMathFlags fmf = typed.getFastMathFlags();
    cir::FastMathFlags safe =
        fmf & ~(cir::FastMathFlags::nnan | cir::FastMathFlags::ninf);
    if (safe != fmf)
      typed.setFastMathFlags(safe);
  };
  (void)((mlir::isa<Ops>(op) ? (clear(mlir::cast<Ops>(op)), true) : false) ||
         ...);
}

void stripConvergentAttr(mlir::Operation *op) {
  op->removeAttr("convergent");
  auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  if (!extra || !extra.getElements().contains("convergent"))
    return;
  mlir::NamedAttrList list(extra.getElements().getValue());
  list.erase("convergent");
  if (list.empty())
    op->removeAttr("extra_attrs");
  else
    op->setAttr("extra_attrs", cir::ExtraFuncAttributesAttr::get(
                                   list.getDictionary(op->getContext())));
}

void stripPoisonFastMathFlags(mlir::Operation *op) {
  if (auto fmfAttr = op->getAttrOfType<mlir::IntegerAttr>("cir.fmf")) {
    auto fmf = static_cast<cir::FastMathFlags>(fmfAttr.getInt());
    cir::FastMathFlags safe =
        fmf & ~(cir::FastMathFlags::nnan | cir::FastMathFlags::ninf);
    if (safe != fmf) {
      if (safe == cir::FastMathFlags::none)
        op->removeAttr("cir.fmf");
      else
        op->setAttr("cir.fmf",
                    mlir::IntegerAttr::get(fmfAttr.getType(),
                                           static_cast<uint32_t>(safe)));
    }
  }
  stripPoisonFastMathImpl<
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

/// Every-iteration pure native CIR math & bit-manipulation ops inside `loop`.
llvm::SmallVector<mlir::Operation *>
everyIterationPureMathOps(cir::ForOp loop) {
  llvm::SmallVector<mlir::Operation *> out;
  if (!loop.getBody().hasOneBlock() ||
      hasStrictFPFuncAttr(loop->getParentOfType<cir::FuncOp>()))
    return out;
  loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
      if (!scope.getScopeRegion().hasOneBlock())
        return mlir::WalkResult::skip();
      return mlir::WalkResult::advance();
    }
    if (op != loop.getOperation() &&
        (mlir::isa<cir::LoopOpInterface>(op) || op->getNumRegions() != 0))
      return mlir::WalkResult::skip();
    if (isPureMathOrBitBuiltinOp(op) ||
        mlir::isa<cir::ComplexRealPtrOp, cir::ComplexImagPtrOp>(op) ||
        (mlir::isa<cir::BinOp>(op) &&
         (isSafeFloatDivOp(mlir::cast<cir::BinOp>(op)) ||
          isSafeConstantIntDivOrRemOp(mlir::cast<cir::BinOp>(op)))))
      out.push_back(op);
    return mlir::WalkResult::advance();
  });
  return out;
}

/// Every-iteration pure scalar math `cir.call`s inside `loop` (skipping nested
/// loops, `cir.if`, and multi-block scopes).
llvm::SmallVector<cir::CallOp>
everyIterationPureScalarCalls(cir::ForOp loop, mlir::ModuleOp mod) {
  llvm::SmallVector<cir::CallOp> out;
  if (!loop.getBody().hasOneBlock() ||
      hasStrictFPFuncAttr(loop->getParentOfType<cir::FuncOp>()))
    return out;
  loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (isPureScalarMathCall(call, mod))
        out.push_back(call);
      return mlir::WalkResult::skip();
    }
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
      if (!scope.getScopeRegion().hasOneBlock())
        return mlir::WalkResult::skip();
      return mlir::WalkResult::advance();
    }
    if (op != loop.getOperation() &&
        (mlir::isa<cir::LoopOpInterface>(op) || op->getNumRegions() != 0))
      return mlir::WalkResult::skip();
    return mlir::WalkResult::advance();
  });
  return out;
}

static bool callArgHasNoUndef(cir::CallOp call, cir::FuncOp callee,
                              unsigned idx) {
  auto hasAt = [&](mlir::ArrayAttr arr) {
    if (!arr || idx >= arr.size())
      return false;
    auto d = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(arr[idx]);
    return d && d.contains("cir.noundef");
  };
  return hasAt(call->getAttrOfType<mlir::ArrayAttr>("cir.call_arg_attrs")) ||
         (callee && hasAt(callee.getArgAttrsAttr()));
}

static bool isSafeVecIndex(mlir::Value idx, cir::VectorType vecTy) {
  auto c = idx.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return false;
  auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
  auto intTy = mlir::dyn_cast<cir::IntType>(c.getType());
  if (!ia || !intTy)
    return false;
  llvm::APSInt v(ia.getValue(), !intTy.isSigned());
  if (v.isNegative() || v.getActiveBits() > 64)
    return false;
  return v.getZExtValue() < vecTy.getSize();
}

/// True when `v` is guaranteed defined (neither `undef` nor `poison`) before
/// `loop` executes, so hoisting a `cir.call` (whose scalar parameters carry or
/// will receive `noundef` during `TargetLowering`) out of a possibly 0-trip
/// loop cannot turn a dead uninitialized load or poison op into UB.
bool isGuaranteedDefinedBefore(mlir::Value v, cir::ForOp loop, LoopAnalysis &la,
                               const LoopEffects &eff,
                               bool requireExplicitNoUndef,
                               unsigned depth = 0) {
  if (depth > 8)
    return false;
  if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(v)) {
    auto fn =
        mlir::dyn_cast_or_null<cir::FuncOp>(arg.getOwner()->getParentOp());
    if (!fn || &fn.getBody().front() != arg.getOwner())
      return false;
    if (requireExplicitNoUndef &&
        !fn.getArgAttr(arg.getArgNumber(), "cir.noundef"))
      return false;
    return true;
  }
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return false;
  if (auto c = mlir::dyn_cast<cir::ConstantOp>(def))
    return !mlir::isa<cir::PoisonAttr, cir::UndefAttr>(c.getValue());
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (loop->isAncestor(ld)) {
      if (mlir::Value stored = singleStoreLoopLocalValue(ld, loop))
        return isGuaranteedDefinedBefore(stored, loop, la, eff,
                                         requireExplicitNoUndef, depth + 1);
    }
    if (isVolatileOrAtomic(ld) || la.loadMayChange(ld, eff, loop))
      return false;
    auto alloca = ld.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!alloca || loop->isAncestor(alloca))
      return false;
    mlir::Block *blk = alloca->getBlock();
    mlir::Operation *loopAnc = blk->findAncestorOpInBlock(*loop);
    if (!loopAnc)
      return false;
    // Reject if the alloca address escapes, or if any nested-region store /
    // lifetime op may execute before or in the enclosing op of `loop`.
    auto nestedMayPrecedeLoop = [&](mlir::Operation *u) {
      if (u->getBlock() == blk)
        return false;
      mlir::Operation *anc = blk->findAncestorOpInBlock(*u);
      return !anc || anc == loopAnc || anc->isBeforeInBlock(loopAnc);
    };
    for (mlir::Operation *u : cir::nonDebugUsers(alloca.getResult())) {
      if (mlir::isa<cir::LoadOp>(u))
        continue;
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
        if (loop->isAncestor(u) || nestedMayPrecedeLoop(u))
          return false;
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(u);
          st && st.getAddr() == alloca.getResult()) {
        if (nestedMayPrecedeLoop(st))
          return false;
        continue;
      }
      return false;
    }
    // Require an unconditional dominating store of a guaranteed-defined value
    // in `alloca`'s own block before `loopAnc`, with no later lifetime op.
    bool seenAlloca = false;
    bool defined = false;
    for (mlir::Operation &it : *blk) {
      if (cir::isDebugOp(&it))
        continue;
      if (&it == alloca.getOperation()) {
        seenAlloca = true;
        continue;
      }
      if (!seenAlloca)
        continue;
      if (&it == loopAnc)
        break;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(&it);
          st && st.getAddr() == alloca.getResult()) {
        defined = !st.getIsVolatile() &&
                  isGuaranteedDefinedBefore(st.getValue(), loop, la, eff,
                                            requireExplicitNoUndef, depth + 1);
      } else if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(&it) &&
                 it.getNumOperands() > 0 &&
                 it.getOperand(0) == alloca.getResult()) {
        defined = false;
      }
    }
    return defined;
  }
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    mlir::ModuleOp mod = loop->getParentOfType<mlir::ModuleOp>();
    if (!isPureScalarMathCall(call, mod))
      return false;
    cir::FuncOp callee =
        mod ? mod.lookupSymbol<cir::FuncOp>(call.getCalleeAttr())
            : cir::FuncOp();
    for (auto [i, o] : llvm::enumerate(call.getArgOperands())) {
      bool reqNoUndef =
          requireExplicitNoUndef || callArgHasNoUndef(call, callee, i);
      if (!isGuaranteedDefinedBefore(o, loop, la, eff, reqNoUndef, depth + 1))
        return false;
    }
    return true;
  }
  if (def->getNumRegions() != 0 || hasStrictFPConstraints(def) ||
      hasPoisonFastMath(def))
    return false;
  if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(def)) {
    if (intr->getNumResults() != 1 || !isPureLLVMIntrinsic(intr))
      return false;
    return llvm::all_of(intr->getOperands(), [&](mlir::Value o) {
      return isGuaranteedDefinedBefore(o, loop, la, eff, requireExplicitNoUndef,
                                       depth + 1);
    });
  }
  if (auto shuf = mlir::dyn_cast<cir::VecShuffleOp>(def)) {
    auto inVt = mlir::dyn_cast<cir::VectorType>(shuf.getVec1().getType());
    if (!inVt)
      return false;
    uint64_t limit = uint64_t(inVt.getSize()) * 2;
    for (mlir::Attribute a : shuf.getIndices()) {
      auto ia = mlir::dyn_cast<cir::IntAttr>(a);
      auto intTy =
          ia ? mlir::dyn_cast<cir::IntType>(ia.getType()) : cir::IntType();
      if (!ia || !intTy || (intTy.isSigned() && ia.getValue().isNegative()) ||
          !ia.getValue().ult(limit))
        return false;
    }
    return isGuaranteedDefinedBefore(shuf.getVec1(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1) &&
           isGuaranteedDefinedBefore(shuf.getVec2(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (mlir::isa<cir::VecShuffleDynamicOp>(def))
    return false;
  if (auto ext = mlir::dyn_cast<cir::VecExtractOp>(def)) {
    auto vt = mlir::dyn_cast<cir::VectorType>(ext.getVec().getType());
    if (!vt || !isSafeVecIndex(ext.getIndex(), vt))
      return false;
    return isGuaranteedDefinedBefore(ext.getVec(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (auto ins = mlir::dyn_cast<cir::VecInsertOp>(def)) {
    auto vt = mlir::dyn_cast<cir::VectorType>(ins.getVec().getType());
    if (!vt || !isSafeVecIndex(ins.getIndex(), vt))
      return false;
    return isGuaranteedDefinedBefore(ins.getVec(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1) &&
           isGuaranteedDefinedBefore(ins.getValue(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (isPureMathOrBitBuiltinOp(def))
    return llvm::all_of(def->getOperands(), [&](mlir::Value o) {
      return isGuaranteedDefinedBefore(o, loop, la, eff, requireExplicitNoUndef,
                                       depth + 1);
    });
  if (auto u = mlir::dyn_cast<cir::UnaryOp>(def)) {
    if ((u.getKind() != cir::UnaryOpKind::Plus &&
         u.getKind() != cir::UnaryOpKind::Minus &&
         u.getKind() != cir::UnaryOpKind::Not) ||
        u.getNoSignedWrap())
      return false;
    return isGuaranteedDefinedBefore(u.getInput(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (auto bin = mlir::dyn_cast<cir::BinOp>(def)) {
    if (bin.getNoSignedWrap() || bin.getNoUnsignedWrap())
      return false;
    if (bin.getKind() == cir::BinOpKind::Rem &&
        !isSafeConstantIntDivOrRemOp(bin))
      return false;
    if (bin.getKind() == cir::BinOpKind::Div && !isSafeFloatDivOp(bin) &&
        !isSafeConstantIntDivOrRemOp(bin))
      return false;
    return isGuaranteedDefinedBefore(bin.getLhs(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1) &&
           isGuaranteedDefinedBefore(bin.getRhs(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
    cir::CastKind k = cast.getKind();
    if (k == cir::CastKind::float_to_bool &&
        hasStrictFPFuncAttr(loop->getParentOfType<cir::FuncOp>()))
      return false;
    if (k != cir::CastKind::integral && k != cir::CastKind::bitcast &&
        k != cir::CastKind::int_to_bool && k != cir::CastKind::bool_to_int &&
        k != cir::CastKind::int_to_float && k != cir::CastKind::floating &&
        k != cir::CastKind::float_to_bool && k != cir::CastKind::bool_to_float)
      return false;
    return isGuaranteedDefinedBefore(cast.getSrc(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (auto sh = mlir::dyn_cast<cir::ShiftOp>(def)) {
    if (!isSafeConstantShift(sh))
      return false;
    return isGuaranteedDefinedBefore(sh.getValue(), loop, la, eff,
                                     requireExplicitNoUndef, depth + 1);
  }
  if (mlir::isa<cir::CmpOp, cir::SelectOp>(def))
    return llvm::all_of(def->getOperands(), [&](mlir::Value o) {
      return isGuaranteedDefinedBefore(o, loop, la, eff, requireExplicitNoUndef,
                                       depth + 1);
    });
  return false;
}

bool canMaterializePureBefore(mlir::Value v, cir::ForOp loop, LoopAnalysis &la,
                              const LoopEffects &eff, unsigned depth = 0);

bool callArgsSafeForSpeculativeHoist(cir::CallOp call, cir::ForOp loop,
                                     LoopAnalysis &la, const LoopEffects &eff) {
  mlir::ModuleOp mod = loop->getParentOfType<mlir::ModuleOp>();
  cir::FuncOp callee = mod && call.getCalleeAttr()
                           ? mod.lookupSymbol<cir::FuncOp>(call.getCalleeAttr())
                           : cir::FuncOp();
  for (auto [i, o] : llvm::enumerate(call.getArgOperands())) {
    if (!canMaterializePureBefore(o, loop, la, eff))
      return false;
    bool reqNoUndef = callArgHasNoUndef(call, callee, i);
    if (!isGuaranteedDefinedBefore(o, loop, la, eff, reqNoUndef))
      return false;
  }
  return true;
}

/// True when `v` can be materialized before `loop` without trapping or faulting
/// even when `loop` executes zero times (no arbitrary pointer loads, no
/// integer div/rem, no float-to-int casts, no locals whose lifetime starts
/// inside `loop`, and no block arguments owned inside `loop`).
bool canMaterializePureBefore(mlir::Value v, cir::ForOp loop, LoopAnalysis &la,
                              const LoopEffects &eff, unsigned depth) {
  if (depth > 8)
    return false;
  if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(v)) {
    mlir::Operation *owner = arg.getOwner()->getParentOp();
    return !owner || !loop->isAncestor(owner);
  }
  mlir::Operation *def = v.getDefiningOp();
  if (!def || !loop->isAncestor(def))
    return true;
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    mlir::ModuleOp mod = loop->getParentOfType<mlir::ModuleOp>();
    if (!isPureScalarMathCall(call, mod))
      return false;
    cir::FuncOp callee =
        mod && call.getCalleeAttr()
            ? mod.lookupSymbol<cir::FuncOp>(call.getCalleeAttr())
            : cir::FuncOp();
    for (auto [i, o] : llvm::enumerate(call.getArgOperands())) {
      if (!canMaterializePureBefore(o, loop, la, eff, depth + 1))
        return false;
      bool reqNoUndef = callArgHasNoUndef(call, callee, i);
      if (!isGuaranteedDefinedBefore(o, loop, la, eff, reqNoUndef, depth + 1))
        return false;
    }
    return true;
  }
  if (def->getNumRegions() != 0 || hasStrictFPConstraints(def) ||
      hasStrictFPFuncAttr(loop->getParentOfType<cir::FuncOp>()))
    return false;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (mlir::Value stored = singleStoreLoopLocalValue(ld, loop))
      return canMaterializePureBefore(stored, loop, la, eff, depth + 1);
    if (isVolatileOrAtomic(ld) || la.loadMayChange(ld, eff, loop))
      return false;
    auto alloca = ld.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!alloca || loop->isAncestor(alloca))
      return false;
    for (mlir::Operation *u : alloca.getResult().getUsers())
      if (mlir::isa<cir::LifetimeStartOp>(u) && loop->isAncestor(u))
        return false;
    return true;
  }
  if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(def)) {
    if (intr->getNumResults() != 1 || !isPureLLVMIntrinsic(intr))
      return false;
    return llvm::all_of(intr->getOperands(), [&](mlir::Value o) {
      return canMaterializePureBefore(o, loop, la, eff, depth + 1);
    });
  }
  if (mlir::isa<cir::ConstantOp, cir::CmpOp, cir::SelectOp,
                cir::ComplexRealPtrOp, cir::ComplexImagPtrOp>(def) ||
      isPureMathOrBitBuiltinOp(def))
    return llvm::all_of(def->getOperands(), [&](mlir::Value o) {
      return canMaterializePureBefore(o, loop, la, eff, depth + 1);
    });
  if (auto sh = mlir::dyn_cast<cir::ShiftOp>(def)) {
    if (!isSafeConstantShift(sh))
      return false;
    return canMaterializePureBefore(sh.getValue(), loop, la, eff, depth + 1);
  }
  if (auto u = mlir::dyn_cast<cir::UnaryOp>(def)) {
    if (u.getKind() != cir::UnaryOpKind::Plus &&
        u.getKind() != cir::UnaryOpKind::Minus &&
        u.getKind() != cir::UnaryOpKind::Not)
      return false;
    return canMaterializePureBefore(u.getInput(), loop, la, eff, depth + 1);
  }
  if (auto bin = mlir::dyn_cast<cir::BinOp>(def)) {
    if (bin.getKind() == cir::BinOpKind::Rem &&
        !isSafeConstantIntDivOrRemOp(bin))
      return false;
    if (bin.getKind() == cir::BinOpKind::Div && !isSafeFloatDivOp(bin) &&
        !isSafeConstantIntDivOrRemOp(bin))
      return false;
    return canMaterializePureBefore(bin.getLhs(), loop, la, eff, depth + 1) &&
           canMaterializePureBefore(bin.getRhs(), loop, la, eff, depth + 1);
  }
  if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
    cir::CastKind k = cast.getKind();
    if (k == cir::CastKind::float_to_bool &&
        hasStrictFPFuncAttr(loop->getParentOfType<cir::FuncOp>()))
      return false;
    if (k != cir::CastKind::integral && k != cir::CastKind::bitcast &&
        k != cir::CastKind::int_to_bool && k != cir::CastKind::bool_to_int &&
        k != cir::CastKind::int_to_float && k != cir::CastKind::floating &&
        k != cir::CastKind::float_to_bool && k != cir::CastKind::bool_to_float)
      return false;
    return canMaterializePureBefore(cast.getSrc(), loop, la, eff, depth + 1);
  }
  return false;
}

/// Clones the verified 0-trip-safe computation tree of `v` before `loop`.
mlir::Value materializePureBefore(mlir::Value v, cir::ForOp loop,
                                  mlir::IRMapping &map) {
  if (map.contains(v))
    return map.lookup(v);
  mlir::Operation *def = v.getDefiningOp();
  if (!def || !loop->isAncestor(def))
    return v;
  if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (mlir::Value stored = singleStoreLoopLocalValue(ld, loop)) {
      mlir::Value res = materializePureBefore(stored, loop, map);
      map.map(v, res);
      return res;
    }
  }
  for (mlir::Value o : def->getOperands())
    map.map(o, materializePureBefore(o, loop, map));
  mlir::OpBuilder b(loop);
  mlir::Operation *c = b.clone(*def, map);
  // Drop `nsw`/`nuw` and `nnan`/`ninf` fast-math flags on speculatively
  // hoisted arithmetic so a 0-trip loop cannot produce poison into a `noundef`
  // call argument or branch.
  if (auto bin = mlir::dyn_cast<cir::BinOp>(c)) {
    bin.setNoSignedWrap(false);
    bin.setNoUnsignedWrap(false);
  } else if (auto u = mlir::dyn_cast<cir::UnaryOp>(c)) {
    u.setNoSignedWrap(false);
  }
  stripPoisonFastMathFlags(c);
  if (mlir::isa<cir::CallOp>(c))
    stripConvergentAttr(c);
  map.map(v, c->getResult(0));
  return c->getResult(0);
}

/// The calls in `loop`'s body that run in every iteration.
llvm::SmallVector<cir::CallOp> everyIterationCalls(cir::ForOp loop) {
  llvm::SmallVector<cir::CallOp> out;
  if (!loop.getBody().hasOneBlock())
    return out;
  loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      out.push_back(call);
      return mlir::WalkResult::skip();
    }
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
      if (!scope.getScopeRegion().hasOneBlock())
        return mlir::WalkResult::skip();
      return mlir::WalkResult::advance();
    }
    if (op != loop.getOperation() &&
        (mlir::isa<cir::LoopOpInterface>(op) || op->getNumRegions() != 0))
      return mlir::WalkResult::skip();
    return mlir::WalkResult::advance();
  });
  return out;
}

/// The loads in `loop`'s body that run in every iteration: not inside a
/// nested loop, an if or a ternary.
llvm::SmallVector<cir::LoadOp> everyIterationLoads(cir::ForOp loop) {
  llvm::SmallVector<cir::LoadOp> out;
  loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (op != loop.getOperation() &&
        (mlir::isa<cir::LoopOpInterface>(op) || op->getNumRegions() != 0) &&
        !mlir::isa<cir::ScopeOp>(op))
      return mlir::WalkResult::skip();
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
      out.push_back(ld);
    return mlir::WalkResult::advance();
  });
  return out;
}

/// Erase dead in-loop address and pure operand computations of a hoisted op.
/// Extracts defining `Operation *` pointers up front and tracks erased ops in
/// a set so duplicate operands (e.g. `cir.vec.create(%x, %x, ...)`) and
/// non-immediate ancestor diamonds (`[%sh, %tv]` where `%sh` consumes `%tv`)
/// never dereference a freed `mlir::Value`.
void eraseDeadAddresses(llvm::ArrayRef<mlir::Value> roots, cir::ForOp loop) {
  mlir::ModuleOp mod = loop->getParentOfType<mlir::ModuleOp>();
  cir::FuncOp func = loop->getParentOfType<cir::FuncOp>();
  bool strictFPFunc = hasStrictFPFuncAttr(func);
  llvm::SmallVector<mlir::Operation *, 16> worklist;
  for (mlir::Value v : roots)
    if (mlir::Operation *def = v.getDefiningOp())
      if (loop->isAncestor(def))
        worklist.push_back(def);
  llvm::SmallPtrSet<mlir::Operation *, 16> erased;
  while (!worklist.empty()) {
    mlir::Operation *def = worklist.pop_back_val();
    if (erased.contains(def) || !loop->isAncestor(def) ||
        !cir::hasNoNonDebugUses(def) || hasStrictFPConstraints(def))
      continue;
    auto isScalarOrVecFP = [](mlir::Type ty) {
      if (auto vt = mlir::dyn_cast<cir::VectorType>(ty))
        ty = vt.getElementType();
      return mlir::isa<cir::FPTypeInterface>(ty);
    };
    auto isSafeDeadPure = [&](mlir::Operation *op) -> bool {
      if (mlir::isa<cir::GetMemberOp, cir::PtrStrideOp, cir::GetElementOp,
                    cir::LoadOp, cir::ConstantOp>(op))
        return true;
      if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
        if (strictFPFunc && (isScalarOrVecFP(cast.getSrc().getType()) ||
                             isScalarOrVecFP(cast.getType())))
          return false;
        return true;
      }
      if (isPureMathOrBitBuiltinOp(op))
        return true;
      if (auto bin = mlir::dyn_cast<cir::BinOp>(op)) {
        if (bin.getKind() == cir::BinOpKind::Rem)
          return isSafeConstantIntDivOrRemOp(bin);
        if (bin.getKind() == cir::BinOpKind::Div)
          return isSafeFloatDivOp(bin) || isSafeConstantIntDivOrRemOp(bin);
        if (strictFPFunc && isScalarOrVecFP(bin.getType()))
          return false;
        return true;
      }
      if (auto u = mlir::dyn_cast<cir::UnaryOp>(op)) {
        if (strictFPFunc && isScalarOrVecFP(u.getType()))
          return false;
        return u.getKind() == cir::UnaryOpKind::Plus ||
               u.getKind() == cir::UnaryOpKind::Minus ||
               u.getKind() == cir::UnaryOpKind::Not;
      }
      if (auto cmp = mlir::dyn_cast<cir::CmpOp>(op)) {
        if (strictFPFunc && isScalarOrVecFP(cmp.getLhs().getType()))
          return false;
        return true;
      }
      if (mlir::isa<cir::SelectOp, cir::ShiftOp>(op))
        return true;
      if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op))
        return intr->getNumResults() == 1 && isPureLLVMIntrinsic(intr);
      if (auto call = mlir::dyn_cast<cir::CallOp>(op))
        return isPureScalarMathCall(call, mod);
      return false;
    };
    if (!isSafeDeadPure(def))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(def))
      if (isVolatileOrAtomic(ld))
        continue;
    for (mlir::Value o : def->getOperands())
      if (mlir::Operation *op = o.getDefiningOp())
        if (!erased.contains(op) && loop->isAncestor(op))
          worklist.push_back(op);
    erased.insert(def);
    cir::eraseWithDebugUses(def);
  }
}

bool LoopOptPass::transformLicm(cir::FuncOp func, const mlir::DataLayout &dl) {
  LoopAnalysis la(func, dl, objectModel);
  la.allowInPlace = true;
  recognizeAll(la, func);
  bool changed = false;
  for (auto &[op, s] : la.shapes) {
    cir::ForOp loop = s.loop;
    llvm::SmallPtrSet<mlir::Operation *, 8> ivReads(s.ivReads.begin(),
                                                    s.ivReads.end());
    LoopEffects eff = la.effectsOf(loop);
    unsigned hoisted = 0;
    for (cir::LoadOp ld : everyIterationLoads(loop)) {
      if (ivReads.contains(ld) || ld.getIsVolatile() || ld.getMemOrder())
        continue;
      Address a = la.decompose(ld.getAddr());
      // A local is SROA's; only memory reached through `this`, a reference
      // or a global is worth moving.
      if (a.kind == BaseKind::Local || a.kind == BaseKind::Unknown ||
          !a.offset.valid || a.offset.dependsOnAnyLoop() || a.offset.symbol)
        continue;
      if (a.kind != BaseKind::Global) {
        std::optional<int64_t> bytes = readableBytes(a, func, la);
        if (!bytes ||
            a.offset.constant + (int64_t)la.typeSize(ld.getType()) > *bytes ||
            a.offset.constant < 0)
          continue;
      }
      if (la.loadMayChange(ld, eff, loop))
        continue;
      mlir::IRMapping map;
      mlir::Value v = materializeBefore(ld.getResult(), loop, la, eff, map);
      if (!v || v == ld.getResult())
        continue;
      mlir::Value addr = ld.getAddr();
      ld.getResult().replaceAllUsesWith(v);
      ld.erase();
      eraseDeadAddresses(addr, loop);
      ++hoisted;
    }
    // Const accessors of a container whose header the loop leaves alone, with
    // operands that do not change: `span[ch]`, `v.size()`, `v.data()`. A
    // checked `operator[]` may trap, so it moves only out of a loop that runs
    // at least once; the others also out of any loop whose container object
    // is always readable.
    unsigned callsHoisted = 0;
    for (cir::CallOp call : everyIterationCalls(loop)) {
      std::optional<ContainerCall> cc = classifyContainerCall(call);
      if (!cc || call.getNumResults() != 1 ||
          !la.isNoThrowContainerCall(call) || call.getException() ||
          !call.getCleanup().empty() ||
          (cc->member != ContainerMember::Size &&
           cc->member != ContainerMember::Empty &&
           cc->member != ContainerMember::Data &&
           cc->member != ContainerMember::Begin &&
           cc->member != ContainerMember::End &&
           cc->member != ContainerMember::Index))
        continue;
      Address obj = la.decompose(cc->object);
      if (obj.kind == BaseKind::Unknown || !obj.offset.valid ||
          obj.offset.dependsOnAnyLoop())
        continue;
      // std::array's accessors compute an address inside the object and read
      // nothing.
      if (cc->family != ContainerFamily::Array &&
          !la.containerHeaderInvariant(obj, eff, loop))
        continue;
      // Every iteration runs the call only when nothing leaves the
      // iteration early.
      // An exception thrown earlier in an iteration would skip a call that
      // now runs before the loop.
      bool runsOnce = s.constTripCount && *s.constTripCount >= 1 &&
                      !s.inPlaceOnly && !eff.mayThrow;
      if (!runsOnce) {
        if (cc->member == ContainerMember::Index)
          continue;
        std::optional<int64_t> bytes = readableBytes(obj, func, la);
        if (obj.kind != BaseKind::Global && !bytes)
          continue;
      }
      mlir::IRMapping map;
      bool ok = true;
      for (mlir::Value o : call->getOperands()) {
        mlir::Value v = materializeBefore(o, loop, la, eff, map);
        if (!v) {
          ok = false;
          break;
        }
        map.map(o, v);
      }
      if (!ok)
        continue;
      mlir::OpBuilder b(loop);
      mlir::Operation *moved = b.clone(*call.getOperation(), map);
      llvm::SmallVector<mlir::Value> operands(call->getOperands());
      call->getResult(0).replaceAllUsesWith(moved->getResult(0));
      call.erase();
      eraseDeadAddresses(operands, loop);
      ++callsHoisted;
    }
    // Pure, zero-pointer, non-trapping LLVM intrinsics whose operands are
    // 0-trip-safe and loop-invariant (e.g. CUDA coordinate SREGs `tid`/`ctaid`/
    // `ntid`/`nctaid`, pure NVPTX math, x86 CRC32/BMI2/SSE2, AArch64 CRC32).
    unsigned intrsHoisted = 0;
    for (cir::LLVMIntrinsicCallOp intr : everyIterationPureIntrinsics(loop)) {
      if (cir::hasNoNonDebugUses(intr)) {
        cir::eraseWithDebugUses(intr);
        continue;
      }
      if (!llvm::all_of(intr->getOperands(), [&](mlir::Value o) {
            return canMaterializePureBefore(o, loop, la, eff);
          }))
        continue;
      mlir::IRMapping map;
      for (mlir::Value o : intr->getOperands())
        map.map(o, materializePureBefore(o, loop, map));
      mlir::OpBuilder b(loop);
      mlir::Operation *moved = b.clone(*intr.getOperation(), map);
      stripPoisonFastMathFlags(moved);
      llvm::SmallVector<mlir::Value> operands(intr->getOperands());
      intr->getResult(0).replaceAllUsesWith(moved->getResult(0));
      intr.erase();
      eraseDeadAddresses(operands, loop);
      ++intrsHoisted;
    }
    mlir::ModuleOp mod = func->getParentOfType<mlir::ModuleOp>();
    unsigned pureCallsHoisted = 0;
    for (cir::CallOp call : everyIterationPureScalarCalls(loop, mod)) {
      if (cir::hasNoNonDebugUses(call)) {
        cir::eraseWithDebugUses(call);
        continue;
      }
      if (!callArgsSafeForSpeculativeHoist(call, loop, la, eff))
        continue;
      llvm::SmallVector<mlir::Value, 4> operands(call.getArgOperands().begin(),
                                                 call.getArgOperands().end());
      mlir::IRMapping map;
      for (mlir::Value o : operands)
        map.map(o, materializePureBefore(o, loop, map));
      mlir::OpBuilder b(loop);
      mlir::Operation *hoistedCall = b.clone(*call.getOperation(), map);
      stripPoisonFastMathFlags(hoistedCall);
      stripConvergentAttr(hoistedCall);
      call->getResult(0).replaceAllUsesWith(hoistedCall->getResult(0));
      call.erase();
      eraseDeadAddresses(operands, loop);
      ++pureCallsHoisted;
    }
    unsigned mathOpsHoisted = 0;
    for (mlir::Operation *mop : everyIterationPureMathOps(loop)) {
      if (cir::hasNoNonDebugUses(mop)) {
        cir::eraseWithDebugUses(mop);
        continue;
      }
      if (!llvm::all_of(mop->getOperands(), [&](mlir::Value o) {
            return canMaterializePureBefore(o, loop, la, eff);
          }))
        continue;
      llvm::SmallVector<mlir::Value, 4> operands(mop->getOperands().begin(),
                                                 mop->getOperands().end());
      mlir::IRMapping map;
      for (mlir::Value o : operands)
        map.map(o, materializePureBefore(o, loop, map));
      mlir::OpBuilder b(loop);
      mlir::Operation *hoistedOp = b.clone(*mop, map);
      stripPoisonFastMathFlags(hoistedOp);
      mop->getResult(0).replaceAllUsesWith(hoistedOp->getResult(0));
      mop->erase();
      eraseDeadAddresses(operands, loop);
      ++mathOpsHoisted;
    }
    // Loop-invariant pure scalar/vector arithmetic, bitwise, compare, select,
    // safe-shift, and non-trapping cast expressions whose operands are outside
    // `loop` (or constants), hoisted iteratively after loads/calls/intrinsics
    // (e.g. CUDA `blockIdx.x * blockDim.x + threadIdx.x` or server loop scale
    // expressions). Drops `nsw`/`nuw` and poison FMF for 0-trip safety.
    unsigned exprsHoisted = 0;
    if (loop.getBody().hasOneBlock() && !hasStrictFPFuncAttr(func)) {
      auto isOutsideOrConst = [&](mlir::Value v) {
        if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(v)) {
          mlir::Operation *owner = arg.getOwner()->getParentOp();
          return !owner || !loop->isAncestor(owner);
        }
        mlir::Operation *def = v.getDefiningOp();
        if (!def || !loop->isAncestor(def))
          return true;
        return mlir::isa<cir::ConstantOp>(def);
      };
      auto isNonExternWeakDefinedGlobal =
          [&](mlir::StringAttr symName) -> cir::GlobalOp {
        auto g = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
            func, symName);
        if (!g || g.isDeclaration() || g.getTlsModel() ||
            g.getLinkage() == cir::GlobalLinkageKind::ExternalWeakLinkage)
          return {};
        return g;
      };
      auto isConstantStaticGlobal = [&](cir::GlobalOp g) -> bool {
        if (!g || g.isDeclaration() || !g.getConstant() ||
            !g.getInitialValueAttr() || !g.getCtorRegion().empty() ||
            !g.getDtorRegion().empty() || g.getTlsModel())
          return false;
        auto lnk = g.getLinkage();
        return lnk == cir::GlobalLinkageKind::InternalLinkage ||
               lnk == cir::GlobalLinkageKind::PrivateLinkage ||
               (g.getDsoLocal() &&
                (lnk == cir::GlobalLinkageKind::ExternalLinkage ||
                 lnk == cir::GlobalLinkageKind::LinkOnceODRLinkage ||
                 lnk == cir::GlobalLinkageKind::WeakODRLinkage));
      };
      auto isHoistablePureExpr = [&](mlir::Operation *op) -> bool {
        if (op->getNumResults() != 1 || op->getNumRegions() != 0 ||
            hasStrictFPConstraints(op))
          return false;
        if (auto gg = mlir::dyn_cast<cir::GetGlobalOp>(op)) {
          auto g = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
              func, gg.getNameAttr());
          return g && !g.getTlsModel();
        }
        if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op))
          return isPureLLVMIntrinsic(intr);
        if (op->getNumOperands() == 0)
          return false;
        if (auto bin = mlir::dyn_cast<cir::BinOp>(op)) {
          if (bin.getKind() == cir::BinOpKind::Rem)
            return isSafeConstantIntDivOrRemOp(bin);
          if (bin.getKind() == cir::BinOpKind::Div)
            return isSafeFloatDivOp(bin) || isSafeConstantIntDivOrRemOp(bin);
          return true;
        }
        if (auto u = mlir::dyn_cast<cir::UnaryOp>(op))
          return u.getKind() == cir::UnaryOpKind::Plus ||
                 u.getKind() == cir::UnaryOpKind::Minus ||
                 u.getKind() == cir::UnaryOpKind::Not;
        if (auto sh = mlir::dyn_cast<cir::ShiftOp>(op))
          return isSafeConstantShift(sh);
        if (mlir::isa<cir::CmpOp, cir::VecCmpOp, cir::SelectOp>(op) ||
            isPureMathOrBitBuiltinOp(op))
          return true;
        if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
          cir::CastKind k = cast.getKind();
          if (k == cir::CastKind::float_to_bool && hasStrictFPFuncAttr(func))
            return false;
          return k == cir::CastKind::integral || k == cir::CastKind::floating ||
                 k == cir::CastKind::int_to_float ||
                 k == cir::CastKind::int_to_bool ||
                 k == cir::CastKind::bool_to_int ||
                 k == cir::CastKind::float_to_bool ||
                 k == cir::CastKind::bool_to_float ||
                 k == cir::CastKind::bitcast ||
                 k == cir::CastKind::array_to_ptrdecay;
        }
        if (mlir::isa<cir::GetMemberOp, cir::GetElementOp, cir::PtrStrideOp>(
                op)) {
          Address a = la.decompose(op->getResult(0));
          if (a.kind != BaseKind::Global || !a.offset.valid ||
              a.offset.dependsOnAnyLoop() || a.offset.symbol ||
              a.offset.constant < 0)
            return false;
          cir::GlobalOp g = isNonExternWeakDefinedGlobal(a.global);
          if (!g)
            return false;
          int64_t total = static_cast<int64_t>(la.typeSize(g.getSymType()));
          return total > 0 && a.offset.constant <= total;
        }
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
          if (isVolatileOrAtomic(ld))
            return false;
          Address a = la.decompose(ld.getAddr());
          if (a.kind != BaseKind::Global || !a.offset.valid ||
              a.offset.dependsOnAnyLoop() || a.offset.symbol ||
              a.offset.constant < 0)
            return false;
          auto g = mlir::SymbolTable::lookupNearestSymbolFrom<cir::GlobalOp>(
              func, a.global);
          if (!isConstantStaticGlobal(g))
            return false;
          int64_t ldBytes = static_cast<int64_t>(la.typeSize(ld.getType()));
          int64_t totalBytes =
              static_cast<int64_t>(la.typeSize(g.getSymType()));
          if (ldBytes <= 0 || totalBytes <= 0 || ldBytes > totalBytes ||
              a.offset.constant > totalBytes - ldBytes)
            return false;
          if (!ld.getAlignment() || !g.getAlignment() ||
              *ld.getAlignment() == 0 ||
              *ld.getAlignment() > *g.getAlignment() ||
              (a.offset.constant % static_cast<int64_t>(*ld.getAlignment())) !=
                  0)
            return false;
          return true;
        }
        return false;
      };
      for (unsigned pass = 0; pass < 8; ++pass) {
        llvm::SmallVector<mlir::Operation *> candidates;
        loop.getBody().walk<mlir::WalkOrder::PreOrder>(
            [&](mlir::Operation *op) {
              if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op)) {
                if (!scope.getScopeRegion().hasOneBlock())
                  return mlir::WalkResult::skip();
                return mlir::WalkResult::advance();
              }
              if (op != loop.getOperation() &&
                  (mlir::isa<cir::LoopOpInterface>(op) ||
                   op->getNumRegions() != 0))
                return mlir::WalkResult::skip();
              if (isHoistablePureExpr(op) &&
                  llvm::all_of(op->getOperands(), isOutsideOrConst) &&
                  (mlir::isa<cir::GetGlobalOp, cir::LLVMIntrinsicCallOp>(op) ||
                   llvm::any_of(op->getOperands(), [&](mlir::Value o) {
                     mlir::Operation *d = o.getDefiningOp();
                     return !d || !mlir::isa<cir::ConstantOp>(d);
                   })))
                candidates.push_back(op);
              return mlir::WalkResult::advance();
            });
        bool passChanged = false;
        for (mlir::Operation *cand : candidates) {
          if (cir::hasNoNonDebugUses(cand)) {
            llvm::SmallVector<mlir::Value, 4> deadOps(
                cand->getOperands().begin(), cand->getOperands().end());
            cir::eraseWithDebugUses(cand);
            eraseDeadAddresses(deadOps, loop);
            passChanged = true;
            continue;
          }
          if (!llvm::all_of(cand->getOperands(), isOutsideOrConst))
            continue;
          mlir::IRMapping map;
          mlir::OpBuilder b(loop);
          llvm::SmallVector<mlir::Value, 4> origOps(cand->getOperands().begin(),
                                                    cand->getOperands().end());
          for (mlir::Value o : origOps) {
            if (auto c = o.getDefiningOp<cir::ConstantOp>();
                c && loop->isAncestor(c)) {
              if (!map.contains(o))
                map.map(o, b.clone(*c.getOperation())->getResult(0));
            }
          }
          mlir::Operation *hoistedOp = b.clone(*cand, map);
          if (auto bin = mlir::dyn_cast<cir::BinOp>(hoistedOp)) {
            bin.setNoSignedWrap(false);
            bin.setNoUnsignedWrap(false);
          } else if (auto u = mlir::dyn_cast<cir::UnaryOp>(hoistedOp)) {
            u.setNoSignedWrap(false);
          }
          stripPoisonFastMathFlags(hoistedOp);
          cand->getResult(0).replaceAllUsesWith(hoistedOp->getResult(0));
          cand->erase();
          eraseDeadAddresses(origOps, loop);
          ++exprsHoisted;
          passChanged = true;
        }
        if (!passChanged)
          break;
      }
    }
    // Guaranteed-to-execute (`constTripCount >= 1`, trap-free entry prefix)
    // pure `cir.asm` with `cir.asm_readnone` (e.g. CUDA PTX bf16/fp16 scalar
    // conversions on loop-invariant operands). Never speculated into 0-trip
    // loops or past potentially faulting memory accesses.
    unsigned asmsHoisted = 0;
    if (loop.getBody().hasOneBlock() && !hasStrictFPFuncAttr(func) &&
        s.constTripCount && *s.constTripCount >= 1 && !s.inPlaceOnly) {
      auto isScalarOrVecNonPtr = [](mlir::Type t) {
        if (auto vt = mlir::dyn_cast<cir::VectorType>(t))
          t = vt.getElementType();
        return mlir::isa<cir::IntType, cir::BoolType, cir::FPTypeInterface>(t);
      };
      auto isOutsideLoopVal = [&](mlir::Value v) {
        if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(v)) {
          mlir::Operation *owner = arg.getOwner()->getParentOp();
          return !owner || !loop->isAncestor(owner);
        }
        mlir::Operation *def = v.getDefiningOp();
        return !def || !loop->isAncestor(def);
      };
      auto isNonTrappingPrefixOp = [&](mlir::Operation *op) -> bool {
        if (cir::isDebugOp(op) ||
            mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CmpOp, cir::VecCmpOp,
                      cir::SelectOp, cir::PtrStrideOp, cir::GetMemberOp,
                      cir::GetElementOp, cir::LifetimeStartOp,
                      cir::LifetimeEndOp>(op) ||
            isPureMathOrBitBuiltinOp(op))
          return true;
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
          return !isVolatileOrAtomic(ld) &&
                 ld.getAddr().getDefiningOp<cir::AllocaOp>() != nullptr;
        if (auto st = mlir::dyn_cast<cir::StoreOp>(op))
          return !isVolatileOrAtomic(st) &&
                 st.getAddr().getDefiningOp<cir::AllocaOp>() != nullptr;
        if (auto bin = mlir::dyn_cast<cir::BinOp>(op))
          return (bin.getKind() != cir::BinOpKind::Rem ||
                  isSafeConstantIntDivOrRemOp(bin)) &&
                 (bin.getKind() != cir::BinOpKind::Div ||
                  isSafeFloatDivOp(bin) || isSafeConstantIntDivOrRemOp(bin));
        if (auto u = mlir::dyn_cast<cir::UnaryOp>(op))
          return u.getKind() == cir::UnaryOpKind::Plus ||
                 u.getKind() == cir::UnaryOpKind::Minus ||
                 u.getKind() == cir::UnaryOpKind::Not;
        if (auto sh = mlir::dyn_cast<cir::ShiftOp>(op))
          return isSafeConstantShift(sh);
        if (auto cast = mlir::dyn_cast<cir::CastOp>(op)) {
          cir::CastKind k = cast.getKind();
          return k == cir::CastKind::integral || k == cir::CastKind::floating ||
                 k == cir::CastKind::int_to_float ||
                 k == cir::CastKind::int_to_bool ||
                 k == cir::CastKind::bool_to_int || k == cir::CastKind::bitcast;
        }
        if (auto intr = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op))
          return intr->getNumResults() == 1 && isPureLLVMIntrinsic(intr);
        return false;
      };
      llvm::SmallVector<cir::InlineAsmOp, 4> safeAsms;
      for (mlir::Operation &bodyOp : loop.getBody().front()) {
        if (auto asmOp = mlir::dyn_cast<cir::InlineAsmOp>(&bodyOp)) {
          if (!asmOp.getSideEffects() && asmOp->hasAttr("cir.asm_readnone") &&
              !asmOp->hasAttr("convergent") &&
              !asmOp->hasAttr("cir.asm_convergent") &&
              asmOp->getNumResults() == 1 &&
              isScalarOrVecNonPtr(asmOp->getResult(0).getType()) &&
              llvm::all_of(asmOp->getOperands(), [&](mlir::Value o) {
                return isScalarOrVecNonPtr(o.getType()) && isOutsideLoopVal(o);
              })) {
            safeAsms.push_back(asmOp);
            continue;
          }
          break;
        }
        if (!isNonTrappingPrefixOp(&bodyOp))
          break;
      }
      for (cir::InlineAsmOp asmOp : safeAsms) {
        mlir::OpBuilder b(loop);
        mlir::Operation *hoistedAsm = b.clone(*asmOp.getOperation());
        asmOp->getResult(0).replaceAllUsesWith(hoistedAsm->getResult(0));
        asmOp.erase();
        ++asmsHoisted;
      }
    }
    if (callsHoisted) {
      stats.loadsHoisted += callsHoisted;
      changed = true;
      remark(op, llvm::Twine("moved ") + llvm::Twine(callsHoisted) +
                     " container accessor call(s) the loop cannot change out "
                     "of it");
    }
    if (intrsHoisted || pureCallsHoisted || mathOpsHoisted || exprsHoisted ||
        asmsHoisted) {
      stats.loadsHoisted += intrsHoisted + pureCallsHoisted + mathOpsHoisted +
                            exprsHoisted + asmsHoisted;
      changed = true;
      remark(op, llvm::Twine("moved ") +
                     llvm::Twine(intrsHoisted + pureCallsHoisted +
                                 mathOpsHoisted + exprsHoisted + asmsHoisted) +
                     " pure intrinsic/scalar call(s) the loop cannot change "
                     "out of it");
    }
    if (hoisted) {
      stats.loadsHoisted += hoisted;
      changed = true;
      remark(op, llvm::Twine("moved ") + llvm::Twine(hoisted) +
                     " load(s) the loop cannot change out of it");
    }
  }
  return changed;
}

//===----------------------------------------------------------------------===//
// census
//===----------------------------------------------------------------------===//

void LoopOptPass::census(cir::FuncOp func, const mlir::DataLayout &dl) {
  LoopAnalysis la(func, dl, objectModel);
  llvm::DenseMap<mlir::Operation *, Reject> rejects;
  recognizeAll(la, func, &rejects);
  // The loops that only the in-place transforms may change.
  LoopAnalysis relaxed(func, dl, objectModel);
  relaxed.allowInPlace = true;
  llvm::DenseMap<mlir::Operation *, Reject> relaxedRejects;
  recognizeAll(relaxed, func, &relaxedRejects);

  std::unique_ptr<llvm::raw_fd_ostream> out;
  if (!censusFile.empty()) {
    std::error_code ec;
    out = std::make_unique<llvm::raw_fd_ostream>(censusFile, ec,
                                                 llvm::sys::fs::OF_Append);
    if (ec)
      out.reset();
  }
  auto depthOf = [](mlir::Operation *op) {
    unsigned d = 0;
    for (mlir::Operation *p = op->getParentOp(); p; p = p->getParentOp())
      if (mlir::isa<cir::LoopOpInterface>(p))
        ++d;
    return d;
  };
  auto familyName = [](ContainerFamily f) {
    switch (f) {
    case ContainerFamily::Vector:
      return "vector";
    case ContainerFamily::AliasedVector:
      return "aliased_vector";
    case ContainerFamily::BasicString:
      return "string";
    case ContainerFamily::SmallVector:
      return "small_vector";
    case ContainerFamily::Array:
      return "array";
    case ContainerFamily::Span:
      return "span";
    }
    return "?";
  };
  func.walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (!mlir::isa<cir::LoopOpInterface>(op))
      return;
    ++stats.loops;
    std::string line;
    llvm::raw_string_ostream os(line);
    os << "{\"func\":\"" << func.getSymName() << "\"";
    os << ",\"op\":\"" << op->getName().getStringRef() << "\"";
    os << ",\"depth\":" << depthOf(op);
    bool inner = true;
    for (mlir::Region &r : op->getRegions())
      r.walk([&](mlir::Operation *o) {
        if (mlir::isa<cir::LoopOpInterface>(o))
          inner = false;
      });
    os << ",\"innermost\":" << (inner ? "true" : "false");
    // A condition that is a constant: `do { } while (0)` in a macro, or
    // `while (true)`.
    for (mlir::Region &r : op->getRegions())
      for (mlir::Block &blk : r)
        if (auto c = mlir::dyn_cast<cir::ConditionOp>(blk.getTerminator())) {
          mlir::Value v = c.getCondition();
          if (auto cast = v.getDefiningOp<cir::CastOp>())
            v = cast.getSrc();
          if (auto k = v.getDefiningOp<cir::ConstantOp>()) {
            if (auto b = mlir::dyn_cast<cir::BoolAttr>(k.getValue()))
              os << ",\"cond_const\":" << (b.getValue() ? "true" : "false");
            else if (auto n = mlir::dyn_cast<cir::IntAttr>(k.getValue()))
              os << ",\"cond_const\":"
                 << (n.getValue().isZero() ? "false" : "true");
          }
        }
    // A range-for: CIRGen names its iterator locals `__begin<N>`.
    if (auto f = mlir::dyn_cast<cir::ForOp>(op)) {
      cir::AllocaOp beginLocal;
      f.getCond().walk([&](mlir::Operation *o) {
        for (mlir::Value v : o->getOperands())
          if (auto a = v.getDefiningOp<cir::AllocaOp>())
            if (a.getName().starts_with("__begin"))
              beginLocal = a;
      });
      if (beginLocal) {
        std::string ty;
        llvm::raw_string_ostream tos(ty);
        beginLocal.getAllocaType().print(tos);
        if (ty.size() > 120)
          ty.resize(120);
        std::string esc;
        for (char ch : ty)
          if (ch != '"' && ch != '\\')
            esc.push_back(ch);
        os << ",\"range_for\":true,\"iter\":\"" << esc << "\"";
      }
    }
    auto it = la.shapes.find(op);
    if (it == la.shapes.end()) {
      llvm::StringRef why = mlir::isa<cir::ForOp>(op)
                                ? rejectName(rejects.lookup(op))
                                : llvm::StringRef("not-a-for");
      os << ",\"raised\":false,\"reason\":\"" << why << "\"";
      if (relaxed.shapes.count(op)) {
        os << ",\"in_place\":true";
        if (size_t n = relaxed.appendsPerIteration(relaxed.shapes[op]).size())
          os << ",\"appends_once\":" << n;
      } else if (mlir::isa<cir::ForOp>(op) &&
                 relaxedRejects.lookup(op) != rejects.lookup(op))
        os << ",\"in_place_reason\":\"" << rejectName(relaxedRejects.lookup(op))
           << "\"";
      os << "}";
      if (out)
        *out << line << "\n";
      mlir::emitRemark(op->getLoc())
          << "[CIR-PASS-ANALYSIS:cir-loop-opt] " << line;
      return;
    }
    ++stats.recognized;
    LoopShape &s = it->second;
    if (s.kind == LoopKind::Counted)
      ++stats.counted;
    else
      ++stats.ranges;
    {
      EntryTrip et = entryTrip(s);
      os << ",\"entry_trip\":\""
         << (et.constant ? "constant"
             : et.sizeOf ? "container-size"
             : et.value  ? "value"
                         : "none")
         << "\"";
      size_t appends = la.appendsPerIteration(s).size();
      if (appends)
        os << ",\"appends_once\":" << appends;
    }
    LoopEffects e = la.effectsOf(s.loop);
    os << ",\"raised\":true,\"kind\":\""
       << (s.kind == LoopKind::Counted
               ? "counted"
               : (s.wrapIter ? "range-wrap" : "range-ptr"))
       << "\"";
    if (s.constTripCount)
      os << ",\"trip\":" << *s.constTripCount;
    if (s.boundCall)
      os << ",\"container\":\"" << familyName(s.boundCall->family) << "\"";
    os << ",\"bound_in_cond\":" << (s.boundOps.empty() ? "false" : "true");
    os << ",\"calls\":" << e.numCalls
       << ",\"unknown_calls\":" << e.numUnknownCalls
       << ",\"may_throw\":" << (e.mayThrow ? "true" : "false");
    unsigned unknownAddr = 0, affineAcc = 0;
    for (const Access &a : e.accesses) {
      if (a.iterationPrivate)
        continue;
      if (a.addr.kind == BaseKind::Unknown)
        ++unknownAddr;
      else if (a.addr.offset.valid && a.addr.offset.coeffOf(s.loop) != 0)
        ++affineAcc;
    }
    os << ",\"accesses\":" << e.accesses.size()
       << ",\"affine_accesses\":" << affineAcc
       << ",\"unknown_addresses\":" << unknownAddr;
    // Checked operator[] calls on the bounding vector with index i.
    unsigned checked = 0;
    s.loop.getBody().walk([&](cir::CallOp call) {
      std::optional<ContainerCall> cc = classifyContainerCall(call);
      if (cc && cc->member == ContainerMember::Index)
        ++checked;
    });
    os << ",\"index_calls\":" << checked;
    if (s.constTripCount && inner) {
      UnrollCost c = unrollCost(s, la, *s.constTripCount);
      os << ",\"unroll_rolled\":" << c.rolled
         << ",\"unroll_unrolled\":" << c.unrolled;
    }
    std::string why;
    bool par = inner && parallelLegal(e, s.loop, la, why);
    os << ",\"parallel\":" << (par ? "true" : "false");
    // Nest shape: a perfect nest has only the inner loop in its body.
    if (!inner) {
      unsigned loopsInBody = 0, otherOps = 0;
      s.loop.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *o) {
        if (mlir::isa<cir::LoopOpInterface>(o)) {
          ++loopsInBody;
          return mlir::WalkResult::skip();
        }
        if (!mlir::isa<cir::ScopeOp, cir::YieldOp, cir::AllocaOp,
                       cir::ConstantOp, cir::LifetimeStartOp,
                       cir::LifetimeEndOp>(o))
          ++otherOps;
        return mlir::WalkResult::advance();
      });
      os << ",\"inner_loops\":" << loopsInBody
         << ",\"nest_other_ops\":" << otherOps;
      if (s.kind == LoopKind::Counted)
        if (LoopShape *in = perfectInner(s, la)) {
          os << ",\"perfect\":true";
          if (!containsLoop(in->loop)) {
            std::string whyNot;
            int score = 0;
            llvm::SmallPtrSet<mlir::Operation *, 8> hoist;
            bool ok = interchangeLegal(s, *in, la, func, /*arrayBounds=*/false,
                                       whyNot, score, hoist);
            os << ",\"interchange\":\"" << (ok ? "yes" : whyNot) << "\"";
            std::string whyAB;
            hoist.clear();
            bool okAB = interchangeLegal(s, *in, la, func, /*arrayBounds=*/true,
                                         whyAB, score, hoist);
            os << ",\"interchange_ab\":\"" << (okAB ? "yes" : whyAB) << "\"";
            os << ",\"trips\":\"" << (s.constTripCount ? "c" : "s")
               << (in->constTripCount ? "c" : "s") << "\"";
          }
        }
    }
    os << "}";
    if (out)
      *out << line << "\n";
    mlir::emitRemark(op->getLoc())
        << "[CIR-PASS-ANALYSIS:cir-loop-opt] " << line;
  });
}

void LoopOptPass::runOnFunction(cir::FuncOp func, const mlir::DataLayout &dl) {
  if (doCensus)
    census(func, dl);
  if (doBounds)
    transformBounds(func, dl);
  if (doInterchange)
    transformInterchange(func, dl);
  if (doLicm)
    transformLicm(func, dl);
  if (doFuse)
    transformFuse(func, dl);
  if (doUnroll)
    transformUnroll(func, dl);
  if (doParallel)
    transformParallel(func, dl);
}

void LoopOptPass::runOnOperation() {
  for (const std::string &t : transforms) {
    llvm::StringRef name(t);
    bool all = name == "all";
    if (all || name == "bounds")
      doBounds = true;
    if (all || name == "unroll")
      doUnroll = true;
    if (all || name == "fuse")
      doFuse = true;
    if (all || name == "interchange")
      doInterchange = true;
    if (all || name == "licm")
      doLicm = true;
    if (all || name == "parallel")
      doParallel = true;
    if (name == "census")
      doCensus = true;
    if (name == "remarks")
      remarks = true;
    // Not part of `all`: see LoopAnalysis.
    if (name == "object-model")
      objectModel = true;
    // Not part of `all`: it copies callees into loops.
    if (name == "inline")
      doInline = true;
    if (name == "array-bounds")
      arrayBounds = true;
    // Not part of `all`: it reads the bodies of other functions.
    if (name == "callee-facts")
      doCalleeFacts = true;
    if (!all && !llvm::is_contained(
                    llvm::ArrayRef<llvm::StringRef>{
                        "bounds", "unroll", "fuse", "interchange", "licm",
                        "parallel", "census", "remarks", "object-model",
                        "inline", "array-bounds", "callee-facts"},
                    name)) {
      getOperation().emitError("cir-loop-opt: unknown transform '")
          << name << "'";
      return signalPassFailure();
    }
  }
  remarksOn = remarks;
  mlir::ModuleOp module = getOperation();
  mlir::DataLayout dl(module);
  std::optional<CalleeFacts> facts;
  if (doCalleeFacts)
    facts.emplace();
  LoopAnalysis::calleeFacts = facts ? &*facts : nullptr;
  llvm::SmallVector<cir::FuncOp> funcs;
  module.walk([&](cir::FuncOp f) {
    if (!f.isDeclaration())
      funcs.push_back(f);
  });
  std::optional<mlir::SymbolTable> symbols;
  if (doInline)
    symbols.emplace(module);
  for (cir::FuncOp f : funcs) {
    // Skip unmodeled control flow: there block order is not execution order.
    if (cir::findUnmodeledControlFlowOrReturnsTwice(f)) {
      if (doCensus)
        census(f, dl);
      continue;
    }
    if (!doInline || !inlineWhereTransformsFire(f, dl, *symbols))
      runOnFunction(f, dl);
  }
  LoopAnalysis::calleeFacts = nullptr;
}

namespace {
/// Swallows the remarks emitted while it lives, so that only the function
/// that is kept reports.
struct RemarkBuffer {
  struct Entry {
    mlir::Location loc;
    std::string text;
  };
  llvm::SmallVector<Entry> entries;
  mlir::ScopedDiagnosticHandler handler;

  explicit RemarkBuffer(mlir::MLIRContext *ctx)
      : handler(ctx, [this](mlir::Diagnostic &d) -> mlir::LogicalResult {
          if (d.getSeverity() != mlir::DiagnosticSeverity::Remark)
            return mlir::failure();
          entries.push_back({d.getLocation(), d.str()});
          return mlir::success();
        }) {}
};
} // namespace

/// The rolled cost estimate of each innermost loop of `f` with a small
/// constant trip count, by the loop's location.
llvm::DenseMap<mlir::Attribute, int64_t>
LoopOptPass::rolledCosts(cir::FuncOp f, const mlir::DataLayout &dl) {
  llvm::DenseMap<mlir::Attribute, int64_t> rolled;
  LoopAnalysis la(f, dl, objectModel);
  recognizeAll(la, f);
  for (auto &[op, s] : la.shapes)
    if (s.constTripCount && !containsLoop(s.loop))
      rolled[s.loop.getLoc()] = unrollCost(s, la, *s.constTripCount).rolled;
  return rolled;
}

/// How many loop-changing transforms fire on a copy of `f`: fusions,
/// interchanges, and full unrolls whose unrolled estimate
/// exceeds neither the rolled estimate of the same loop as written
/// (`rolled`) nor that of the loop it unrolls, without the unroll slack. A copy
/// of a call-heavy loop that unrolls only once its callees are inlined counts
/// nothing. The copy and its remarks are dropped; the statistics stay as they
/// were.
unsigned
LoopOptPass::evaluate(cir::FuncOp f, const mlir::DataLayout &dl,
                      mlir::SymbolTable &symbols,
                      const llvm::DenseMap<mlir::Attribute, int64_t> &rolled) {
  auto scratch = mlir::cast<cir::FuncOp>(f->clone());
  symbols.insert(scratch, std::next(mlir::Block::iterator(f)));
  Stats before = stats;
  bool census = doCensus;
  doCensus = false;
  {
    RemarkBuffer buffer(f.getContext());
    runOnFunction(scratch, dl);
  }
  doCensus = census;
  unsigned fired =
      (stats.fused - before.fused) + (stats.interchanged - before.interchanged);
  for (size_t i = before.unrollLog.size(); i < stats.unrollLog.size(); ++i) {
    const Stats::Unroll &u = stats.unrollLog[i];
    auto it = rolled.find(u.loc);
    if (it != rolled.end() && u.unrolled <= it->second &&
        u.unrolled <= u.rolled)
      ++fired;
  }
  stats = before;
  symbols.erase(scratch);
  return fired;
}

/// Inlines the calls of one outermost loop at a time, keeping the inlined
/// loop only when more loop-changing transforms fire with it (see
/// evaluate), then runs the transforms once on the result. A loop the
/// transforms gain nothing from keeps its calls. Returns false, having
/// changed nothing, when no outermost loop has a direct call.
bool LoopOptPass::inlineWhereTransformsFire(cir::FuncOp func,
                                            const mlir::DataLayout &dl,
                                            mlir::SymbolTable &symbols) {
  auto outermost = [](cir::FuncOp f) {
    llvm::SmallVector<mlir::Operation *> loops;
    f.walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
      if (mlir::isa<cir::LoopOpInterface>(op) &&
          !op->getParentOfType<cir::LoopOpInterface>())
        loops.push_back(op);
    });
    return loops;
  };
  llvm::SmallVector<unsigned> candidates;
  llvm::SmallVector<mlir::Operation *> loops = outermost(func);
  for (unsigned k = 0; k < loops.size(); ++k) {
    bool call = false;
    loops[k]->walk([&](cir::CallOp c) {
      if (c.getCallee())
        call = true;
    });
    if (call)
      candidates.push_back(k);
  }
  if (candidates.empty())
    return false;
  // The census describes the function as written.
  bool census = doCensus;
  if (census)
    this->census(func, dl);
  doCensus = false;
  llvm::DenseMap<mlir::Attribute, int64_t> rolled = rolledCosts(func, dl);
  unsigned start = evaluate(func, dl, symbols, rolled), best = start;
  unsigned tried = 0, kept = 0, calls = 0;
  for (unsigned k : candidates) {
    auto trial = mlir::cast<cir::FuncOp>(func->clone());
    symbols.insert(trial, std::next(mlir::Block::iterator(func)));
    llvm::SmallVector<mlir::Operation *> trialLoops = outermost(trial);
    unsigned n = k < trialLoops.size()
                     ? cir::inlineLoopCalls(trial, symbols, inlineThreshold,
                                            /*rounds=*/3, trialLoops[k])
                     : 0;
    // A callee with unmodeled control flow would bring it into the loop.
    if (n && cir::findUnmodeledControlFlowOrReturnsTwice(trial))
      n = 0;
    if (n) {
      ++tried;
      unsigned fired = evaluate(trial, dl, symbols, rolled);
      if (fired > best) {
        func.getBody().takeBody(trial.getBody());
        best = fired;
        ++kept;
        calls += n;
      }
    }
    symbols.erase(trial);
  }
  if (kept) {
    func->removeAttr("cir.modref");
    func->removeAttr("cir.f14_alt");
  }
  runOnFunction(func, dl);
  doCensus = census;
  std::string counts = std::to_string(best) + " loop transforms against " +
                       std::to_string(start);
  if (kept)
    remark(func, "inlined " + std::to_string(calls) + " calls in " +
                     std::to_string(kept) + " of " + std::to_string(tried) +
                     " loops: " + counts);
  else if (tried)
    missed(func, "kept the calls of " + std::to_string(tried) +
                     " loops: inlining fired no more loop transforms");
  return true;
}

} // namespace

std::unique_ptr<Pass> mlir::createLoopOptPass() {
  return std::make_unique<LoopOptPass>();
}

std::unique_ptr<Pass> mlir::createLoopOptPassFromCommandLine() {
  if (clLoopOpt.empty())
    return nullptr;
  auto pass = std::make_unique<LoopOptPass>();
  pass->setFromCommandLine();
  return pass;
}
