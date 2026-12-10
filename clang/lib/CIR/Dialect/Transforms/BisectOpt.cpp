//===- BisectOpt.cpp - Branch-free std::lower_bound and friends -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Opt-in module pass (`--cir-branchless-bisect`, off by default). It redirects
// calls to the standard library's `std::lower_bound`, `std::upper_bound` and
// `std::binary_search` on a contiguous range of an integer type, with the
// default comparison or `std::less`, to an internal function that searches
// with a select instead of a branch:
//
//   base = first; n = last - first;
//   while (n > 1) { half = n / 2; base = base[half] < v ? base + half : base;
//                   n -= half; }
//   result = base + (n != 0 && *base < v);
//
// Both searches return the partition point of a range that is partitioned by
// `e < v` (for `upper_bound`, by `!(v < e)`), which the standard requires of
// the caller, so they return the same iterator. The select carries
// `cir.unpredictable`, so the backend keeps it a conditional move. The loop
// takes ceil(log2 n) steps of a fixed length, independent of the data.
//
// Accepted: an implicit instantiation of the function template from a system
// header in namespace `std`; iterators that are a pointer, libstdc++'s
// `__gnu_cxx::__normal_iterator<T *, C>` or libc++'s `std::__wrap_iter<T *>`;
// a value of the same integer type as the elements (no `bool`, enums or
// `_BitInt`); no comparator, or `std::less<T>` or `std::less<void>`.
//
//===----------------------------------------------------------------------===//

#include "LibraryVetting.h"
#include "PassDetail.h"
#include "StdLibrary.h"
#include "StdQueries.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/Basic/SourceManager.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_BRANCHLESSBISECT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

enum class BisectKind { LowerBound, UpperBound, BinarySearch };

/// A comparator `operator()` the library calls, and how each argument is
/// passed: by address (a `const &` parameter) or by value.
struct CmpCall {
  cir::FuncOp fn;
  bool firstByRef = false;
  bool secondByRef = false;
};

struct BisectCallee {
  BisectKind kind;
  bool iterIsRecord;
  cir::PointerType elemPtrTy;
  cir::PointerType valPtrTy;
  // Built-in `<`: both sides convert to `cmpTy` first.
  cir::IntType cmpTy;
  // A comparator object: `comp(e, v)` and `comp(v, e)`, as needed, and the
  // alignment of its type, `alignas` included.
  CmpCall cmpEV, cmpVE;
  uint64_t cmpAlign = 1;
};

/// The element type `T` of a vetted iterator type: `T *`, libstdc++'s
/// `__gnu_cxx::__normal_iterator<T *, C>` or libc++'s `std::__wrap_iter<T *>`.
std::optional<clang::QualType> vettedIteratorElement(clang::QualType it,
                                                     bool &isRecord) {
  it = it.getCanonicalType();
  if (const auto *pt = it->getAs<clang::PointerType>()) {
    isRecord = false;
    return pt->getPointeeType();
  }
  const auto *rd = it->getAsCXXRecordDecl();
  if (!rd)
    return std::nullopt;
  if (!cir::stdlib::isPrimaryClassTemplateInstInNamespace(
          rd, {"__gnu_cxx"}, "__normal_iterator") &&
      !cir::stdlib::isPrimaryClassTemplateInstInNamespace(rd, {"std"},
                                                          "__wrap_iter"))
    return std::nullopt;
  const auto *spec = llvm::cast<clang::ClassTemplateSpecializationDecl>(rd);
  const clang::TemplateArgumentList &args = spec->getTemplateArgs();
  if (args.size() < 1 || args[0].getKind() != clang::TemplateArgument::Type)
    return std::nullopt;
  const auto *pt =
      args[0].getAsType().getCanonicalType()->getAs<clang::PointerType>();
  if (!pt)
    return std::nullopt;
  isRecord = true;
  return pt->getPointeeType();
}

/// True for the integer types of elements and values (not `bool`, enums or
/// `_BitInt`).
bool isVettedBisectIntType(clang::QualType t) {
  t = t.getCanonicalType();
  if (t->isEnumeralType() || t->isBitIntType() || t->isBooleanType())
    return false;
  return t->isIntegerType();
}

/// The common type of the usual arithmetic conversions of two vetted
/// integer types ([expr.arith.conv]).
clang::QualType commonIntegerType(clang::ASTContext &ctx, clang::QualType a,
                                  clang::QualType b) {
  auto promote = [&](clang::QualType t) {
    t = t.getCanonicalType().getUnqualifiedType();
    return ctx.isPromotableIntegerType(t) ? ctx.getPromotedIntegerType(t) : t;
  };
  a = promote(a);
  b = promote(b);
  if (ctx.hasSameType(a, b))
    return a;
  bool sa = a->isSignedIntegerType(), sb = b->isSignedIntegerType();
  if (sa == sb)
    return ctx.getIntegerTypeOrder(a, b) >= 0 ? a : b;
  clang::QualType u = sa ? b : a, s = sa ? a : b;
  if (ctx.getIntegerTypeOrder(u, s) >= 0)
    return u;
  if (ctx.getTypeSize(s) > ctx.getTypeSize(u))
    return s;
  return ctx.getCorrespondingUnsignedType(s);
}

/// The library's explicit specialization `std::less<void>` from a system
/// header, or `std::less<X>`; sets `lessArg` to `X` (null for `void`).
bool isStdLess(clang::QualType t, clang::QualType &lessArg) {
  const auto *rd = t.getCanonicalType()->getAsCXXRecordDecl();
  const auto *spec =
      llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !spec->getIdentifier() || spec->getName() != "less" ||
      !cir::stdlib::isInExactTopLevelNamespace(spec, {"std"}))
    return false;
  const clang::TemplateArgumentList &args = spec->getTemplateArgs();
  if (args.size() != 1 || args[0].getKind() != clang::TemplateArgument::Type)
    return false;
  clang::QualType arg = args[0].getAsType().getCanonicalType();
  if (arg.isVolatileQualified())
    return false;
  if (arg->isVoidType()) {
    const clang::SourceManager &sm = spec->getASTContext().getSourceManager();
    lessArg = clang::QualType();
    return spec->isExplicitSpecialization() &&
           sm.isInSystemHeader(spec->getLocation());
  }
  lessArg = arg.getUnqualifiedType();
  return cir::stdlib::isPrimaryClassTemplateInstantiation(spec);
}

/// True when the body of `fn` has no calls, floating compares, integer
/// division, assumptions, or volatile or atomic loads: the comparator is then
/// inlined into straight-line code whose compare the select can take, the
/// floating-point trade-off above does not arise, and calling it on another
/// element than the library does cannot trap or be observed.
bool isSimpleComparatorBody(cir::FuncOp fn) {
  bool ok = true;
  fn.getBody().walk([&](Operation *op) {
    if (isa<cir::CallOp, cir::TryOp, cir::AssumeOp, cir::AssumeAlignedOp,
            cir::AssumeSepStorageOp, cir::AssumeDereferenceableOp>(op))
      ok = false;
    if (auto cmp = dyn_cast<cir::CmpOp>(op))
      if (isa<cir::FPTypeInterface>(cmp.getLhs().getType()))
        ok = false;
    if (auto bin = dyn_cast<cir::BinOp>(op))
      if (bin.getKind() == cir::BinOpKind::Div ||
          bin.getKind() == cir::BinOpKind::Rem)
        ok = false;
    if (auto ld = dyn_cast<cir::LoadOp>(op))
      if (ld.getIsVolatile() || ld.getMemOrder())
        ok = false;
  });
  return ok;
}

/// True when every way to call an object of `cmpRD` is one of its own
/// `operator()` members: it has no conversion function (a lambda's implicit
/// one has the parameters of its `operator()`, so it is never chosen over
/// it), no using-declaration and no base class that declares an
/// `operator()`, a conversion function or a using-declaration.
bool hasOnlyOwnCallOperators(const clang::CXXRecordDecl *cmpRD) {
  auto callableAnotherWay = [](const clang::Decl *d) {
    if (llvm::isa<clang::UsingDecl, clang::UsingShadowDecl>(d))
      return true;
    if (const auto *ft = llvm::dyn_cast<clang::FunctionTemplateDecl>(d))
      d = ft->getTemplatedDecl();
    return llvm::isa<clang::CXXConversionDecl>(d);
  };
  for (const clang::Decl *d : cmpRD->decls())
    if (callableAnotherWay(d) && !(cmpRD->isLambda() && d->isImplicit()))
      return false;
  bool fromBase = false;
  cmpRD->forallBases([&](const clang::CXXRecordDecl *base) {
    for (const clang::Decl *d : base->decls()) {
      const clang::Decl *inner = d;
      if (const auto *ft = llvm::dyn_cast<clang::FunctionTemplateDecl>(d))
        inner = ft->getTemplatedDecl();
      const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(inner);
      if (callableAnotherWay(d) ||
          (md && md->getOverloadedOperator() == clang::OO_Call))
        fromBase = true;
    }
    return true;
  });
  return !fromBase;
}

/// The `operator()` functions of `cmpRD` that the library calls directly:
/// calls found in `callee` and in the library functions (from system
/// headers) it calls. Only these are candidates, so the pass never picks an
/// overload that C++ overload resolution did not. The pass runs before any
/// inliner, so these calls are still calls. Fails when the walk cannot see
/// everything the library calls: a call tree deeper than the walk goes, an
/// indirect call, or a call to a function whose body or declaration it
/// cannot read (a declaration only, or a function outside the system
/// headers other than an `operator()` of `cmpRD`).
std::optional<llvm::SmallPtrSet<Operation *, 4>>
libraryCalledOperators(cir::FuncOp callee, const clang::CXXRecordDecl *cmpRD,
                       mlir::SymbolTableCollection &symbols) {
  constexpr unsigned kMaxDepth = 8;
  bool unseen = false;
  llvm::SmallPtrSet<Operation *, 4> found;
  llvm::SmallPtrSet<Operation *, 16> seen;
  llvm::SmallVector<std::pair<cir::FuncOp, unsigned>> work{{callee, 0}};
  seen.insert(callee);
  while (!work.empty()) {
    auto [fn, depth] = work.pop_back_val();
    fn.getBody().walk([&](cir::CallOp call) {
      if (call.isIndirect() || !call.getCalleeAttr()) {
        unseen = true;
        return;
      }
      auto target = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
          call, call.getCalleeAttr());
      const clang::FunctionDecl *fd =
          target ? cir::stdlib::getFunctionDecl(target) : nullptr;
      if (!fd) {
        unseen = true;
        return;
      }
      if (const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd))
        if (md->getOverloadedOperator() == clang::OO_Call &&
            md->getParent()->getCanonicalDecl() == cmpRD->getCanonicalDecl()) {
          found.insert(target);
          return;
        }
      const clang::SourceManager &sm = fd->getASTContext().getSourceManager();
      if (target.isDeclaration() || !sm.isInSystemHeader(fd->getLocation())) {
        unseen = true;
        return;
      }
      if (!seen.insert(target).second)
        return;
      if (depth + 1 > kMaxDepth)
        unseen = true;
      else
        work.push_back({target, depth + 1});
    });
  }
  if (unseen)
    return std::nullopt;
  return found;
}

/// How the comparator call operator `op`, the one function the library
/// calls, takes (`a`, `b`): its ClangIR signature must be
/// `(Cmp *, A, B) -> bool`, each argument passed by address or by value. It
/// must be defined, non-static, write-free and simple.
std::optional<CmpCall> comparatorCallAs(Operation *op,
                                        const clang::CXXRecordDecl *cmpRD,
                                        cir::PointerType aPtr,
                                        cir::PointerType bPtr,
                                        mlir::SymbolTableCollection &symbols,
                                        cir::stdlib::WriteFreeCache &cache) {
  auto fn = cast<cir::FuncOp>(op);
  if (fn.isDeclaration())
    return std::nullopt;
  const auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      cir::stdlib::getFunctionDecl(fn));
  if (!md || md->isStatic() || md->isExplicitObjectMemberFunction() ||
      md->getOverloadedOperator() != clang::OO_Call ||
      md->getParent()->getCanonicalDecl() != cmpRD->getCanonicalDecl())
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 3 || fty.isVarArg() ||
      !isa<cir::BoolType>(fty.getReturnType()))
    return std::nullopt;
  auto thisTy = dyn_cast<cir::PointerType>(fty.getInput(0));
  if (!thisTy || !isa<cir::RecordType>(thisTy.getPointee()))
    return std::nullopt;
  auto passes = [](Type param, cir::PointerType ptr, bool &byRef) {
    if (param == ptr) {
      byRef = true;
      return true;
    }
    byRef = false;
    return param == ptr.getPointee();
  };
  CmpCall cc;
  cc.fn = fn;
  if (!passes(fty.getInput(1), aPtr, cc.firstByRef) ||
      !passes(fty.getInput(2), bPtr, cc.secondByRef))
    return std::nullopt;
  if (!isSimpleComparatorBody(fn) ||
      !cir::stdlib::isWriteFreeFunction(fn, symbols, cache))
    return std::nullopt;
  return cc;
}

std::optional<BisectCallee>
vetBisectCallee(cir::FuncOp callee, mlir::SymbolTableCollection &symbols,
                cir::stdlib::WriteFreeCache &cache) {
  if (!callee || callee.isDeclaration())
    return std::nullopt;
  const clang::FunctionDecl *fd = cir::stdlib::getFunctionDecl(callee);
  if (!fd || llvm::isa<clang::CXXMethodDecl>(fd) || !fd->getIdentifier())
    return std::nullopt;
  BisectKind kind;
  llvm::StringRef name = fd->getName();
  if (name == "lower_bound")
    kind = BisectKind::LowerBound;
  else if (name == "upper_bound")
    kind = BisectKind::UpperBound;
  else if (name == "binary_search")
    kind = BisectKind::BinarySearch;
  else
    return std::nullopt;
  if (fd->getTemplateSpecializationKind() != clang::TSK_ImplicitInstantiation)
    return std::nullopt;
  const clang::FunctionTemplateDecl *ftd = fd->getPrimaryTemplate();
  if (!ftd || !cir::stdlib::isInExactTopLevelNamespace(ftd, {"std"}))
    return std::nullopt;
  clang::ASTContext &actx = fd->getASTContext();
  if (!actx.getSourceManager().isInSystemHeader(ftd->getLocation()))
    return std::nullopt;

  unsigned numParams = fd->getNumParams();
  if (numParams != 3 && numParams != 4)
    return std::nullopt;
  clang::QualType it0 = fd->getParamDecl(0)->getType().getCanonicalType();
  clang::QualType it1 = fd->getParamDecl(1)->getType().getCanonicalType();
  if (it0 != it1)
    return std::nullopt;
  clang::QualType valRef = fd->getParamDecl(2)->getType().getCanonicalType();
  if (!valRef->isLValueReferenceType())
    return std::nullopt;
  clang::QualType val = valRef->getPointeeType();
  if (!val.isConstQualified() || val.isVolatileQualified())
    return std::nullopt;
  val = val.getUnqualifiedType();

  bool isRecord = false;
  std::optional<clang::QualType> elem = vettedIteratorElement(it0, isRecord);
  if (!elem || elem->isVolatileQualified())
    return std::nullopt;
  clang::QualType elemU = elem->getUnqualifiedType().getCanonicalType();

  // The ClangIR signature must match: (It, It, T *[, Compare]) -> It or bool.
  cir::FuncType fty = callee.getFunctionType();
  if (fty.getNumInputs() != numParams || fty.isVarArg())
    return std::nullopt;
  Type itTy = fty.getInput(0);
  if (fty.getInput(1) != itTy)
    return std::nullopt;
  cir::PointerType elemPtrTy;
  if (isRecord) {
    auto rec = dyn_cast<cir::RecordType>(itTy);
    if (!rec || rec.getMembers().size() != 1)
      return std::nullopt;
    elemPtrTy = dyn_cast<cir::PointerType>(rec.getMembers()[0]);
  } else {
    elemPtrTy = dyn_cast<cir::PointerType>(itTy);
  }
  auto valPtrTy = dyn_cast<cir::PointerType>(fty.getInput(2));
  if (!elemPtrTy || !valPtrTy)
    return std::nullopt;
  Type retTy = fty.getReturnType();
  if (kind == BisectKind::BinarySearch ? !isa<cir::BoolType>(retTy)
                                       : retTy != itTy)
    return std::nullopt;

  // Integer elements and values only. With a floating or record element the
  // classic code keeps a branch, which wins when the queries are
  // predictable (for example, in increasing order).
  if (!isVettedBisectIntType(elemU) || !isVettedBisectIntType(val) ||
      !isa<cir::IntType>(elemPtrTy.getPointee()) ||
      !isa<cir::IntType>(valPtrTy.getPointee()))
    return std::nullopt;

  BisectCallee bc{kind, isRecord, elemPtrTy, valPtrTy, {}, {}, {}};
  clang::QualType lessArg;
  bool builtinLess =
      numParams == 3 || isStdLess(fd->getParamDecl(3)->getType(), lessArg);
  if (builtinLess) {
    // `std::less<X>` converts both sides to `X`; otherwise the usual
    // arithmetic conversions pick the type of `e < v`.
    clang::QualType cmp;
    if (!lessArg.isNull()) {
      if (!isVettedBisectIntType(lessArg))
        return std::nullopt;
      cmp = lessArg;
    } else {
      cmp = commonIntegerType(actx, elemU, val);
    }
    bc.cmpTy = cir::IntType::get(callee.getContext(), actx.getTypeSize(cmp),
                                 cmp->isSignedIntegerType());
    return bc;
  }

  // A comparator object, copied as the library copies it.
  const auto *cmpRD =
      fd->getParamDecl(3)->getType().getCanonicalType()->getAsCXXRecordDecl();
  if (!cmpRD || !cmpRD->hasDefinition() || !cmpRD->isTriviallyCopyable() ||
      !isa<cir::RecordType>(fty.getInput(3)))
    return std::nullopt;
  bc.cmpAlign =
      actx.getTypeAlignInChars(fd->getParamDecl(3)->getType()).getQuantity();
  bool needEV = kind != BisectKind::UpperBound;
  bool needVE = kind != BisectKind::LowerBound;
  // Every comparator call the library makes must be a direct call to one
  // and the same operator() F, which then fits every form the select form
  // needs. A class with a conversion function or an operator() from a base
  // or a using-declaration could also be called another way.
  if (!hasOnlyOwnCallOperators(cmpRD))
    return std::nullopt;
  std::optional<llvm::SmallPtrSet<Operation *, 4>> called =
      libraryCalledOperators(callee, cmpRD, symbols);
  if (!called || called->size() != 1)
    return std::nullopt;
  if (needEV) {
    auto cc = comparatorCallAs(*called->begin(), cmpRD, elemPtrTy, valPtrTy,
                               symbols, cache);
    if (!cc)
      return std::nullopt;
    bc.cmpEV = *cc;
  }
  if (needVE) {
    auto cc = comparatorCallAs(*called->begin(), cmpRD, valPtrTy, elemPtrTy,
                               symbols, cache);
    if (!cc)
      return std::nullopt;
    bc.cmpVE = *cc;
  }
  return bc;
}

/// Builds the body of `fn`, whose signature is that of the vetted callee.
void buildBranchlessBody(cir::FuncOp fn, const BisectCallee &bc,
                         unsigned ptrDiffBits,
                         const mlir::DataLayout &dataLayout) {
  MLIRContext *ctx = fn.getContext();
  Location loc = fn.getLoc();
  Block *entry = fn.addEntryBlock();
  cir::CIRBaseBuilderTy b(*ctx);
  b.setInsertionPointToStart(entry);

  Value first = entry->getArgument(0);
  Value last = entry->getArgument(1);
  Value valPtr = entry->getArgument(2);
  auto unwrap = [&](Value it) -> Value {
    if (!bc.iterIsRecord)
      return it;
    return cir::ExtractMemberOp::create(b, loc, it, 0);
  };
  Value p0 = unwrap(first);
  Value p1 = unwrap(last);

  auto diffTy = cir::IntType::get(ctx, ptrDiffBits, /*isSigned=*/true);
  Value n = cir::PtrDiffOp::create(b, loc, diffTy, p1, p0);
  Value zero = b.getSignedInt(loc, 0, ptrDiffBits);
  Value one = b.getSignedInt(loc, 1, ptrDiffBits);

  Value cmpSlot;
  Value vConv, vLoaded;
  if (bc.cmpTy) {
    vConv = b.createCast(loc, cir::CastKind::integral,
                         b.createLoad(loc, valPtr), bc.cmpTy);
  } else {
    Value cmpObj = entry->getArgument(3);
    cmpSlot = b.createAlloca(
        loc, cir::PointerType::get(cmpObj.getType()), cmpObj.getType(),
        "__bisect_comp",
        b.getAlignmentAttr(std::max<uint64_t>(
            bc.cmpAlign, dataLayout.getTypeABIAlignment(cmpObj.getType()))));
    b.createStore(loc, cmpObj, cmpSlot);
    vLoaded = b.createLoad(loc, valPtr);
  }

  // `comp(*ep, v)` and `comp(v, *ep)` for an element address `ep`.
  auto callCmp = [&](Location l, const CmpCall &cc, Value a, Value aVal,
                     Value bPtr, Value bVal) -> Value {
    SmallVector<Value, 3> args{cmpSlot, cc.firstByRef ? a : aVal,
                               cc.secondByRef ? bPtr : bVal};
    return b.createCallOp(l, cc.fn, args).getResult();
  };
  auto lessEV = [&](Location l, Value ep) -> Value {
    if (bc.cmpTy) {
      Value e = b.createCast(l, cir::CastKind::integral, b.createLoad(l, ep),
                             bc.cmpTy);
      return b.createCompare(l, cir::CmpOpKind::lt, e, vConv);
    }
    Value eVal = bc.cmpEV.firstByRef ? Value() : b.createLoad(l, ep);
    return callCmp(l, bc.cmpEV, ep, eVal, valPtr, vLoaded);
  };
  auto lessVE = [&](Location l, Value ep) -> Value {
    if (bc.cmpTy) {
      Value e = b.createCast(l, cir::CastKind::integral, b.createLoad(l, ep),
                             bc.cmpTy);
      return b.createCompare(l, cir::CmpOpKind::lt, vConv, e);
    }
    Value eVal = bc.cmpVE.secondByRef ? Value() : b.createLoad(l, ep);
    return callCmp(l, bc.cmpVE, valPtr, vLoaded, ep, eVal);
  };
  // True when the element at `ep` is on the left part of the partition:
  // `comp(e, v)` for lower_bound and binary_search, `!comp(v, e)` for
  // upper_bound.
  auto goesRight = [&](Location l, Value ep) -> Value {
    if (bc.kind == BisectKind::UpperBound)
      return b.createNot(lessVE(l, ep));
    return lessEV(l, ep);
  };

  auto ptrTy = bc.elemPtrTy;
  Value baseSlot = b.createAlloca(loc, cir::PointerType::get(ptrTy), ptrTy,
                                  "__bisect_base", b.getAlignmentAttr(8));
  Value lenSlot = b.createAlloca(loc, cir::PointerType::get(diffTy), diffTy,
                                 "__bisect_len", b.getAlignmentAttr(8));
  b.createStore(loc, p0, baseSlot);
  b.createStore(loc, n, lenSlot);
  b.createWhile(
      loc,
      [&](OpBuilder &, Location l) {
        Value len = b.createLoad(l, lenSlot);
        b.createCondition(b.createCompare(l, cir::CmpOpKind::gt, len, one));
      },
      [&](OpBuilder &, Location l) {
        Value len = b.createLoad(l, lenSlot);
        Value base = b.createLoad(l, baseSlot);
        Value half = b.createShiftRight(l, len, 1);
        Value mid = b.createPtrStride(l, base, half);
        Value sel = b.createSelect(l, goesRight(l, mid), mid, base);
        sel.getDefiningOp()->setAttr("cir.unpredictable", b.getUnitAttr());
        b.createStore(l, sel, baseSlot);
        b.createStore(l, b.createSub(l, len, half), lenSlot);
        b.createYield(l);
      });

  // After the loop `len` is 0 (empty range) or 1: one more step over the
  // last candidate, which exists only when the range is not empty.
  Value base = b.createLoad(loc, baseSlot);
  Value nonEmpty = b.createCompare(loc, cir::CmpOpKind::ne, n, zero);
  auto boolTy = cir::BoolType::get(ctx);
  auto step = cir::TernaryOp::create(
      b, loc, nonEmpty,
      [&](OpBuilder &, Location l) { b.createYield(l, goesRight(l, base)); },
      [&](OpBuilder &, Location l) {
        b.createYield(l, ValueRange{b.getBool(false, l)});
      });
  (void)boolTy;
  Value result = b.createPtrStride(
      loc, base,
      b.createCast(loc, cir::CastKind::bool_to_int, step.getResult(), diffTy));

  Value ret;
  if (bc.kind == BisectKind::BinarySearch) {
    // Found when `result != last && !comp(v, *result)`.
    Value inRange = b.createCompare(loc, cir::CmpOpKind::ne, result, p1);
    auto found = cir::TernaryOp::create(
        b, loc, inRange,
        [&](OpBuilder &, Location l) {
          b.createYield(l, b.createNot(lessVE(l, result)));
        },
        [&](OpBuilder &, Location l) {
          b.createYield(l, ValueRange{b.getBool(false, l)});
        });
    ret = found.getResult();
  } else if (bc.iterIsRecord) {
    ret = cir::InsertMemberOp::create(b, loc, first, 0, result);
  } else {
    ret = result;
  }
  cir::ReturnOp::create(b, loc, ValueRange{ret});
}

struct BranchlessBisectPass
    : public impl::BranchlessBisectBase<BranchlessBisectPass> {
  BranchlessBisectPass() = default;

  void runOnOperation() override {
    ModuleOp mod = getOperation();
    SymbolTable symbols(mod);
    // `ptrdiff_t` is a signed integer as wide as a pointer.
    mlir::DataLayout dataLayout(mod);
    unsigned ptrBits = dataLayout.getTypeSizeInBits(
        cir::PointerType::get(cir::VoidType::get(mod.getContext())));
    if (ptrBits != 32 && ptrBits != 64)
      return;

    mlir::SymbolTableCollection symbolCollection;
    cir::stdlib::WriteFreeCache writeFreeCache;
    SmallVector<cir::CallOp> calls;
    mod.walk([&](cir::CallOp call) {
      if (!call.isIndirect() && call.getCalleeAttr())
        calls.push_back(call);
    });
    // Vet every callee before rewriting any call: vetting walks the
    // library's own calls (binary_search calls lower_bound), and a call
    // already pointed at a clone would hide the operator() it reaches.
    llvm::DenseMap<Operation *, BisectCallee> vetted;
    llvm::DenseSet<Operation *> rejected;
    auto calleeOf = [&](cir::CallOp call) {
      return symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    };
    for (cir::CallOp call : calls) {
      cir::FuncOp callee = calleeOf(call);
      if (!callee || rejected.contains(callee) || vetted.count(callee))
        continue;
      std::optional<BisectCallee> bc =
          vetBisectCallee(callee, symbolCollection, writeFreeCache);
      if (bc)
        vetted.try_emplace(callee, *bc);
      else
        rejected.insert(callee);
    }
    llvm::DenseMap<Operation *, cir::FuncOp> replacement;
    for (cir::CallOp call : calls) {
      cir::FuncOp callee = calleeOf(call);
      if (!callee)
        continue;
      auto it = vetted.find(callee);
      if (it == vetted.end())
        continue;
      const BisectCallee &bc = it->second;
      cir::FuncOp repl = replacement.lookup(callee);
      if (!repl) {
        OpBuilder mb(mod.getContext());
        mb.setInsertionPointAfter(callee);
        repl = cast<cir::FuncOp>(mb.clone(*callee.getOperation()));
        // The body may have several blocks whose later blocks use values
        // of earlier ones: drop every use before erasing the blocks.
        repl.getBody().dropAllReferences();
        repl.getBody().getBlocks().clear();
        repl.setSymName(("__cir_bisect_" + callee.getSymName()).str());
        repl.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
        repl.setComdat(false);
        repl.setDsoLocal(true);
        repl->removeAttr("cir.ast");
        symbols.insert(repl);
        buildBranchlessBody(repl, bc, ptrBits, dataLayout);
        replacement[callee] = repl;
      }
      call.setCalleeAttr(FlatSymbolRefAttr::get(repl.getSymNameAttr()));
      ++numCallsRewritten;
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createBranchlessBisectPass() {
  return std::make_unique<BranchlessBisectPass>();
}
