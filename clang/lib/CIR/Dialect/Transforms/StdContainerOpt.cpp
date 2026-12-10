//===- StdContainerOpt.cpp - std::string and std::vector optimizations ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Runs the container state analysis (ContainerStateAnalysis.h) on every
// function, and rewrites the calls the facts make redundant:
//
//   - size()/length()/empty() of an exactly known size fold to constants;
//   - operator== with both contents known folds to a constant;
//   strings proven short
//     - the destructor call is deleted when the destructor body, with
//       libc++'s __is_long() folded to false, has no effect left; otherwise
//       it calls that specialization;
//     - copy construction, data(), c_str(), operator[] and the other const
//       members call clones in which __is_long() on the short object is
//       false (the inline buffer is accessed directly, the copy is a fixed
//       copy of the representation);
//   vectors (and strings, for reserve)
//     - reserve(n) is deleted when the capacity is already known to be >= n;
//     - reserve(n) is deleted when nothing observes the capacity before the
//       object is destroyed, move-assigned, or re-reserved at least as large,
//       and the vector is empty or its elements are trivially copyable;
//     - push_back/emplace_back call a clone without the growth path when the
//       capacity is known to exceed the size;
//     - in a loop that appends once per iteration, push_back calls that clone
//       when the capacity on entry covers the loop's trip count;
//   a function defined in the module that receives a string known to be
//   short or to hold a literal is replaced by a clone under those facts when
//   the call is its only use;
//   every verified observer call (its body checked write-free) is marked
//   side_effect(pure).
//
// cir-std-raise stamps the layer before this pass and cir-std-strip removes
// the stamps before CXXABI lowering, so the output is byte-identical where
// nothing fired.
//
//===----------------------------------------------------------------------===//

#include "ContainerStateAnalysis.h"
#include "LoopAnalysis.h"
#include "PassDetail.h"
#include "StdLibraryModel.h"
#include "StdQueries.h"
#include "StdSpecialize.h"

#include "mlir/IR/Builders.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"

#define DEBUG_TYPE "cir-std-containers"

using namespace mlir;
using namespace cir;
using namespace cir::stdlib;

namespace mlir {
#define GEN_PASS_DEF_STDCONTAINEROPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

// clang-format off
ALWAYS_ENABLED_STATISTIC(NumRaisedString,    "classified std::string calls");
ALWAYS_ENABLED_STATISTIC(NumRaisedVector,    "classified std::vector calls");
ALWAYS_ENABLED_STATISTIC(NumTrackedString,   "tracked std::string objects");
ALWAYS_ENABLED_STATISTIC(NumTrackedVector,   "tracked std::vector objects");
ALWAYS_ENABLED_STATISTIC(NumFactSites,       "classified calls on tracked objects");
ALWAYS_ENABLED_STATISTIC(NumFactExactSize,   "facts: exact size");
ALWAYS_ENABLED_STATISTIC(NumFactBoundedSize, "facts: bounded size (not exact)");
ALWAYS_ENABLED_STATISTIC(NumFactShort,       "facts: string short");
ALWAYS_ENABLED_STATISTIC(NumFactLong,        "facts: string long");
ALWAYS_ENABLED_STATISTIC(NumFactContents,    "facts: string contents known");
ALWAYS_ENABLED_STATISTIC(NumFactCapacity,    "facts: vector capacity bound");
ALWAYS_ENABLED_STATISTIC(NumFactNotEscaped,  "facts: object not escaped");
ALWAYS_ENABLED_STATISTIC(NumSizeFolded,      "string/vector size() or empty() folded");
ALWAYS_ENABLED_STATISTIC(NumCompareFolded,   "string operator== folded");
ALWAYS_ENABLED_STATISTIC(NumDtorElided,      "short string destructor calls deleted");
ALWAYS_ENABLED_STATISTIC(NumDtorSpecialized, "short string destructor calls specialized");
ALWAYS_ENABLED_STATISTIC(NumCopyShort,       "copies of short strings specialized");
ALWAYS_ENABLED_STATISTIC(NumInlineAccess,    "const members of short strings specialized");
ALWAYS_ENABLED_STATISTIC(NumReserveCovered,  "reserve calls covered by known capacity");
ALWAYS_ENABLED_STATISTIC(NumReserveDead,     "reserve calls whose capacity is never used");
ALWAYS_ENABLED_STATISTIC(NumClearEmpty,      "clear calls on already-empty containers");
ALWAYS_ENABLED_STATISTIC(NumShrinkNoop,      "shrink_to_fit calls on inline SSO strings");
ALWAYS_ENABLED_STATISTIC(NumPushNoGrow,      "push_back/emplace_back without growth path");
ALWAYS_ENABLED_STATISTIC(NumObserverPure,    "verified observer calls marked pure");
ALWAYS_ENABLED_STATISTIC(NumClones,          "specialized clones kept");
// clang-format on

static llvm::cl::opt<bool> clTrustConstRef(
    "cir-std-containers-trust-const-ref",
    llvm::cl::desc("Assume const-reference callees neither change nor keep "
                   "a std::string / std::vector argument"),
    llvm::cl::init(false), llvm::cl::Hidden);
static llvm::cl::opt<bool>
    clMarkPure("cir-std-containers-mark-observers-pure",
               llvm::cl::desc("Mark verified observer calls side_effect(pure)"),
               llvm::cl::init(true), llvm::cl::Hidden);
static llvm::cl::list<std::string> clRewrites(
    "cir-std-containers-rewrites",
    llvm::cl::desc("With -cir-std-containers, the rewrite kinds to apply: "
                   "pure, fold, short, reserve-covered, reserve-dead, "
                   "clear-empty, shrink-noop, push, push-loop, callee "
                   "(default: all)"),
    llvm::cl::CommaSeparated, llvm::cl::Hidden);

/// An integral cast from `src` to `dst` keeps every value: the same
/// signedness and no narrower, or unsigned to a wider signed type.
static bool keepsEveryValue(cir::IntType src, cir::IntType dst) {
  if (src.isSigned() == dst.isSigned())
    return dst.getWidth() >= src.getWidth();
  return src.isUnsigned() && dst.getWidth() > src.getWidth();
}

/// The integral cast `v` is defined by, with its source and destination
/// types; else null.
static cir::CastOp integralCast(mlir::Value v, cir::IntType &src,
                                cir::IntType &dst) {
  auto cast = v.getDefiningOp<cir::CastOp>();
  if (!cast || cast.getKind() != cir::CastKind::integral)
    return nullptr;
  src = mlir::dyn_cast<cir::IntType>(cast.getSrc().getType());
  dst = mlir::dyn_cast<cir::IntType>(cast.getType());
  return src && dst ? cast : nullptr;
}

/// The value stored once in the local slot that `v` reloads; else null.
static mlir::Value reloadedValue(mlir::Value v) {
  auto load = v.getDefiningOp<cir::LoadOp>();
  auto slot =
      load ? load.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
  return slot ? singleStoredValue(slot) : mlir::Value();
}

/// The value an integer stands for through integral casts that keep every
/// value and reloads of a local slot that is stored once. A cast that
/// narrows or changes the signedness gives another number for some inputs,
/// so it is not looked through.
static mlir::Value countRoot(mlir::Value v) {
  for (unsigned i = 0; i < 8 && v; ++i) {
    cir::IntType srcTy, dstTy;
    if (cir::CastOp cast = integralCast(v, srcTy, dstTy)) {
      if (!keepsEveryValue(srcTy, dstTy))
        return v;
      v = cast.getSrc();
      continue;
    }
    if (v.getDefiningOp<cir::CastOp>())
      return v;
    mlir::Value stored = reloadedValue(v);
    if (!stored)
      return v;
    v = stored;
  }
  return v;
}

/// The unsigned integer `v` is below 2^(W-1), W its width: it holds the
/// value of a narrower unsigned integer.
static bool belowHalfRange(mlir::Value v) {
  auto ty = mlir::dyn_cast<cir::IntType>(v.getType());
  if (!ty || !ty.isUnsigned())
    return false;
  for (unsigned i = 0; i < 8 && v; ++i) {
    cir::IntType srcTy, dstTy;
    if (cir::CastOp cast = integralCast(v, srcTy, dstTy)) {
      if (!keepsEveryValue(srcTy, dstTy))
        return false;
      if (srcTy.getWidth() < ty.getWidth())
        return true;
      v = cast.getSrc();
      continue;
    }
    v = reloadedValue(v);
  }
  return false;
}

/// Room for `bound` elements covers a loop that counts by one from 0 up to
/// `count`. Either both stand for the same value (countRoot), or `bound`
/// converts a signed value to an unsigned type at least as wide and `count`
/// is that signed value: the conversion keeps every value that is not
/// negative, and a loop up to a negative count runs no iteration. With
/// `inSum`, `bound` is the m of reserve(size() + m): size() is at most
/// max_size(), below 2^(W-1) for a W-bit size_t, so the add cannot wrap when
/// m is below 2^(W-1) too, as a signed value that is not negative always is.
static bool coversCount(mlir::Value bound, mlir::Value count, bool inSum) {
  mlir::Value b = countRoot(bound), c = countRoot(count);
  if (!b || !c)
    return false;
  if (b == c)
    return !inSum || belowHalfRange(bound);
  cir::IntType srcTy, dstTy;
  cir::CastOp cast = integralCast(b, srcTy, dstTy);
  auto countTy = mlir::dyn_cast<cir::IntType>(c.getType());
  return cast && srcTy.isSigned() && dstTy.isUnsigned() &&
         dstTy.getWidth() >= srcTy.getWidth() && countTy &&
         countTy.isSigned() && countRoot(cast.getSrc()) == c;
}

/// The local slot an address points into: through casts and member
/// projections of a local `cir.alloca`; else null.
static cir::AllocaOp localSlotOf(mlir::Value addr) {
  for (unsigned i = 0; i < 8 && addr; ++i) {
    addr = stripPointerCasts(addr);
    if (auto slot = addr.getDefiningOp<cir::AllocaOp>())
      return slot;
    auto member = addr.getDefiningOp<cir::GetMemberOp>();
    if (!member)
      return nullptr;
    addr = member.getAddr();
  }
  return nullptr;
}

/// Code that runs only while unwinding (a call's cleanup region, the unwind
/// region of a synthetic try) ends in cir.resume and never reaches the code
/// after it.
static bool onUnwindOnly(mlir::Operation *op) {
  for (mlir::Region *r = op->getParentRegion(); r;
       r = r->getParentOp()->getParentRegion()) {
    mlir::Operation *parent = r->getParentOp();
    if (auto call = mlir::dyn_cast<cir::CallOp>(parent))
      if (r == &call.getCleanup())
        return true;
    if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent))
      if (tryOp.getSynthetic() && r != &tryOp.getTryRegion())
        return true;
    if (mlir::isa<cir::FuncOp>(parent))
      return false;
  }
  return false;
}

/// True when `op` (not counting its nested operations) cannot write an object
/// that a parameter, `this` or a non-escaped local's address does not lead to
/// from this function: writes to local slots, library calls on tracked local
/// objects that have not escaped, library calls that do not change their
/// object, write-free calls, and code that runs only while unwinding.
static bool writesNoOutsideObject(mlir::Operation *op,
                                  ContainerStateAnalysis &analysis,
                                  mlir::SymbolTableCollection &symbols,
                                  WriteFreeCache &wfCache) {
  if (onUnwindOnly(op) || isAutoInitFill(op) ||
      mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::PrefetchOp,
                cir::AssumeOp, cir::ExpectOp>(op) ||
      isPureLLVMIntrinsic(op))
    return true;
  // After a synchronizing operation another thread may have written the
  // vector.
  if (synchronizes(op))
    return false;
  // A thread_local's initializer, run by its first access in a thread, may
  // write anything.
  if (auto g = mlir::dyn_cast<cir::GetGlobalOp>(op);
      g && mayRunThreadLocalInit(g))
    return false;
  if (auto store = mlir::dyn_cast<cir::StoreOp>(op))
    return bool(localSlotOf(store.getAddr()));
  if (auto copy = mlir::dyn_cast<cir::CopyOp>(op))
    return bool(localSlotOf(copy.getDst()));
  if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
    if (isIdentityCall(call, symbols))
      return true;
    auto it = analysis.getStdCalls().find(call);
    if (it != analysis.getStdCalls().end()) {
      const StdCallInfo &info = it->second;
      // An observer reads its object and runs nothing else. Other members
      // that leave their object alone may still allocate (substr) or run
      // program code (a map's comparator).
      StdMemberTraits tr = getTraits(info.family, info.member);
      if (tr.observer)
        return true;
      bool isMutatingIterOp = getKind(info.family) == StdKind::Iterator &&
                              (info.member == StdMember::IterInc ||
                               info.member == StdMember::IterDec ||
                               info.member == StdMember::IterAdvance ||
                               info.member == StdMember::IterRetreat);
      // Non-writing library calls that run no program code (e.g.
      // `std::string_view::find`/`compare`, `folly::StringPiece::find`/
      // `startsWith`, `libstdc++` `basic_string::find`/`compare`,
      // `folly::basic_fbstring` non-throwing search/compare, and
      // `folly::IOBuf` non-atomic header observers) cannot modify any outside
      // object even on untracked views or escaped containers.
      if (!isMutatingIterOp && !tr.mutatesHeader && !tr.constructs &&
          !tr.destroys && getModel(info.family)->runsNoProgramCode(info))
        return true;
      // Advancing or retreating an audited sequence iterator in a local stack
      // slot (e.g. `++it` in a range-for loop over `std::span`, `std::vector`,
      // `std::string_view`, or `folly::Range`) writes only that local slot and
      // runs no program code.
      if (isMutatingIterOp && localSlotOf(info.object) &&
          getModel(info.family)->runsNoProgramCode(info))
        return true;
      // A library call on a tracked local that has not escaped writes only
      // that local, if it runs no user code (element constructors,
      // destructors, assignments) and does not write its other operand
      // (the source of a move, the partner of a swap) unless that is such a
      // local too.
      bool otherSafe = !info.otherObject ||
                       (info.member != StdMember::CtorMove &&
                        info.member != StdMember::MoveAssign &&
                        info.member != StdMember::Swap) ||
                       (analysis.lookupTracked(info.otherObject) &&
                        !analysis.isEscapedBefore(call, info.otherObject));
      if (analysis.lookupTracked(info.object) &&
          !analysis.isEscapedBefore(call, info.object) && otherSafe &&
          getModel(info.family)->runsNoProgramCode(info))
        return true;
    }
    if (call.isIndirect())
      return false;
    auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
        call, call.getCalleeAttr());
    return isWriteFreeFunction(callee, symbols, wfCache);
  }
  if (op->getNumRegions())
    return true; // Its nested operations are checked one by one.
  if (mlir::isMemoryEffectFree(op) ||
      op->hasTrait<mlir::OpTrait::IsTerminator>())
    return true;
  if (auto mem = mlir::dyn_cast<mlir::MemoryEffectOpInterface>(op)) {
    llvm::SmallVector<mlir::MemoryEffects::EffectInstance> effects;
    mem.getEffects(effects);
    return llvm::all_of(effects, [](const auto &e) {
      return !mlir::isa<mlir::MemoryEffects::Write>(e.getEffect());
    });
  }
  return false;
}

static clang::QualType
templateTypeArg(const clang::ClassTemplateSpecializationDecl *spec,
                unsigned i) {
  const auto &args = spec->getTemplateArgs();
  if (i >= args.size() || args[i].getKind() != clang::TemplateArgument::Type)
    return {};
  return args[i].getAsType();
}

/// True when initializing a `rd` from one argument of its own type, with the
/// qualifiers and value category that `param` gives it, selects a trivial copy
/// or move constructor. A trivially copyable class can still have a constructor
/// template, such as a forwarding constructor, that wins over its copy
/// constructor for a non-const lvalue or for an rvalue when the class has no
/// move constructor, and an inherited constructor can be a candidate too:
/// either gives false. Without them, a copy or move constructor that binds the
/// argument directly beats every other constructor, which needs a conversion of
/// the argument, so it is the one selected when it exists.
static bool selectsTrivialCopyOrMove(const clang::CXXRecordDecl *rd,
                                     clang::QualType param,
                                     clang::ASTContext &ast) {
  if (!param->isReferenceType())
    return false;
  for (const clang::Decl *d : rd->decls()) {
    if (const auto *ft = llvm::dyn_cast<clang::FunctionTemplateDecl>(d))
      if (llvm::isa<clang::CXXConstructorDecl>(ft->getTemplatedDecl()))
        return false;
    if (llvm::isa<clang::ConstructorUsingShadowDecl>(d))
      return false;
  }
  const unsigned cv = clang::Qualifiers::Const | clang::Qualifiers::Volatile;
  bool argIsLValue = param->isLValueReferenceType();
  unsigned argCV =
      ast.getCanonicalType(param.getNonReferenceType()).getCVRQualifiers() & cv;
  bool bindsDirectly = false;
  bool nonTrivial = false;
  // A copy or move constructor whose parameter is an lvalue reference
  // (or an rvalue reference) to `rd` with qualifiers `pCV`. An lvalue binds
  // to an lvalue reference at least as qualified; an rvalue to an rvalue
  // reference at least as qualified, or to a reference to const that is not
  // volatile.
  auto consider = [&](bool pIsLValue, unsigned pCV, bool trivial, bool deleted,
                      bool constrained) {
    bool binds;
    if (argIsLValue)
      binds = pIsLValue && (pCV & argCV) == argCV;
    else if (!pIsLValue)
      binds = (pCV & argCV) == argCV;
    else
      binds = pCV == clang::Qualifiers::Const &&
              !(argCV & clang::Qualifiers::Volatile);
    if (!binds || deleted)
      return;
    if (!trivial)
      nonTrivial = true;
    else if (!constrained)
      bindsDirectly = true;
  };
  for (const clang::CXXConstructorDecl *ctor : rd->ctors()) {
    if (!ctor->isCopyOrMoveConstructor())
      continue;
    clang::QualType p = ctor->getParamDecl(0)->getType();
    consider(p->isLValueReferenceType(),
             ast.getCanonicalType(p.getNonReferenceType()).getCVRQualifiers() &
                 cv,
             ctor->isTrivial(), ctor->isDeleted(),
             bool(ctor->getTrailingRequiresClause()));
  }
  // Implicit copy and move constructors that are not declared yet.
  if (rd->needsImplicitCopyConstructor())
    consider(/*pIsLValue=*/true,
             rd->implicitCopyConstructorHasConstParam()
                 ? unsigned(clang::Qualifiers::Const)
                 : 0u,
             rd->hasTrivialCopyConstructor(),
             rd->needsOverloadResolutionForCopyConstructor() ||
                 rd->defaultedCopyConstructorIsDeleted(),
             /*constrained=*/false);
  if (rd->needsImplicitMoveConstructor())
    consider(/*pIsLValue=*/false, 0u, rd->hasTrivialMoveConstructor(),
             rd->needsOverloadResolutionForMoveConstructor() ||
                 rd->defaultedMoveConstructorIsDeleted(),
             /*constrained=*/false);
  return bindsDirectly && !nonTrivial;
}

/// Does reallocating a vector move its `elem`s as bytes? A reallocation
/// constructs each element from an rvalue, or from a const lvalue when the
/// move may throw, then destroys the old one. A trivially copyable class can
/// still have a constructor template that wins for an rvalue when it has no
/// move constructor.
static bool relocatesAsBytes(clang::QualType elem, clang::ASTContext &ast) {
  if (!elem.isTriviallyCopyableType(ast) || elem.isDestructedType())
    return false;
  const auto *rd = elem->getAsCXXRecordDecl();
  return !rd ||
         (selectsTrivialCopyOrMove(rd, ast.getRValueReferenceType(elem), ast) &&
          selectsTrivialCopyOrMove(
              rd, ast.getLValueReferenceType(elem.withConst()), ast));
}

static bool isInFollyNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline())
      return ns->getIdentifier() && ns->getName() == "folly" &&
             ns->getParent() && ns->getParent()->isTranslationUnit();
    dc = ns->getParent();
  }
  return false;
}

static bool hasAuditedModel(llvm::StringRef id) {
  for (const LibraryModel *m : getLibraryModels())
    if (m && m->id() == id && isAudited(*m))
      return true;
  return false;
}

static ElementCost combineElementCost(ElementCost a, ElementCost b) {
  if (a == ElementCost::UserCode || b == ElementCost::UserCode)
    return ElementCost::UserCode;
  if (a == ElementCost::Allocates || b == ElementCost::Allocates)
    return ElementCost::Allocates;
  return ElementCost::NoUserCode;
}

/// How constructing an element of type `elem` from an argument of declared
/// type `param` behaves.
static ElementCost classifyElementCtor(clang::QualType elem,
                                       clang::QualType param,
                                       clang::ASTContext &ast,
                                       unsigned depth = 0) {
  clang::QualType arg = param.getNonReferenceType();
  if (!ast.hasSameUnqualifiedType(arg, elem) || depth > 2 ||
      arg.isVolatileQualified())
    return ElementCost::UserCode;
  if (elem.isTriviallyCopyableType(ast)) {
    const auto *rd = elem->getAsCXXRecordDecl();
    return !rd || selectsTrivialCopyOrMove(rd, param, ast)
               ? ElementCost::NoUserCode
               : ElementCost::UserCode;
  }
  bool isMove = param->isRValueReferenceType() && !arg.isConstQualified();
  // Decompose primary standard/folly value wrappers (`std::pair`, `std::tuple`,
  // `std::optional`, `std::variant`, `std::array`, `std::expected`, and when
  // the folly model is audited, `folly::Optional` and `folly::Expected`)
  // component-wise, honoring `const` member qualifications (moving a `const`
  // member invokes its copy constructor).
  if (const auto *spec =
          llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
              elem->getAsCXXRecordDecl());
      spec && !spec->isExplicitSpecialization() &&
      spec->getSpecializedTemplateOrPartial()
          .is<clang::ClassTemplateDecl *>() &&
      spec->getIdentifier()) {
    auto childCost = [&](clang::QualType comp) -> ElementCost {
      if (comp.isNull() || comp->isReferenceType() || comp->isArrayType() ||
          comp.isVolatileQualified() || comp->isVoidType())
        return ElementCost::UserCode;
      bool compMove = isMove && !comp.isConstQualified();
      clang::QualType unqual = comp.getUnqualifiedType();
      clang::QualType compParam =
          compMove ? ast.getRValueReferenceType(unqual)
                   : ast.getLValueReferenceType(unqual.withConst());
      return classifyElementCtor(unqual, compParam, ast, depth + 1);
    };
    llvm::StringRef name = spec->getName();
    const auto &targs = spec->getTemplateArgs();
    if (spec->isInStdNamespace()) {
      if ((name == "pair" || name == "expected") && targs.size() == 2 &&
          targs[0].getKind() == clang::TemplateArgument::Type &&
          targs[1].getKind() == clang::TemplateArgument::Type)
        return combineElementCost(childCost(targs[0].getAsType()),
                                  childCost(targs[1].getAsType()));
      if (name == "optional" && targs.size() == 1 &&
          targs[0].getKind() == clang::TemplateArgument::Type)
        return childCost(targs[0].getAsType());
      if (name == "array" && targs.size() == 2 &&
          targs[0].getKind() == clang::TemplateArgument::Type &&
          targs[1].getKind() == clang::TemplateArgument::Integral)
        return childCost(targs[0].getAsType());
      if ((name == "tuple" || name == "variant") && targs.size() == 1 &&
          targs[0].getKind() == clang::TemplateArgument::Pack &&
          (name == "tuple" || targs[0].pack_size() >= 1) &&
          targs[0].pack_size() <= 8) {
        ElementCost total = ElementCost::NoUserCode;
        for (const clang::TemplateArgument &ta : targs[0].pack_elements()) {
          if (ta.getKind() != clang::TemplateArgument::Type)
            return ElementCost::UserCode;
          total = combineElementCost(total, childCost(ta.getAsType()));
          if (total == ElementCost::UserCode)
            return total;
        }
        return total;
      }
    } else if (isInFollyNamespace(spec->getDeclContext()) &&
               hasAuditedModel("folly")) {
      if (name == "Optional" && targs.size() == 1 &&
          targs[0].getKind() == clang::TemplateArgument::Type)
        return childCost(targs[0].getAsType());
      if (name == "Expected" && targs.size() == 2 &&
          targs[0].getKind() == clang::TemplateArgument::Type &&
          targs[1].getKind() == clang::TemplateArgument::Type)
        return combineElementCost(childCost(targs[0].getAsType()),
                                  childCost(targs[1].getAsType()));
    }
  }
  // A smart pointer or a container of a library: its model knows.
  auto nestedCopy = [&](clang::QualType t) {
    return classifyElementCtor(t, ast.getLValueReferenceType(t.withConst()),
                               ast, depth + 1);
  };
  return getElementCost(elem, isMove, nestedCopy)
      .value_or(ElementCost::UserCode);
}

/// True when the append `call` (push_back or emplace_back on a vector with one
/// argument of the element type) constructs its element without running code
/// that could reach the vector: a trivially copyable element that a trivial
/// copy or move constructor builds (a plain copy of bytes), a move of a
/// unique_ptr with the default deleter, a copy or move of a shared_ptr, or a
/// move of a libc++ string or vector. A copy of a string or vector calls
/// ::operator new, and counts only under the labeled assumption that no
/// replacement of it reaches a container.
/// True when `store` stores `call`'s return value into a local temporary
/// alloca whose only other uses are lifetime markers and dead loads (such as
/// `cir.try`'s `tmp.try.call.res` spill for `operator+=`).
static bool isUnusedCallResultStore(mlir::Operation *op, cir::CallOp call) {
  if (call->getNumResults() != 1)
    return false;
  auto store = mlir::dyn_cast<cir::StoreOp>(op);
  if (!store || store.getValue() != call->getResult(0))
    return false;
  cir::FuncOp fn = call->getParentOfType<cir::FuncOp>();
  auto slot = store.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot || slot->getParentOfType<cir::FuncOp>() != fn)
    return false;
  for (mlir::OpOperand &slotUse : slot.getResult().getUses()) {
    mlir::Operation *u = slotUse.getOwner();
    if (u == store.getOperation() ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    auto load = mlir::dyn_cast<cir::LoadOp>(u);
    if (!load || !load->use_empty())
      return false;
  }
  return true;
}

/// True when `call`'s return value (e.g. `basic_string&` from `operator+=`) is
/// never used, including when `cir.try` spills it to a temporary local alloca
/// whose only loads are unused.
static bool isCallResultUnused(cir::CallOp call) {
  if (call->use_empty())
    return true;
  if (call->getNumResults() != 1)
    return false;
  for (mlir::OpOperand &use : call->getResult(0).getUses())
    if (!isUnusedCallResultStore(use.getOwner(), call))
      return false;
  return true;
}

static bool canNoGrowAppend(StdFamily family) {
  if (getKind(family) == StdKind::Sequence)
    return true;
  if (getKind(family) == StdKind::String) {
    const LibraryModel *model = getModel(family);
    return model && model->tierRule(family) == TierRule::SizeThreshold;
  }
  return false;
}

static bool appendElementIsSafe(cir::CallOp call, const StdCallInfo &info) {
  if (info.member != StdMember::PushBack &&
      info.member != StdMember::EmplaceBack &&
      info.member != StdMember::AppendChar)
    return false;
  const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(info.callee));
  if (!md || md->getNumParams() != 1)
    return false;
  const auto *spec =
      llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(md->getParent());
  clang::QualType elem = spec ? templateTypeArg(spec, 0) : clang::QualType();
  if (elem.isNull())
    return false;
  switch (classifyElementCtor(elem, md->getParamDecl(0)->getType(),
                              md->getASTContext())) {
  case ElementCost::NoUserCode:
    return true;
  case ElementCost::Allocates:
    // Copies of library strings and vectors call ::operator new, which a
    // replacement may make run code that reaches the vector.
    return false;
  case ElementCost::UserCode:
    return false;
  }
  return false;
}

/// True when `a` and `b` address the same object: the same value through
/// reference and parameter slots, or the same member of the same object.
static bool samePointer(mlir::Value a, mlir::Value b, unsigned depth = 0) {
  if (!a || !b)
    return false;
  a = canonicalPointer(a);
  b = canonicalPointer(b);
  if (a == b)
    return true;
  auto ma = a.getDefiningOp<cir::GetMemberOp>();
  auto mb = b.getDefiningOp<cir::GetMemberOp>();
  return depth < 4 && ma && mb && ma.getIndex() == mb.getIndex() &&
         samePointer(ma.getAddr(), mb.getAddr(), depth + 1);
}

/// The operations that run after `from` and before `to`, when `to` comes
/// after `from` in straight-line order: in from's block after it, or nested
/// in an operation there. Between them `to` may sit only in scopes, cleanup
/// scope bodies, try bodies, switches and the arms of an if or ternary.
/// Returns false otherwise: a loop around `to` that does not also hold
/// `from` would run `to` again after the operations that follow it, and a
/// catch handler or cleanup runs after the region it guards, which may have
/// written anything before it threw or ended.
static bool opsBetween(mlir::Operation *from, mlir::Operation *to,
                       llvm::SmallVectorImpl<mlir::Operation *> &between) {
  mlir::Operation *top = from->getBlock()->findAncestorOpInBlock(*to);
  if (!top || top == from || !from->isBeforeInBlock(top))
    return false;
  for (mlir::Operation *cur = to; cur != top; cur = cur->getParentOp()) {
    mlir::Operation *parent = cur->getParentOp();
    mlir::Region *region = cur->getParentRegion();
    bool straight = false;
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(parent))
      straight = region == &scope.getScopeRegion();
    else if (auto cleanup = mlir::dyn_cast<cir::CleanupScopeOp>(parent))
      straight = region == &cleanup.getBody();
    else if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent))
      straight = region == &tryOp.getTryRegion();
    else
      straight =
          mlir::isa<cir::IfOp, cir::TernaryOp, cir::SwitchOp, cir::CaseOp>(
              parent);
    if (!straight)
      return false;
  }
  for (mlir::Operation *op = from->getNextNode(); op && op != top;
       op = op->getNextNode())
    between.push_back(op);
  for (mlir::Operation *cur = to; cur != top; cur = cur->getParentOp())
    for (mlir::Operation *op = &cur->getBlock()->front(); op != cur;
         op = op->getNextNode())
      between.push_back(op);
  return true;
}

/// True when no operation that runs after `from` and before `to` may write
/// an object outside this function's locals (see writesNoOutsideObject).
static bool noWriteBetween(mlir::Operation *from, mlir::Operation *to,
                           ContainerStateAnalysis &analysis,
                           mlir::SymbolTableCollection &symbols,
                           WriteFreeCache &wfCache) {
  llvm::SmallVector<mlir::Operation *> between;
  if (!opsBetween(from, to, between))
    return false;
  auto harmless = [&](mlir::Operation *op) {
    return writesNoOutsideObject(op, analysis, symbols, wfCache);
  };
  for (mlir::Operation *op : between) {
    bool ok = true;
    op->walk([&](mlir::Operation *inner) {
      if (!harmless(inner))
        ok = false;
    });
    if (!ok)
      return false;
  }
  return true;
}

/// True when `slot` is a local `cir.alloca` whose address never escapes this
/// function and every operation touching `slot` is either a direct load/store/
/// copy/lifetime op on `slot` or a classified observer/dtor call. Also permits
/// storing `&slot` into a read-only, single-store local reference slot (such as
/// a range-for's `__range1`): that pointer slot may have at most one store
/// (never a `cir.copy`), and values loaded from it may only feed read-only
/// operations (never `StoreOp` or `CopyOp`).
static bool isUnescapedLocalViewSlot(cir::AllocaOp slot,
                                     ContainerStateAnalysis &analysis) {
  if (!slot)
    return false;
  struct Item {
    mlir::Value v;
    bool fromPtrSlot;
  };
  llvm::SmallVector<Item, 8> worklist;
  llvm::SmallPtrSet<mlir::Value, 16> seenVals[2];
  llvm::SmallPtrSet<mlir::Operation *, 8> ptrSlots;
  auto push = [&](mlir::Value v, bool fromPtrSlot) {
    if (seenVals[fromPtrSlot ? 1 : 0].insert(v).second)
      worklist.push_back({v, fromPtrSlot});
  };
  auto isSingleStoreRefSlot = [&](cir::AllocaOp refSlot) {
    unsigned storeCount = 0;
    for (mlir::OpOperand &u : refSlot.getResult().getUses()) {
      mlir::Operation *op = u.getOwner();
      if (onUnwindOnly(op) || isAutoInitFill(op) ||
          mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder() ||
            u.getOperandNumber() != 1 || localSlotOf(st.getValue()) != slot)
          return false;
        if (++storeCount > 1)
          return false;
        continue;
      }
      // Reject any CopyOp, CastOp, CallOp, or other escape of `refSlot`.
      return false;
    }
    return storeCount == 1;
  };
  push(slot.getResult(), /*fromPtrSlot=*/false);
  while (!worklist.empty()) {
    auto [v, fromPtrSlot] = worklist.pop_back_val();
    bool isPtrSlotVal = ptrSlots.contains(v.getDefiningOp());
    for (mlir::OpOperand &use : v.getUses()) {
      mlir::Operation *user = use.getOwner();
      if (onUnwindOnly(user) || isAutoInitFill(user) ||
          mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return false;
        if (isPtrSlotVal)
          push(ld.getResult(), /*fromPtrSlot=*/true);
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        if (fromPtrSlot)
          return false;
        if (isPtrSlotVal) {
          if (use.getOperandNumber() == 1 && localSlotOf(st.getValue()) == slot)
            continue;
          return false;
        }
        // Storing into `slot` (or a member of `slot`) does not escape `&slot`.
        if (use.getOperandNumber() == 1)
          continue;
        // Storing `&slot` into a read-only, single-store local reference slot
        // (such as a range-for's `__range1`).
        if (use.getOperandNumber() == 0) {
          if (auto refSlot = st.getAddr().getDefiningOp<cir::AllocaOp>();
              refSlot && refSlot != slot && isSingleStoreRefSlot(refSlot)) {
            if (ptrSlots.insert(refSlot).second)
              push(refSlot.getResult(), /*fromPtrSlot=*/false);
            continue;
          }
        }
        return false;
      }
      if (auto cp = mlir::dyn_cast<cir::CopyOp>(user)) {
        if (cp.getIsVolatile() || isPtrSlotVal || fromPtrSlot)
          return false;
        continue;
      }
      if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
        if (isPtrSlotVal)
          return false;
        if (cast.getKind() == cir::CastKind::bitcast ||
            cast.getKind() == cir::CastKind::address_space) {
          push(cast.getResult(), fromPtrSlot);
          continue;
        }
        return false;
      }
      if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(user)) {
        if (isPtrSlotVal)
          return false;
        push(gm.getResult(), fromPtrSlot);
        continue;
      }
      if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(user)) {
        if (isPtrSlotVal)
          return false;
        push(bca.getResult(), fromPtrSlot);
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (isPtrSlotVal)
          return false;
        auto it = analysis.getStdCalls().find(call);
        if (it != analysis.getStdCalls().end() && use.getOperandNumber() == 0 &&
            (!it->second.otherObject || it->second.otherObject != v) &&
            (getTraits(it->second.family, it->second.member).observer ||
             it->second.member == StdMember::Dtor))
          continue;
        return false;
      }
      return false;
    }
  }
  return true;
}

/// True when no operation that runs after `from` and before `to` may change
/// `object` itself: every use of it in between is a classified library call
/// on it that does not change its header. noWriteBetween allows writes to a
/// tracked local that has not escaped; a trip count read from such a local
/// needs this too.
static bool objectUnchangedBetween(mlir::Operation *from, mlir::Operation *to,
                                   mlir::Value object,
                                   ContainerStateAnalysis &analysis,
                                   cir::AllocaOp unescapedViewSlot = nullptr) {
  llvm::SmallVector<mlir::Operation *> between;
  if (!opsBetween(from, to, between))
    return false;
  mlir::Value tracked = analysis.lookupTracked(analysis.canonical(object))
                            ? analysis.canonical(object)
                            : mlir::Value();
  auto isObject = [&](mlir::Value v) {
    return samePointer(v, object) ||
           (tracked && analysis.canonical(v) == tracked) ||
           (unescapedViewSlot && localSlotOf(v) == unescapedViewSlot);
  };
  for (mlir::Operation *op : between) {
    bool ok = true;
    op->walk([&](mlir::Operation *inner) {
      if (onUnwindOnly(inner) || !llvm::any_of(inner->getOperands(), isObject))
        return;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(inner)) {
        // Storing `&object` into a local reference slot (such as a range-for's
        // `__range1`) does not mutate `object` when `object` stays non-escaped.
        if ((unescapedViewSlot ||
             (tracked && !analysis.isEscapedBefore(to, tracked))) &&
            isObject(st.getValue()) && !isObject(st.getAddr()) &&
            localSlotOf(st.getAddr()))
          return;
      }
      if (unescapedViewSlot && mlir::isa<cir::LoadOp>(inner)) {
        auto ld = mlir::cast<cir::LoadOp>(inner);
        if (!ld.getIsVolatile() && !ld.getMemOrder())
          return;
      }
      auto it = analysis.getStdCalls().find(inner);
      if (it == analysis.getStdCalls().end() || !isObject(it->second.object) ||
          (it->second.otherObject && isObject(it->second.otherObject))) {
        ok = false;
        return;
      }
      const StdMemberTraits &t =
          getTraits(it->second.family, it->second.member);
      if (t.mutatesHeader || t.constructs || t.destroys ||
          it->second.member == StdMember::MutateOther)
        ok = false;
    });
    if (!ok)
      return false;
  }
  return true;
}

namespace {

struct Counts {
  llvm::StringMap<uint64_t> map;
  void add(llvm::StringRef key, uint64_t n = 1) { map[key] += n; }
};

struct StdContainerOptPass
    : public impl::StdContainerOptBase<StdContainerOptPass> {
  using StdContainerOptBase::StdContainerOptBase;
  void runOnOperation() override;

private:
  Counts counts;
  void count(llvm::StringRef key, llvm::TrackingStatistic &stat) {
    ++stat;
    counts.add(key);
  }
};

enum class Action {
  FoldSize,
  FoldEmpty,
  FoldCompare,
  FoldCompareInt,
  FoldSearchUInt,
  FoldCharRead,
  FoldDataCharReads,
  FoldStrongOrdering,
  ElideOrSpecializeDtor,
  SpecializeCopy,
  SpecializeAccess,
  DeleteReserveCovered,
  DeleteReserveDead,
  DeleteEmptyClear,
  DeleteNoopShrinkToFit,
  DeleteNoopResize,
  DeleteNoopAppend,
  DeleteNoopErase,
  NoGrowPush,
  MarkPure,
  SpecializeCallee,
};

struct Decision {
  Action action;
  cir::CallOp call;
  uint64_t value = 0;
  bool escaped = true;
  llvm::SmallVector<ParamFact, 2> facts;
  llvm::SmallVector<std::pair<cir::LoadOp, uint8_t>, 4> dataLoads;
  llvm::SmallVector<cir::PtrStrideOp, 4> dataStrides;
};

/// The name of the rewrite kind a decision belongs to, as
/// -cir-std-containers-rewrites spells it.
llvm::StringRef rewriteKind(const Decision &d) {
  switch (d.action) {
  case Action::MarkPure:
    return "pure";
  case Action::FoldSize:
  case Action::FoldEmpty:
  case Action::FoldCompare:
  case Action::FoldCompareInt:
  case Action::FoldSearchUInt:
  case Action::FoldCharRead:
  case Action::FoldDataCharReads:
  case Action::FoldStrongOrdering:
    return "fold";
  case Action::ElideOrSpecializeDtor:
  case Action::SpecializeCopy:
  case Action::SpecializeAccess:
    return "short";
  case Action::DeleteReserveCovered:
    return "reserve-covered";
  case Action::DeleteReserveDead:
    return "reserve-dead";
  case Action::DeleteEmptyClear:
    return "clear-empty";
  case Action::DeleteNoopShrinkToFit:
  case Action::DeleteNoopResize:
  case Action::DeleteNoopAppend:
  case Action::DeleteNoopErase:
    return "shrink-noop";
  case Action::NoGrowPush:
    // The loop rewrites set the value to 1.
    return d.value ? "push-loop" : "push";
  case Action::SpecializeCallee:
    return "callee";
  }
  llvm_unreachable("unknown action");
}

constexpr llvm::StringLiteral kRewriteKinds[] = {
    "pure",        "fold",        "short", "reserve-covered", "reserve-dead",
    "clear-empty", "shrink-noop", "push",  "push-loop",       "callee"};

struct ViewFacts {
  SizeInterval size;
  std::optional<std::string> contents;
};

static bool isCharViewRecordDecl(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !spec->getIdentifier())
    return false;
  if (spec->getName() == "basic_string_view") {
    const auto &ta = spec->getTemplateArgs();
    return ta.size() >= 1 && ta[0].getKind() == clang::TemplateArgument::Type &&
           ta[0].getAsType()->isCharType();
  }
  if (spec->getName() == "Range") {
    const auto &ta = spec->getTemplateArgs();
    if (ta.size() != 1 || ta[0].getKind() != clang::TemplateArgument::Type)
      return false;
    auto *pt =
        ta[0].getAsType().getCanonicalType()->getAs<clang::PointerType>();
    return pt && pt->getPointeeType().isConstQualified() &&
           pt->getPointeeType()->isCharType();
  }
  return false;
}

/// Resolve constant `(size, contents)` of a local `basic_string_view<char>` or
/// `folly::Range<const char *>` argument passed by value or `const &`, when the
static bool isNonInterposableConstantGlobal(cir::GlobalOp g) {
  if (!g || !g.getConstant() || g.getTlsModel() || !g.getCtorRegion().empty() ||
      !g.getDtorRegion().empty())
    return false;
  auto lnk = g.getLinkage();
  return lnk == cir::GlobalLinkageKind::InternalLinkage ||
         lnk == cir::GlobalLinkageKind::PrivateLinkage ||
         (g.getDsoLocal() &&
          (lnk == cir::GlobalLinkageKind::ExternalLinkage ||
           lnk == cir::GlobalLinkageKind::LinkOnceODRLinkage ||
           lnk == cir::GlobalLinkageKind::WeakODRLinkage));
}

struct GlobalCharSlice {
  mlir::FlatSymbolRefAttr symbol;
  std::string bytes;
  uint64_t offset = 0;
};

static std::optional<GlobalCharSlice>
extractGlobalCharBytes(cir::GlobalViewAttr gv, mlir::Operation *ctxOp,
                       mlir::SymbolTableCollection &symbols) {
  if (!gv || !ctxOp)
    return std::nullopt;
  uint64_t offset = 0;
  if (mlir::ArrayAttr indices = gv.getIndices()) {
    if (indices.size() > 1)
      return std::nullopt;
    if (indices.size() == 1) {
      auto ia = mlir::dyn_cast<mlir::IntegerAttr>(indices[0]);
      if (!ia || ia.getValue().isNegative() ||
          ia.getValue().getActiveBits() > 64)
        return std::nullopt;
      offset = ia.getValue().getZExtValue();
    }
  }
  auto target =
      symbols.lookupNearestSymbolFrom<cir::GlobalOp>(ctxOp, gv.getSymbol());
  if (!isNonInterposableConstantGlobal(target))
    return std::nullopt;
  auto arrTy = mlir::dyn_cast<cir::ArrayType>(target.getSymType());
  auto eltTy = arrTy ? mlir::dyn_cast<cir::IntType>(arrTy.getElementType())
                     : cir::IntType();
  if (!eltTy || eltTy.getWidth() != 8)
    return std::nullopt;
  mlir::Attribute init = target.getInitialValueAttr();
  if (!init)
    return std::nullopt;
  std::string bytes;
  if (auto ca = mlir::dyn_cast<cir::ConstArrayAttr>(init)) {
    if (auto sa = mlir::dyn_cast<mlir::StringAttr>(ca.getElts())) {
      bytes = sa.getValue().str();
    } else if (auto arr = mlir::dyn_cast<mlir::ArrayAttr>(ca.getElts())) {
      bytes.reserve(arr.size());
      for (mlir::Attribute elem : arr) {
        auto ie = mlir::dyn_cast<cir::IntAttr>(elem);
        if (!ie || ie.getBitWidth() != 8)
          return std::nullopt;
        bytes.push_back(static_cast<char>(ie.getValue().getZExtValue() & 0xff));
      }
    } else {
      return std::nullopt;
    }
  } else if (mlir::isa<cir::ZeroAttr>(init)) {
    if (arrTy.getSize() > (1u << 20))
      return std::nullopt;
    bytes.assign(arrTy.getSize(), '\0');
  } else {
    return std::nullopt;
  }
  if (bytes.size() != arrTy.getSize() || offset > bytes.size())
    return std::nullopt;
  return GlobalCharSlice{gv.getSymbol(), std::move(bytes), offset};
}

/// Resolve a non-interposable `constant` `cir.global` holding a
/// `std::basic_string_view<char, std::char_traits<char>>` or
/// `folly::Range<const char *>` (`#cir.zero` or `#cir.const_record<...>`).
static std::optional<ViewFacts>
resolveConstantGlobalStringView(cir::GetGlobalOp gg,
                                const clang::CXXRecordDecl *rd,
                                mlir::SymbolTableCollection &symbols) {
  if (!gg || !rd || !isCharViewRecordDecl(rd) || !rd->hasDefinition() ||
      rd->getNumBases() != 0)
    return std::nullopt;
  auto g = symbols.lookupNearestSymbolFrom<cir::GlobalOp>(gg, gg.getNameAttr());
  if (!isNonInterposableConstantGlobal(g) ||
      !mlir::isa<cir::RecordType>(g.getSymType()))
    return std::nullopt;
  mlir::Attribute init = g.getInitialValueAttr();
  if (!init)
    return std::nullopt;
  if (mlir::isa<cir::ZeroAttr>(init))
    return ViewFacts{SizeInterval::exact(0), std::string("")};
  auto cr = mlir::dyn_cast<cir::ConstRecordAttr>(init);
  if (!cr || cr.getMembers().size() != 2)
    return std::nullopt;
  llvm::SmallVector<const clang::FieldDecl *, 2> fields;
  for (const clang::FieldDecl *f : rd->fields())
    fields.push_back(f);
  if (fields.size() != 2)
    return std::nullopt;
  auto isCharPtrField = [](const clang::FieldDecl *f) {
    clang::QualType t = f->getType().getCanonicalType();
    return t->isPointerType() &&
           t->getPointeeType().getUnqualifiedType()->isCharType();
  };
  auto isUIntField = [](const clang::FieldDecl *f) {
    return f->getType().getCanonicalType()->isUnsignedIntegerType();
  };
  auto isNullPtrAttr = [](mlir::Attribute a) {
    auto cp = mlir::dyn_cast<cir::ConstPtrAttr>(a);
    return cp && cp.isNullValue();
  };
  mlir::Attribute m0 = cr.getMembers()[0];
  mlir::Attribute m1 = cr.getMembers()[1];
  bool isPtrLen = isCharPtrField(fields[0]) && isUIntField(fields[1]);
  bool isLenPtr = isUIntField(fields[0]) && isCharPtrField(fields[1]);
  bool isPtrPtr = isCharPtrField(fields[0]) && isCharPtrField(fields[1]);
  if (isPtrLen || isLenPtr) {
    auto lenAttr = mlir::dyn_cast<cir::IntAttr>(isPtrLen ? m1 : m0);
    mlir::Attribute ptrAttr = isPtrLen ? m0 : m1;
    if (!lenAttr || lenAttr.isSigned())
      return std::nullopt;
    uint64_t len = lenAttr.getUInt();
    if (len == 0) {
      if (isNullPtrAttr(ptrAttr) || mlir::isa<cir::GlobalViewAttr>(ptrAttr))
        return ViewFacts{SizeInterval::exact(0), std::string("")};
      return std::nullopt;
    }
    auto gv = mlir::dyn_cast<cir::GlobalViewAttr>(ptrAttr);
    auto slice = extractGlobalCharBytes(gv, gg, symbols);
    if (!slice || len > slice->bytes.size() - slice->offset)
      return std::nullopt;
    return ViewFacts{SizeInterval::exact(len),
                     slice->bytes.substr(slice->offset, len)};
  }
  if (isPtrPtr) {
    if (isNullPtrAttr(m0) && isNullPtrAttr(m1))
      return ViewFacts{SizeInterval::exact(0), std::string("")};
    auto gv0 = mlir::dyn_cast<cir::GlobalViewAttr>(m0);
    auto gv1 = mlir::dyn_cast<cir::GlobalViewAttr>(m1);
    auto s0 = extractGlobalCharBytes(gv0, gg, symbols);
    auto s1 = extractGlobalCharBytes(gv1, gg, symbols);
    if (!s0 || !s1 || s0->symbol != s1->symbol || s0->offset > s1->offset)
      return std::nullopt;
    uint64_t len = s1->offset - s0->offset;
    return ViewFacts{SizeInterval::exact(len),
                     s0->bytes.substr(s0->offset, len)};
  }
  return std::nullopt;
}

static std::optional<ViewFacts>
resolveLocalStringViewSlot(cir::AllocaOp slot, mlir::Operation *readOp,
                           mlir::SymbolTableCollection &symbols,
                           cir::CallOp allowedUser = cir::CallOp(),
                           const clang::CXXRecordDecl *expectedRD = nullptr,
                           unsigned depth = 0,
                           mlir::Operation *finalReadOp = nullptr,
                           bool allowMutableBackContents = true);

static bool isCharStringRecordDecl(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->getTemplateArgs().size() < 2 ||
      spec->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type)
    return false;
  return spec->getTemplateArgs()[0].getAsType()->isCharType();
}

static bool isScalarNonPtrReturnType(mlir::Type t) {
  return mlir::isa<cir::BoolType, cir::IntType>(t);
}

/// Resolves exact size (and, when `allowContents` holds and neither `strSlot`
/// nor any other borrow exposes a buffer pointer that could be written via
/// well-defined `const_cast<char *>` on a non-const `std::string`, exact
/// contents) of an audited, immutable, unescaped local
/// `std::basic_string<char>` / `folly::basic_fbstring<char>` `alloca` slot
/// that stays alive past `finalReadOp`.
static const clang::ClassTemplateSpecializationDecl *
getStdSpanSpec(const clang::CXXRecordDecl *rd);
static const clang::ClassTemplateSpecializationDecl *
getFollyRangeSpec(const clang::CXXRecordDecl *rd);

/// True when `op` lies strictly inside an unwinding-only cleanup region
/// (`cir.call ... cleanup { ... }` or `cir.cleanup.scope ... cleanup { ... }`),
/// which only executes on exception unwind and never resumes normal control
/// flow. Returns false for `cir.try` `catch` handlers, which can resume normal
/// execution after the `cir.try`.
static bool isInUnwindOnlyCleanupRegion(mlir::Operation *op) {
  for (mlir::Region *r = op->getParentRegion(); r;
       r = r->getParentOp()->getParentRegion()) {
    mlir::Operation *parent = r->getParentOp();
    if (auto call = mlir::dyn_cast<cir::CallOp>(parent))
      if (&call.getCleanup() == r)
        return true;
    if (auto cs = mlir::dyn_cast<cir::CleanupScopeOp>(parent))
      if (&cs.getCleanup() == r)
        return true;
    if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent))
      if (r != &tryOp.getTryRegion())
        return false;
  }
  return false;
}

static std::optional<ViewFacts>
resolveImmutableLocalStringSlot(cir::AllocaOp strSlot,
                                mlir::Operation *finalReadOp,
                                mlir::SymbolTableCollection &symbols,
                                cir::CallOp borrowCall, bool allowContents) {
  if (!strSlot || !finalReadOp)
    return std::nullopt;
  if (auto fn = strSlot->getParentOfType<cir::FuncOp>()) {
    bool hasLabelOrGoto = false;
    fn.walk([&](mlir::Operation *o) {
      if (mlir::isa<cir::LabelOp, cir::GotoOp>(o)) {
        hasLabelOrGoto = true;
        return mlir::WalkResult::interrupt();
      }
      return mlir::WalkResult::advance();
    });
    if (hasLabelOrGoto)
      return std::nullopt;
  }
  cir::CallOp strCtor;
  std::optional<StdCallInfo> strCtorInfo;
  llvm::SmallVector<mlir::Operation *, 4> strEndsAndDtors;
  bool contentsSafe = allowContents;
  for (mlir::Operation *u : cir::nonDebugUsers(strSlot.getResult())) {
    if (mlir::isa<cir::LifetimeStartOp>(u))
      continue;
    if (mlir::isa<cir::LifetimeEndOp>(u)) {
      strEndsAndDtors.push_back(u);
      continue;
    }
    auto call = mlir::dyn_cast<cir::CallOp>(u);
    if (!call)
      return std::nullopt;
    auto info = classifyStdCall(call, symbols);
    if (!info || !isAudited(info->family))
      return std::nullopt;
    if (getKind(info->family) == StdKind::String &&
        info->object == strSlot.getResult()) {
      if (info->member == StdMember::CtorDefault ||
          info->member == StdMember::CtorCStr ||
          info->member == StdMember::CtorCStrLen) {
        if (strCtor || !call.getCleanup().empty())
          return std::nullopt;
        strCtor = call;
        strCtorInfo = *info;
        continue;
      }
      if (info->member == StdMember::Dtor) {
        strEndsAndDtors.push_back(call);
        continue;
      }
      const StdMemberTraits &tr = getTraits(info->family, info->member);
      if (tr.mutatesHeader || tr.constructs || tr.destroys ||
          info->member == StdMember::MutateOther)
        return std::nullopt;
      if (const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(info->callee));
          md && !md->isStatic() && !md->isConst())
        return std::nullopt;
      // Only scalar non-pointer-exposing observers (and the single `borrowCall`
      // itself) preserve provable content immutability against well-defined
      // `const_cast<char *>(p)[i] = ...` writes through exposed buffer
      // pointers.
      if (call != borrowCall) {
        bool scalarObs =
            (info->member == StdMember::Size ||
             info->member == StdMember::Empty ||
             info->member == StdMember::Capacity ||
             info->member == StdMember::MaxSize ||
             info->member == StdMember::CompareCStr ||
             info->member == StdMember::CompareStr ||
             info->member == StdMember::CompareView ||
             info->member == StdMember::CompareSub ||
             info->member == StdMember::EqualStrCStr ||
             info->member == StdMember::EqualStrStr ||
             (info->member == StdMember::ObserveOther &&
              call->getNumResults() == 1 &&
              isScalarNonPtrReturnType(call->getResult(0).getType())));
        if (!scalarObs)
          contentsSafe = false;
      }
      continue;
    }
    // Allow non-mutating const-reference borrows (e.g. `folly::Range(const
    // std::string &)`, `operator==`, `compare`).
    if (info->object != strSlot.getResult()) {
      const clang::FunctionDecl *cfd = getFunctionDecl(info->callee);
      const auto *cmd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(cfd);
      unsigned argOff = (cmd && !cmd->isStatic()) ? 1u : 0u;
      bool isViewFromStrCtor = getKind(info->family) == StdKind::View &&
                               info->member == StdMember::CtorOther && cmd &&
                               llvm::isa<clang::CXXConstructorDecl>(cmd) &&
                               (isCharViewRecordDecl(cmd->getParent()) ||
                                getStdSpanSpec(cmd->getParent()) ||
                                getFollyRangeSpec(cmd->getParent())) &&
                               cmd->getNumParams() == 1;
      const StdMemberTraits &tr = getTraits(info->family, info->member);
      bool isConstObs = !tr.mutatesHeader && !tr.constructs && !tr.destroys &&
                        info->member != StdMember::MutateOther;
      if (cfd && (isConstObs || isViewFromStrCtor) &&
          call.getArgOperands().size() == cfd->getNumParams() + argOff) {
        bool allConstRef = true;
        for (unsigned i = 0; i < cfd->getNumParams(); ++i) {
          if (stripPointerCasts(call.getArgOperands()[i + argOff]) !=
              strSlot.getResult())
            continue;
          auto *rt = cfd->getParamDecl(i)
                         ->getType()
                         .getCanonicalType()
                         ->getAs<clang::ReferenceType>();
          bool okQual = rt && (rt->getPointeeType().isConstQualified() ||
                               (isViewFromStrCtor && call == borrowCall));
          if (!okQual || !isCharStringRecordDecl(
                             rt->getPointeeType()->getAsCXXRecordDecl())) {
            allConstRef = false;
            break;
          }
        }
        if (allConstRef) {
          if (call != borrowCall &&
              (isViewFromStrCtor || call->getNumResults() != 1 ||
               !isScalarNonPtrReturnType(call->getResult(0).getType())))
            contentsSafe = false;
          continue;
        }
      }
    }
    return std::nullopt;
  }
  if (!strCtor || !strCtorInfo)
    return std::nullopt;
  const auto *ctorMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(strCtorInfo->callee));
  if (!ctorMd || !isCharStringRecordDecl(ctorMd->getParent()))
    return std::nullopt;
  // Unwrap unconditional enclosing `cir.scope` and `cir.cleanup.scope` (body
  // region only) wrappers around `strCtor` (e.g. the temporary
  // `std::allocator<char>()` scope and cleanup emitted for `std::string s("…")`
  // under `-fexceptions`). Never unwrap `cir.try`, and require a single block
  // with no early-exit terminator so reaching `readInStrBlock` guarantees
  // `strCtor` completed normally without throwing.
  mlir::Operation *strCtorAnchor = strCtor.getOperation();
  while (mlir::Operation *parent = strCtorAnchor->getParentOp()) {
    mlir::Region *bodyReg = nullptr;
    if (auto sc = mlir::dyn_cast<cir::ScopeOp>(parent)) {
      bodyReg = &sc.getScopeRegion();
    } else if (auto cs = mlir::dyn_cast<cir::CleanupScopeOp>(parent)) {
      if (strCtorAnchor->getParentRegion() != &cs.getBody())
        break;
      bodyReg = &cs.getBody();
    } else {
      break;
    }
    if (!bodyReg->hasOneBlock())
      break;
    bool hasEarlyExit = false;
    bodyReg->walk([&](mlir::Operation *o) {
      if (mlir::isa<cir::ReturnOp, cir::BreakOp, cir::ContinueOp, cir::ThrowOp>(
              o)) {
        hasEarlyExit = true;
        return mlir::WalkResult::interrupt();
      }
      return mlir::WalkResult::advance();
    });
    if (hasEarlyExit)
      break;
    strCtorAnchor = parent;
  }
  mlir::Block *strBlock = strCtorAnchor->getBlock();
  mlir::Operation *readInStrBlock =
      strBlock->findAncestorOpInBlock(*finalReadOp);
  if (!readInStrBlock || !strCtorAnchor->isBeforeInBlock(readInStrBlock))
    return std::nullopt;
  for (mlir::Operation *endOp : strEndsAndDtors) {
    if (isInUnwindOnlyCleanupRegion(endOp) &&
        !ContainerStateAnalysis::isInExceptionRegion(finalReadOp))
      continue;
    mlir::Operation *endInStrBlock = strBlock->findAncestorOpInBlock(*endOp);
    if (!endInStrBlock)
      return std::nullopt;
    if (endInStrBlock == readInStrBlock) {
      if (endOp->getBlock() != finalReadOp->getBlock() ||
          !finalReadOp->isBeforeInBlock(endOp))
        return std::nullopt;
    } else if (strCtorAnchor->isBeforeInBlock(endInStrBlock) &&
               endInStrBlock->isBeforeInBlock(readInStrBlock)) {
      return std::nullopt;
    }
  }
  auto args = strCtor.getArgOperands();
  std::optional<ViewFacts> out;
  if (strCtorInfo->member == StdMember::CtorDefault)
    out = ViewFacts{SizeInterval::exact(0), std::string("")};
  else if (strCtorInfo->member == StdMember::CtorCStr &&
           strCtorInfo->cstrOperand &&
           *strCtorInfo->cstrOperand < args.size()) {
    if (auto s = resolveCStringLiteral(args[*strCtorInfo->cstrOperand]))
      out = ViewFacts{SizeInterval::exact(s->size()), *s};
  } else if (strCtorInfo->member == StdMember::CtorCStrLen &&
             strCtorInfo->lengthOperand &&
             *strCtorInfo->lengthOperand < args.size()) {
    if (auto n = resolveConstantInt(args[*strCtorInfo->lengthOperand])) {
      ViewFacts vf{SizeInterval::exact(*n), std::nullopt};
      if (strCtorInfo->cstrOperand && *strCtorInfo->cstrOperand < args.size())
        if (auto s = resolveCStringLiteral(args[*strCtorInfo->cstrOperand]);
            s && s->size() >= *n)
          vf.contents = s->substr(0, *n);
      out = std::move(vf);
    }
  }
  if (out && !contentsSafe)
    out->contents = std::nullopt;
  return out;
}

static std::optional<uint64_t> resolveUnsignedConstant(mlir::Value v) {
  if (auto n = resolveConstantInt(v))
    return n;
  // `resolveConstantInt` caps at 63 active bits; `std::string_view::npos` /
  // `folly::StringPiece::npos` is `~size_t(0)` (64 active unsigned bits).
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
  if (!ia)
    return std::nullopt;
  auto it = mlir::dyn_cast<cir::IntType>(ia.getType());
  if (!it || it.isSigned() || ia.getValue().getBitWidth() > 64)
    return std::nullopt;
  return ia.getValue().getZExtValue();
}

struct PointerPairInfo {
  mlir::Value base;
  uint64_t off1 = 0;
  uint64_t off2 = 0;
};

static std::optional<PointerPairInfo>
resolvePointerPair(mlir::Value first, mlir::Value last,
                   uint64_t maxByteOffset = std::numeric_limits<int64_t>::max(),
                   uint64_t elemBytes = 1) {
  if (!first || !last || first.getType() != last.getType() || elemBytes == 0)
    return std::nullopt;
  auto decomposePtr =
      [](mlir::Value v) -> std::optional<std::pair<mlir::Value, uint64_t>> {
    mlir::Value cur = v;
    uint64_t off = 0;
    for (unsigned step = 0; step < 4; ++step) {
      if (auto ps = cur.getDefiningOp<cir::PtrStrideOp>()) {
        if (ps.getType() != ps.getBase().getType())
          return std::nullopt;
        auto k = resolveConstantInt(ps.getStride());
        if (!k)
          return std::nullopt;
        if (__builtin_add_overflow(off, *k, &off))
          return std::nullopt;
        cur = ps.getBase();
        continue;
      }
      break;
    }
    return std::make_pair(cur, off);
  };
  auto getSingleStore = [](cir::AllocaOp a) -> cir::StoreOp {
    cir::StoreOp onlyStore;
    for (mlir::Operation *u : cir::nonDebugUsers(a.getResult())) {
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
        if (ld.getIsVolatile() || ld.getMemOrder())
          return {};
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
        if (st.getAddr() != a.getResult() || st.getIsVolatile() ||
            st.getMemOrder() || onlyStore)
          return {};
        onlyStore = st;
        continue;
      }
      return {};
    }
    return onlyStore;
  };
  mlir::Value resolvedBase;
  auto samePtrBase = [&](mlir::Value a, mlir::Value b) {
    if (a == b) {
      resolvedBase = a;
      return true;
    }
    if (auto la = a.getDefiningOp<cir::LoadOp>(),
        lb = b.getDefiningOp<cir::LoadOp>();
        la && lb && !la.getIsVolatile() && !lb.getIsVolatile() &&
        !la.getMemOrder() && !lb.getMemOrder() &&
        la.getAddr() == lb.getAddr() && la.getType() == lb.getType()) {
      if (auto alloca = la.getAddr().getDefiningOp<cir::AllocaOp>()) {
        if (cir::StoreOp st = getSingleStore(alloca)) {
          resolvedBase = (st->getBlock() == la->getBlock() &&
                          st->isBeforeInBlock(la) && st->isBeforeInBlock(lb))
                             ? st.getValue()
                             : a;
          return true;
        }
      }
    }
    if (auto ca = a.getDefiningOp<cir::CastOp>(),
        cb = b.getDefiningOp<cir::CastOp>();
        ca && cb && ca.getKind() == cir::CastKind::array_to_ptrdecay &&
        cb.getKind() == cir::CastKind::array_to_ptrdecay &&
        ca.getType() == cb.getType()) {
      if (ca.getSrc() == cb.getSrc()) {
        resolvedBase = a;
        return true;
      }
      if (auto ga = ca.getSrc().getDefiningOp<cir::GetGlobalOp>(),
          gb = cb.getSrc().getDefiningOp<cir::GetGlobalOp>();
          ga && gb && ga.getName() == gb.getName()) {
        resolvedBase = a;
        return true;
      }
    }
    return false;
  };
  auto d1 = decomposePtr(first);
  auto d2 = decomposePtr(last);
  if (!d1 || !d2 || !samePtrBase(d1->first, d2->first) ||
      d1->second > d2->second)
    return std::nullopt;
  if (d2->second > maxByteOffset / elemBytes)
    return std::nullopt;
  return PointerPairInfo{resolvedBase, d1->second, d2->second};
}

static std::optional<ViewFacts>
resolveCharViewSliceCall(cir::CallOp subCall,
                         const clang::CXXRecordDecl *expectedRD,
                         mlir::SymbolTableCollection &symbols, unsigned depth,
                         mlir::Operation *finalReadOp = nullptr,
                         bool allowMutableBackContents = true) {
  if (!subCall || depth > 8 || subCall.isIndirect() || subCall.getException() ||
      !subCall.getCleanup().empty())
    return std::nullopt;
  auto info = classifyStdCall(subCall, symbols);
  if (!info || !isAudited(info->family) ||
      getKind(info->family) != StdKind::View)
    return std::nullopt;
  const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(info->callee));
  if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
      !isCharViewRecordDecl(md->getParent()))
    return std::nullopt;
  if (expectedRD &&
      md->getParent()->getCanonicalDecl() != expectedRD->getCanonicalDecl())
    return std::nullopt;
  llvm::StringRef name = md->getName();
  if (name != "substr" && name != "subpiece" && name != "uncheckedSubpiece")
    return std::nullopt;
  unsigned np = md->getNumParams();
  if ((np != 1 && np != 2) || subCall.getArgOperands().size() != np + 1 ||
      !md->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
      (np == 2 && !md->getParamDecl(1)->getType()->isUnsignedIntegerType()))
    return std::nullopt;
  auto pos = resolveUnsignedConstant(subCall.getArgOperands()[1]);
  if (!pos)
    return std::nullopt;
  uint64_t len = std::numeric_limits<uint64_t>::max();
  if (np == 2) {
    auto lenOpt = resolveUnsignedConstant(subCall.getArgOperands()[2]);
    if (!lenOpt)
      return std::nullopt;
    len = *lenOpt;
  }
  mlir::Value parentBase = stripPointerCasts(subCall.getArgOperands()[0]);
  std::optional<ViewFacts> parent;
  if (auto gg = parentBase.getDefiningOp<cir::GetGlobalOp>())
    parent = resolveConstantGlobalStringView(gg, md->getParent(), symbols);
  else if (auto pslot = parentBase.getDefiningOp<cir::AllocaOp>())
    parent = resolveLocalStringViewSlot(pslot, subCall, symbols, {},
                                        md->getParent(), depth + 1, finalReadOp,
                                        allowMutableBackContents);
  if (!parent || !parent->size.isExact() || *pos > parent->size.lo)
    return std::nullopt;
  uint64_t avail = parent->size.lo - *pos;
  uint64_t outLen = std::min<uint64_t>(len, avail);
  ViewFacts out{SizeInterval::exact(outLen), std::nullopt};
  if (parent->contents && *pos <= parent->contents->size() &&
      outLen <= parent->contents->size() - *pos)
    out.contents = parent->contents->substr(*pos, outLen);
  return out;
}

/// underlying local `alloca` is written by a single dominating constructor call
/// (`CtorDefault`, `CtorCStr`, or `CtorCStrLen`), copy (`cir.copy`), load+store
/// copy, or in-bounds `substr`/`subpiece`/`uncheckedSubpiece` slice, and never
/// mutated or escaped.
static std::optional<ViewFacts> resolveLocalStringViewSlot(
    cir::AllocaOp slot, mlir::Operation *readOp,
    mlir::SymbolTableCollection &symbols, cir::CallOp allowedUser,
    const clang::CXXRecordDecl *expectedRD, unsigned depth,
    mlir::Operation *finalReadOp, bool allowMutableBackContents) {
  if (!slot || depth > 8)
    return std::nullopt;
  if (!finalReadOp)
    finalReadOp = readOp;
  bool viewExposesBuffer = !allowMutableBackContents;

  cir::CallOp ctorCall;
  std::optional<StdCallInfo> ctorInfo;
  cir::CopyOp copyInit;
  cir::StoreOp storeInit;
  struct ViewTrimOp {
    enum class Kind { Prefix, Suffix, Clear };
    cir::CallOp call;
    Kind kind;
    uint64_t amount;
  };
  llvm::SmallVector<ViewTrimOp, 4> trimOps;
  llvm::SmallVector<cir::LifetimeEndOp, 2> slotEnds;
  for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
      slotEnds.push_back(le);
      continue;
    }
    if (mlir::isa<cir::LifetimeStartOp>(u))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return std::nullopt;
      continue;
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder() || ctorCall || copyInit || storeInit)
        return std::nullopt;
      storeInit = st;
      continue;
    }
    if (auto c = mlir::dyn_cast<cir::CopyOp>(u)) {
      if (c.getSrc() == slot.getResult() && c.getDst() != slot.getResult())
        continue;
      if (c.getDst() == slot.getResult() && c.getSrc() != slot.getResult() &&
          !c.getIsVolatile() && !ctorCall && !copyInit && !storeInit) {
        copyInit = c;
        continue;
      }
      return std::nullopt;
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(u)) {
      if (allowedUser && call == allowedUser) {
        viewExposesBuffer = true;
        auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
            call, call.getCalleeAttr());
        cir::FuncOp body = callee ? resolveAlias(callee, symbols) : callee;
        const clang::FunctionDecl *cfd =
            body ? getFunctionDecl(body)
                 : (callee ? getFunctionDecl(callee) : nullptr);
        if (!cfd)
          return std::nullopt;
        const auto *cmd = llvm::dyn_cast<clang::CXXMethodDecl>(cfd);
        unsigned argOffset = (cmd && !cmd->isStatic()) ? 1u : 0u;
        if (call.getArgOperands().size() != cfd->getNumParams() + argOffset)
          return std::nullopt;
        bool matchedAny = false;
        for (unsigned i = 0; i < call.getArgOperands().size(); ++i) {
          if (stripPointerCasts(call.getArgOperands()[i]) != slot.getResult())
            continue;
          matchedAny = true;
          if (i < argOffset)
            return std::nullopt;
          auto *rt = cfd->getParamDecl(i - argOffset)
                         ->getType()
                         .getCanonicalType()
                         ->getAs<clang::ReferenceType>();
          bool isSpanOrRangeCtor = cmd &&
                                   llvm::isa<clang::CXXConstructorDecl>(cmd) &&
                                   (getStdSpanSpec(cmd->getParent()) ||
                                    getFollyRangeSpec(cmd->getParent()));
          bool okQual = rt && (rt->getPointeeType().isConstQualified() ||
                               isSpanOrRangeCtor);
          if (!okQual ||
              !isCharViewRecordDecl(rt->getPointeeType()->getAsCXXRecordDecl()))
            return std::nullopt;
        }
        if (matchedAny)
          continue;
        return std::nullopt;
      }
      auto info = classifyStdCall(call, symbols);
      if (!info || !isAudited(info->family))
        return std::nullopt;
      if (getKind(info->family) == StdKind::String ||
          (getKind(info->family) == StdKind::View &&
           info->object != slot.getResult())) {
        // Allow non-mutating `basic_string` / char-view observer/compare calls
        // (member or free `operator==`/`<`/`<=`/`>`/`>=`) taking this view by
        // `const &` (e.g. `libstdc++` `find(const _Tp &)`,
        // `folly::Range::startsWith(const Range &)`, `operator==(a, b)`).
        const StdMemberTraits &tr = getTraits(info->family, info->member);
        const clang::FunctionDecl *cfd = getFunctionDecl(info->callee);
        const auto *cmd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(cfd);
        unsigned argOffset = (cmd && !cmd->isStatic()) ? 1u : 0u;
        bool passedAsConstViewRef = false;
        if (cfd && info->object != slot.getResult() && !tr.mutatesHeader &&
            !tr.constructs && !tr.destroys &&
            info->member != StdMember::MutateOther &&
            call.getArgOperands().size() == cfd->getNumParams() + argOffset) {
          passedAsConstViewRef = true;
          for (unsigned i = 0; i < cfd->getNumParams(); ++i) {
            if (stripPointerCasts(call.getArgOperands()[i + argOffset]) !=
                slot.getResult())
              continue;
            auto *rt = cfd->getParamDecl(i)
                           ->getType()
                           .getCanonicalType()
                           ->getAs<clang::LValueReferenceType>();
            if (!rt || !rt->getPointeeType().isConstQualified() ||
                !isCharViewRecordDecl(
                    rt->getPointeeType()->getAsCXXRecordDecl())) {
              passedAsConstViewRef = false;
              break;
            }
          }
        }
        if (passedAsConstViewRef)
          continue;
        return std::nullopt;
      }
      if (getKind(info->family) != StdKind::View)
        return std::nullopt;
      if (info->object == slot.getResult()) {
        if (info->member == StdMember::CtorDefault ||
            info->member == StdMember::CtorCStr ||
            info->member == StdMember::CtorCStrLen ||
            info->member == StdMember::CtorOther) {
          const auto *ctorMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
              getFunctionDecl(info->callee));
          bool allowFollyRangeCtorExc =
              ctorMd && getFollyRangeSpec(ctorMd->getParent()) != nullptr;
          if (ctorCall || copyInit || storeInit ||
              (!allowFollyRangeCtorExc &&
               (call.getException() || !call.getCleanup().empty())))
            return std::nullopt;
          ctorCall = call;
          ctorInfo = *info;
          continue;
        }
        if (info->member == StdMember::Dtor)
          continue;
        const StdMemberTraits &tr = getTraits(info->family, info->member);
        if (!tr.mutatesHeader && !tr.constructs && !tr.destroys &&
            info->member != StdMember::MutateOther)
          continue;
        // `substr`/`subpiece`/`uncheckedSubpiece` are const observers that
        // library models may classify as `MutateOther` (because `substr` and
        // `subpiece` can throw `std::out_of_range`), yet they never mutate
        // `*this`.
        if (const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                getFunctionDecl(info->callee));
            md && !md->isStatic() && md->getIdentifier() &&
            isCharViewRecordDecl(md->getParent())) {
          llvm::StringRef nm = md->getName();
          if (md->isConst() &&
              (nm == "substr" || nm == "subpiece" || nm == "uncheckedSubpiece"))
            continue;
          // Non-throwing sequential in-place char-view trim/clear mutators
          // (`remove_prefix`, `remove_suffix`, `advance`, `subtract`,
          // `uncheckedAdvance`, `uncheckedSubtract`, `pop_front`, `pop_back`,
          // `clear`) simulated in block order below.
          if (!md->isConst() && !call.getException() &&
              call.getCleanup().empty()) {
            unsigned np = md->getNumParams();
            if (np == 0 && call.getArgOperands().size() == 1) {
              if (nm == "clear") {
                trimOps.push_back({call, ViewTrimOp::Kind::Clear, 0});
                continue;
              }
              if (nm == "pop_front") {
                trimOps.push_back({call, ViewTrimOp::Kind::Prefix, 1});
                continue;
              }
              if (nm == "pop_back") {
                trimOps.push_back({call, ViewTrimOp::Kind::Suffix, 1});
                continue;
              }
            } else if (np == 1 && call.getArgOperands().size() == 2 &&
                       md->getParamDecl(0)
                           ->getType()
                           ->isUnsignedIntegerType()) {
              if (auto amt =
                      resolveUnsignedConstant(call.getArgOperands()[1])) {
                if (nm == "remove_prefix" || nm == "advance" ||
                    nm == "uncheckedAdvance") {
                  trimOps.push_back({call, ViewTrimOp::Kind::Prefix, *amt});
                  continue;
                }
                if (nm == "remove_suffix" || nm == "subtract" ||
                    nm == "uncheckedSubtract") {
                  trimOps.push_back({call, ViewTrimOp::Kind::Suffix, *amt});
                  continue;
                }
              }
            }
          }
        }
        return std::nullopt;
      }
      return std::nullopt;
    }
    return std::nullopt;
  }
  mlir::Operation *initOp = ctorCall ? ctorCall.getOperation()
                                     : (copyInit ? copyInit.getOperation()
                                                 : storeInit.getOperation());
  if (!initOp)
    return std::nullopt;
  mlir::Block *initBlock = initOp->getBlock();
  mlir::Operation *readInInitBlock = initBlock->findAncestorOpInBlock(*readOp);
  if (!readInInitBlock || !initOp->isBeforeInBlock(readInInitBlock))
    return std::nullopt;
  for (cir::LifetimeEndOp le : slotEnds) {
    mlir::Operation *leInInitBlock = initBlock->findAncestorOpInBlock(*le);
    if (!leInInitBlock) {
      mlir::Operation *initInLe =
          le->getBlock()->findAncestorOpInBlock(*initOp);
      if (initInLe &&
          le->getBlock()->findAncestorOpInBlock(*readOp) == initInLe &&
          initInLe->isBeforeInBlock(le))
        continue;
      return std::nullopt;
    }
    if (leInInitBlock == readInInitBlock) {
      if (le->getBlock() != readOp->getBlock() || !readOp->isBeforeInBlock(le))
        return std::nullopt;
    } else if (initOp->isBeforeInBlock(leInInitBlock) &&
               leInInitBlock->isBeforeInBlock(readInInitBlock)) {
      return std::nullopt;
    }
  }
  if (!trimOps.empty()) {
    // Reject functions with labels/gotos (which can jump over or loop back
    // across a trim), any trim not directly in `initBlock` after `initOp`, and
    // any read nested inside a loop within `initBlock`.
    if (auto fn = initOp->getParentOfType<cir::FuncOp>()) {
      bool hasLabelOrGoto = false;
      fn.walk([&](mlir::Operation *o) {
        if (mlir::isa<cir::LabelOp, cir::GotoOp>(o)) {
          hasLabelOrGoto = true;
          return mlir::WalkResult::interrupt();
        }
        return mlir::WalkResult::advance();
      });
      if (hasLabelOrGoto)
        return std::nullopt;
    }
    for (mlir::Operation *p = readOp; p && p != readInInitBlock;
         p = p->getParentOp())
      if (mlir::isa<cir::LoopOpInterface>(p))
        return std::nullopt;
    if (mlir::isa<cir::LoopOpInterface>(readInInitBlock))
      return std::nullopt;
    for (const ViewTrimOp &t : trimOps)
      if (t.call->getBlock() != initBlock || !initOp->isBeforeInBlock(t.call))
        return std::nullopt;
    llvm::sort(trimOps, [](const ViewTrimOp &a, const ViewTrimOp &b) {
      return a.call->isBeforeInBlock(b.call);
    });
  }
  auto applyTrims =
      [&](std::optional<ViewFacts> vf) -> std::optional<ViewFacts> {
    if (!vf || trimOps.empty())
      return vf;
    for (const ViewTrimOp &t : trimOps) {
      if (!t.call->isBeforeInBlock(readInInitBlock))
        break;
      if (t.kind == ViewTrimOp::Kind::Clear) {
        vf = ViewFacts{SizeInterval::exact(0), std::string("")};
        continue;
      }
      if (!vf->size.isExact() || t.amount > vf->size.lo)
        return std::nullopt;
      uint64_t newLen = vf->size.lo - t.amount;
      vf->size = SizeInterval::exact(newLen);
      if (vf->contents) {
        if (vf->contents->size() < t.amount)
          return std::nullopt;
        if (t.kind == ViewTrimOp::Kind::Prefix)
          vf->contents = vf->contents->substr(t.amount);
        else
          vf->contents->resize(newLen);
      }
    }
    return vf;
  };
  // Any buffer-pointer-exposing user on `slot` (e.g. `data()`, `begin()`,
  // `end()`, `front()`, `back()`, `operator[]`, `substr()`, or a value load
  // escaping to a callee other than the exact copy/compare being resolved)
  // prevents assuming immutable contents when backed by a non-const local
  // `std::string` (well-defined `const_cast<char *>(sv.data())[0] = ...`).
  for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (viewExposesBuffer)
      break;
    if (u == readOp || u == ctorCall.getOperation() ||
        u == copyInit.getOperation() || u == storeInit.getOperation() ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    auto isSafeByValLoad = [&](cir::LoadOp ld) {
      for (mlir::Operation *lu : cir::nonDebugUsers(ld.getResult())) {
        if (lu == readOp)
          continue;
        auto lc = mlir::dyn_cast<cir::CallOp>(lu);
        auto linfo = lc ? classifyStdCall(lc, symbols) : std::nullopt;
        bool safeCall = linfo && isAudited(linfo->family) &&
                        lc->getNumResults() == 1 &&
                        isScalarNonPtrReturnType(lc->getResult(0).getType());
        if (!safeCall)
          return false;
      }
      return true;
    };
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (!isSafeByValLoad(ld))
        viewExposesBuffer = true;
      continue;
    }
    if (auto cp = mlir::dyn_cast<cir::CopyOp>(u);
        cp && cp.getSrc() == slot.getResult()) {
      auto dstSlot =
          stripPointerCasts(cp.getDst()).getDefiningOp<cir::AllocaOp>();
      bool safeCopy = dstSlot != nullptr;
      if (safeCopy) {
        for (mlir::Operation *du : cir::nonDebugUsers(dstSlot.getResult())) {
          if (du == cp.getOperation() ||
              mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(du))
            continue;
          auto dld = mlir::dyn_cast<cir::LoadOp>(du);
          if (!dld || !isSafeByValLoad(dld)) {
            safeCopy = false;
            break;
          }
        }
      }
      if (!safeCopy)
        viewExposesBuffer = true;
      continue;
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(u)) {
      auto info = classifyStdCall(call, symbols);
      if (info && isAudited(info->family)) {
        if (info->member == StdMember::Size ||
            info->member == StdMember::Empty ||
            info->member == StdMember::CompareCStr ||
            info->member == StdMember::CompareStr ||
            info->member == StdMember::CompareView ||
            info->member == StdMember::CompareSub ||
            info->member == StdMember::EqualStrCStr ||
            info->member == StdMember::EqualStrStr ||
            (info->member == StdMember::MutateOther &&
             info->object == slot.getResult()))
          continue;
        if (info->member == StdMember::ObserveOther &&
            call->getNumResults() == 1 &&
            isScalarNonPtrReturnType(call->getResult(0).getType()))
          continue;
      }
    }
    viewExposesBuffer = true;
  }

  if (copyInit) {
    mlir::Value srcBase = stripPointerCasts(copyInit.getSrc());
    if (auto gg = srcBase.getDefiningOp<cir::GetGlobalOp>())
      return applyTrims(
          resolveConstantGlobalStringView(gg, expectedRD, symbols));
    if (auto srcSlot = srcBase.getDefiningOp<cir::AllocaOp>())
      return applyTrims(resolveLocalStringViewSlot(
          srcSlot, copyInit, symbols, {}, expectedRD, depth + 1, finalReadOp,
          !viewExposesBuffer));
    return std::nullopt;
  }
  if (storeInit) {
    mlir::Value val = storeInit.getValue();
    if (auto subCall = val.getDefiningOp<cir::CallOp>()) {
      if (subCall->getBlock() != initBlock || !subCall->isBeforeInBlock(initOp))
        return std::nullopt;
      if (auto subInfo = classifyStdCall(subCall, symbols);
          subInfo && isAudited(subInfo->family) &&
          getKind(subInfo->family) == StdKind::String &&
          subInfo->member == StdMember::ToView && !subCall.getException() &&
          subCall.getCleanup().empty()) {
        if (auto strSlot = stripPointerCasts(subInfo->object)
                               .getDefiningOp<cir::AllocaOp>())
          return applyTrims(resolveImmutableLocalStringSlot(
              strSlot, finalReadOp, symbols, subCall, !viewExposesBuffer));
      }
      return applyTrims(resolveCharViewSliceCall(subCall, expectedRD, symbols,
                                                 depth, finalReadOp,
                                                 !viewExposesBuffer));
    }
    if (auto ld = val.getDefiningOp<cir::LoadOp>();
        ld && !ld.getIsVolatile() && !ld.getMemOrder() &&
        ld->getBlock() == initBlock && ld->isBeforeInBlock(initOp)) {
      mlir::Value ldBase = stripPointerCasts(ld.getAddr());
      if (auto gg = ldBase.getDefiningOp<cir::GetGlobalOp>())
        return applyTrims(
            resolveConstantGlobalStringView(gg, expectedRD, symbols));
      if (auto srcSlot = ldBase.getDefiningOp<cir::AllocaOp>())
        return applyTrims(resolveLocalStringViewSlot(
            srcSlot, ld, symbols, {}, expectedRD, depth + 1, finalReadOp,
            !viewExposesBuffer));
    }
    return std::nullopt;
  }
  if (!ctorInfo)
    return std::nullopt;
  const auto *ctorMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(ctorInfo->callee));
  if (!ctorMd || !isCharViewRecordDecl(ctorMd->getParent()))
    return std::nullopt;
  if (expectedRD &&
      ctorMd->getParent()->getCanonicalDecl() != expectedRD->getCanonicalDecl())
    return std::nullopt;

  auto args = ctorCall.getArgOperands();
  if (ctorInfo->member == StdMember::CtorDefault)
    return applyTrims(ViewFacts{SizeInterval::exact(0), std::string("")});
  if (ctorInfo->member == StdMember::CtorCStr && ctorInfo->cstrOperand &&
      *ctorInfo->cstrOperand < args.size()) {
    if (auto s = resolveCStringLiteral(args[*ctorInfo->cstrOperand]))
      return applyTrims(ViewFacts{SizeInterval::exact(s->size()), *s});
    return std::nullopt;
  }
  if (ctorInfo->member == StdMember::CtorCStrLen && ctorInfo->lengthOperand &&
      *ctorInfo->lengthOperand < args.size()) {
    auto n = resolveConstantInt(args[*ctorInfo->lengthOperand]);
    if (!n)
      return std::nullopt;
    ViewFacts vf{SizeInterval::exact(*n), std::nullopt};
    if (ctorInfo->cstrOperand && *ctorInfo->cstrOperand < args.size())
      if (auto s = resolveCStringLiteral(args[*ctorInfo->cstrOperand]);
          s && s->size() >= *n)
        vf.contents = s->substr(0, *n);
    return applyTrims(std::move(vf));
  }
  if (ctorInfo->member == StdMember::CtorOther && ctorMd->getNumParams() == 1 &&
      args.size() == 2) {
    auto *rt = ctorMd->getParamDecl(0)
                   ->getType()
                   .getCanonicalType()
                   ->getAs<clang::LValueReferenceType>();
    if (rt && rt->getPointeeType().isConstQualified() &&
        isCharStringRecordDecl(rt->getPointeeType()->getAsCXXRecordDecl()))
      if (auto strSlot =
              stripPointerCasts(args[1]).getDefiningOp<cir::AllocaOp>())
        return applyTrims(resolveImmutableLocalStringSlot(
            strSlot, finalReadOp, symbols, ctorCall, !viewExposesBuffer));
  }
  if (ctorInfo->member == StdMember::CtorOther && ctorMd->getNumParams() == 2 &&
      args.size() == 3) {
    clang::QualType p0 = ctorMd->getParamDecl(0)->getType().getCanonicalType();
    clang::QualType p1 = ctorMd->getParamDecl(1)->getType().getCanonicalType();
    auto isPlainCharPtr = [](clang::QualType t) {
      const auto *pt = t->getAs<clang::PointerType>();
      if (!pt)
        return false;
      clang::QualType elem = pt->getPointeeType().getCanonicalType();
      return elem->isSpecificBuiltinType(clang::BuiltinType::Char_S) ||
             elem->isSpecificBuiltinType(clang::BuiltinType::Char_U);
    };
    if (isPlainCharPtr(p0) && isPlainCharPtr(p1)) {
      if (auto pp = resolvePointerPair(args[1], args[2])) {
        uint64_t len = pp->off2 - pp->off1;
        ViewFacts vf{SizeInterval::exact(len), std::nullopt};
        if (len == 0) {
          vf.contents = std::string("");
        } else if (auto s = resolveCStringLiteral(pp->base);
                   s && s->size() >= pp->off2) {
          vf.contents = s->substr(pp->off1, len);
        }
        return applyTrims(std::move(vf));
      }
    }
  }
  return std::nullopt;
}

static const clang::ClassTemplateSpecializationDecl *
getStdSpanSpec(const clang::CXXRecordDecl *rd) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !spec->getIdentifier() || spec->getName() != "span" ||
      spec->getTemplateArgs().size() != 2 ||
      spec->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type ||
      spec->getTemplateArgs()[1].getKind() != clang::TemplateArgument::Integral)
    return nullptr;
  return spec;
}

static const clang::ClassTemplateSpecializationDecl *
getFollyRangeSpec(const clang::CXXRecordDecl *rd) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !isInFollyNamespace(spec->getDeclContext()) ||
      !hasAuditedModel("folly") || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !spec->getIdentifier() || spec->getName() != "Range")
    return nullptr;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 1 || args[0].getKind() != clang::TemplateArgument::Type)
    return nullptr;
  clang::QualType it = args[0].getAsType().getCanonicalType();
  return it->isPointerType() ? spec : nullptr;
}

static std::optional<uint64_t>
getStdSpanStaticExtent(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec)
    return std::nullopt;
  llvm::APSInt ext = spec->getTemplateArgs()[1].getAsIntegral();
  if (ext.isAllOnes() || ext.getActiveBits() > 64)
    return std::nullopt;
  return ext.getZExtValue();
}

static std::optional<uint64_t>
getStdArrayExtent(const clang::CXXRecordDecl *rd) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !spec->isInStdNamespace() || spec->isExplicitSpecialization() ||
      !spec->getIdentifier() || spec->getName() != "array")
    return std::nullopt;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Integral)
    return std::nullopt;
  llvm::APSInt n = args[1].getAsIntegral();
  if (n.isNegative() || n.getBitWidth() > 64)
    return std::nullopt;
  if (!spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>()) {
    // Allow only the standard zero-extent partial specialization `array<T, 0>`.
    if (!n.isZero())
      return std::nullopt;
    const auto *ps =
        spec->getSpecializedTemplateOrPartial()
            .get<clang::ClassTemplatePartialSpecializationDecl *>();
    const auto &pargs = ps->getTemplateArgs();
    if (pargs.size() != 2 ||
        pargs[0].getKind() != clang::TemplateArgument::Type ||
        pargs[1].getKind() != clang::TemplateArgument::Integral ||
        !pargs[1].getAsIntegral().isZero())
      return std::nullopt;
  }
  return n.getZExtValue();
}

static std::optional<uint64_t>
resolveLocalSpanSize(cir::AllocaOp slot, mlir::Operation *atOp,
                     mlir::SymbolTableCollection &symbols,
                     const clang::CXXRecordDecl *expectedRD,
                     unsigned depth = 0) {
  if (!slot || !atOp || depth > 8)
    return std::nullopt;
  cir::FuncOp fn = slot->getParentOfType<cir::FuncOp>();
  if (!fn || fn != atOp->getParentOfType<cir::FuncOp>())
    return std::nullopt;

  cir::CallOp ctorCall;
  std::optional<StdCallInfo> ctorInfo;
  cir::CopyOp copyInit;
  cir::StoreOp storeInit;
  llvm::SmallVector<cir::LifetimeEndOp, 2> slotEnds;
  llvm::SmallVector<std::pair<cir::CallOp, StdCallInfo>, 4> rangeTrims;

  auto isTrackedFollyRangeTrim = [&](cir::CallOp call,
                                     const StdCallInfo &info) {
    if (call.getException() || !call.getCleanup().empty())
      return false;
    const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
        getFunctionDecl(info.callee));
    if (!md || md->isStatic() || md->isConst() || !md->getIdentifier() ||
        !getFollyRangeSpec(md->getParent()))
      return false;
    llvm::StringRef nm = md->getName();
    unsigned np = md->getNumParams();
    auto args = call.getArgOperands();
    if ((info.member == StdMember::Clear || info.member == StdMember::PopBack ||
         (info.member == StdMember::MutateOther && nm == "pop_front")) &&
        np == 0 && args.size() == 1)
      return true;
    if (info.member == StdMember::MutateOther && np == 1 && args.size() == 2 &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        (nm == "advance" || nm == "subtract" || nm == "uncheckedAdvance" ||
         nm == "uncheckedSubtract" || nm == "removePrefix" ||
         nm == "removeSuffix"))
      return true;
    return false;
  };

  for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
      slotEnds.push_back(le);
      continue;
    }
    if (mlir::isa<cir::LifetimeStartOp>(u))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return std::nullopt;
      continue;
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder() || ctorCall || copyInit || storeInit)
        return std::nullopt;
      storeInit = st;
      continue;
    }
    if (auto c = mlir::dyn_cast<cir::CopyOp>(u)) {
      if (c.getSrc() == slot.getResult() && c.getDst() != slot.getResult())
        continue;
      if (c.getDst() == slot.getResult() && c.getSrc() != slot.getResult() &&
          !c.getIsVolatile() && !ctorCall && !copyInit && !storeInit) {
        copyInit = c;
        continue;
      }
      return std::nullopt;
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(u)) {
      if (call.isIndirect())
        return std::nullopt;
      auto info = classifyStdCall(call, symbols);
      if (!info || !isAudited(info->family) ||
          getKind(info->family) != StdKind::View ||
          info->object != slot.getResult())
        return std::nullopt;
      if (info->member == StdMember::CtorDefault ||
          info->member == StdMember::CtorCopy ||
          info->member == StdMember::CtorCStrLen ||
          info->member == StdMember::CtorOther) {
        const auto *ctorMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info->callee));
        bool allowFollyRangeCtorExc =
            ctorMd && getFollyRangeSpec(ctorMd->getParent()) != nullptr;
        if (ctorCall || copyInit || storeInit ||
            (!allowFollyRangeCtorExc &&
             (call.getException() || !call.getCleanup().empty())))
          return std::nullopt;
        ctorCall = call;
        ctorInfo = *info;
        continue;
      }
      if (info->member == StdMember::Dtor)
        continue;
      if (isTrackedFollyRangeTrim(call, *info)) {
        rangeTrims.push_back({call, *info});
        continue;
      }
      const StdMemberTraits &tr = getTraits(info->family, info->member);
      if (!tr.mutatesHeader && !tr.constructs && !tr.destroys &&
          info->member != StdMember::MutateOther)
        continue;
      return std::nullopt;
    }
    return std::nullopt;
  }

  mlir::Operation *initOp = ctorCall ? ctorCall.getOperation()
                                     : (copyInit ? copyInit.getOperation()
                                                 : storeInit.getOperation());
  if (!initOp)
    return std::nullopt;
  mlir::Block *initBlock = initOp->getBlock();
  mlir::Operation *initAnchor = initOp;
  mlir::Block *initAnchorBlock = initBlock;
  mlir::Operation *atInInitBlock = initBlock->findAncestorOpInBlock(*atOp);
  if (!atInInitBlock) {
    if (auto scope =
            mlir::dyn_cast_if_present<cir::ScopeOp>(initOp->getParentOp());
        scope && scope.getScopeRegion().hasOneBlock()) {
      initAnchor = scope.getOperation();
      initAnchorBlock = initAnchor->getBlock();
      atInInitBlock = initAnchorBlock->findAncestorOpInBlock(*atOp);
    }
  }
  if (!atInInitBlock || !initAnchor->isBeforeInBlock(atInInitBlock))
    return std::nullopt;
  for (cir::LifetimeEndOp le : slotEnds) {
    mlir::Operation *leInInitBlock =
        initAnchorBlock->findAncestorOpInBlock(*le);
    if (!leInInitBlock) {
      mlir::Operation *initInLe =
          le->getBlock()->findAncestorOpInBlock(*initAnchor);
      if (initInLe &&
          le->getBlock()->findAncestorOpInBlock(*atOp) == initInLe &&
          initInLe->isBeforeInBlock(le))
        continue;
      return std::nullopt;
    }
    if (leInInitBlock == atInInitBlock) {
      if (le->getBlock() != atOp->getBlock() || !atOp->isBeforeInBlock(le))
        return std::nullopt;
    } else if (initAnchor->isBeforeInBlock(leInInitBlock) &&
               leInInitBlock->isBeforeInBlock(atInInitBlock)) {
      return std::nullopt;
    }
  }
  llvm::SmallVector<std::pair<cir::CallOp, StdCallInfo>, 4> activeTrims;
  if (!rangeTrims.empty()) {
    // Only apply straight-line single-block trims with no labels or enclosing
    // loops so conditional/loop trims never fold unsoundly.
    if (initAnchor->getParentOfType<cir::LoopOpInterface>() ||
        atOp->getBlock() != initAnchorBlock)
      return std::nullopt;
    bool hasLabel = false;
    fn.walk([&](cir::LabelOp) { hasLabel = true; });
    if (hasLabel)
      return std::nullopt;
    for (auto &[tcall, tinfo] : rangeTrims) {
      if (tcall->getBlock() != initAnchorBlock)
        return std::nullopt;
      if (tcall->isBeforeInBlock(initAnchor))
        return std::nullopt;
      if (tcall->isBeforeInBlock(atInInitBlock))
        activeTrims.push_back({tcall, tinfo});
    }
    llvm::sort(activeTrims, [](const auto &a, const auto &b) {
      return a.first->isBeforeInBlock(b.first);
    });
  }

  auto applyTrims =
      [&](std::optional<uint64_t> base) -> std::optional<uint64_t> {
    if (!base || activeTrims.empty())
      return base;
    uint64_t cur = *base;
    for (auto &[tcall, tinfo] : activeTrims) {
      const auto *tmd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(tinfo.callee));
      if (!tmd || !tmd->getIdentifier())
        return std::nullopt;
      llvm::StringRef tnm = tmd->getName();
      if (tinfo.member == StdMember::Clear) {
        cur = 0;
        continue;
      }
      if (tinfo.member == StdMember::PopBack || tnm == "pop_front") {
        if (cur == 0)
          return std::nullopt;
        --cur;
        continue;
      }
      auto n = resolveConstantInt(tcall.getArgOperands()[1]);
      if (!n || *n > cur)
        return std::nullopt;
      cur -= *n;
    }
    return cur;
  };

  if (copyInit)
    return applyTrims(resolveLocalSpanSize(
        stripPointerCasts(copyInit.getSrc()).getDefiningOp<cir::AllocaOp>(),
        copyInit, symbols, expectedRD, depth + 1));
  if (storeInit) {
    if (auto subCall = storeInit.getValue().getDefiningOp<cir::CallOp>();
        subCall && subCall->getBlock() == initBlock &&
        subCall->isBeforeInBlock(initOp) && !subCall.isIndirect() &&
        !subCall.getException() && subCall.getCleanup().empty()) {
      auto subInfo = classifyStdCall(subCall, symbols);
      if (subInfo && isAudited(subInfo->family) &&
          getKind(subInfo->family) == StdKind::View &&
          subInfo->member == StdMember::ObserveOther) {
        const auto *subMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(subInfo->callee));
        const auto *parentSpan =
            subMd ? getStdSpanSpec(subMd->getParent()) : nullptr;
        const auto *retSpan = subMd ? getStdSpanSpec(subMd->getReturnType()
                                                         .getCanonicalType()
                                                         ->getAsCXXRecordDecl())
                                    : nullptr;
        const auto *parentRange = subMd && !parentSpan
                                      ? getFollyRangeSpec(subMd->getParent())
                                      : nullptr;
        const auto *retRange =
            subMd && !retSpan ? getFollyRangeSpec(subMd->getReturnType()
                                                      .getCanonicalType()
                                                      ->getAsCXXRecordDecl())
                              : nullptr;
        const clang::CXXRecordDecl *parentRD =
            parentSpan ? static_cast<const clang::CXXRecordDecl *>(parentSpan)
                       : static_cast<const clang::CXXRecordDecl *>(parentRange);
        const clang::CXXRecordDecl *retRD =
            retSpan ? static_cast<const clang::CXXRecordDecl *>(retSpan)
                    : static_cast<const clang::CXXRecordDecl *>(retRange);
        if (subMd && !subMd->isStatic() && subMd->isConst() &&
            subMd->getIdentifier() &&
            ((parentSpan && retSpan) || (parentRange && retRange)) &&
            (!expectedRD ||
             retRD->getCanonicalDecl() == expectedRD->getCanonicalDecl())) {
          if (retSpan)
            if (auto retExt = getStdSpanStaticExtent(retSpan))
              return applyTrims(retExt);
          std::optional<uint64_t> parentSize =
              parentSpan ? getStdSpanStaticExtent(parentSpan) : std::nullopt;
          if (!parentSize && !subCall.getArgOperands().empty())
            parentSize = resolveLocalSpanSize(
                stripPointerCasts(subCall.getArgOperands()[0])
                    .getDefiningOp<cir::AllocaOp>(),
                subCall, symbols, parentRD, depth + 1);
          if (parentSize) {
            auto readUnsigned = [](mlir::Value v) -> std::optional<uint64_t> {
              if (auto n = resolveConstantInt(v))
                return n;
              auto c = v.getDefiningOp<cir::ConstantOp>();
              auto ia = c ? mlir::dyn_cast<cir::IntAttr>(c.getValue())
                          : cir::IntAttr();
              auto it = ia ? mlir::dyn_cast<cir::IntType>(ia.getType())
                           : cir::IntType();
              if (!ia || !it || it.isSigned() ||
                  ia.getValue().getBitWidth() > 64)
                return std::nullopt;
              return ia.getValue().getZExtValue();
            };
            auto isDynExtent = [](mlir::Value v) {
              auto c = v.getDefiningOp<cir::ConstantOp>();
              auto ia = c ? mlir::dyn_cast<cir::IntAttr>(c.getValue())
                          : cir::IntAttr();
              auto it = ia ? mlir::dyn_cast<cir::IntType>(ia.getType())
                           : cir::IntType();
              return ia && it && !it.isSigned() && ia.getValue().isAllOnes();
            };
            llvm::StringRef nm = subMd->getName();
            unsigned np = subMd->getNumParams();
            auto sargs = subCall.getArgOperands();
            if (parentSpan && (nm == "first" || nm == "last") && np == 1 &&
                sargs.size() == 2 &&
                subMd->getParamDecl(0)->getType()->isUnsignedIntegerType()) {
              if (auto cnt = readUnsigned(sargs[1]); cnt && *cnt <= *parentSize)
                return applyTrims(*cnt);
            } else if (parentSpan && nm == "subspan" && np == 0 &&
                       sargs.size() == 1) {
              if (const auto *targs = subMd->getTemplateSpecializationArgs();
                  targs && (targs->size() == 1 || targs->size() == 2) &&
                  (*targs)[0].getKind() == clang::TemplateArgument::Integral) {
                llvm::APSInt off = (*targs)[0].getAsIntegral();
                if (!off.isNegative() && off.getBitWidth() <= 64 &&
                    off.getZExtValue() <= *parentSize) {
                  uint64_t rem = *parentSize - off.getZExtValue();
                  if (targs->size() == 1)
                    return applyTrims(rem);
                  if ((*targs)[1].getKind() ==
                      clang::TemplateArgument::Integral) {
                    llvm::APSInt cnt = (*targs)[1].getAsIntegral();
                    if (cnt.isUnsigned() && cnt.isAllOnes())
                      return applyTrims(rem);
                    if (!cnt.isNegative() && cnt.getBitWidth() <= 64 &&
                        cnt.getZExtValue() <= rem)
                      return applyTrims(cnt.getZExtValue());
                  }
                }
              }
            } else if (parentSpan && nm == "subspan" && (np == 1 || np == 2) &&
                       sargs.size() == np + 1 &&
                       subMd->getParamDecl(0)
                           ->getType()
                           ->isUnsignedIntegerType() &&
                       (np == 1 || subMd->getParamDecl(1)
                                       ->getType()
                                       ->isUnsignedIntegerType())) {
              if (auto off = readUnsigned(sargs[1]);
                  off && *off <= *parentSize) {
                uint64_t rem = *parentSize - *off;
                if (np == 1 || isDynExtent(sargs[2]))
                  return applyTrims(rem);
                if (auto cnt = readUnsigned(sargs[2]); cnt && *cnt <= rem)
                  return applyTrims(*cnt);
              }
            } else if (parentRange && nm == "castToConst" && np == 0 &&
                       sargs.size() == 1) {
              return applyTrims(*parentSize);
            } else if (parentRange &&
                       (nm == "subpiece" || nm == "uncheckedSubpiece") &&
                       (np == 1 || np == 2) && sargs.size() == np + 1 &&
                       subMd->getParamDecl(0)
                           ->getType()
                           ->isUnsignedIntegerType() &&
                       (np == 1 || subMd->getParamDecl(1)
                                       ->getType()
                                       ->isUnsignedIntegerType())) {
              if (auto off = readUnsigned(sargs[1]);
                  off && *off <= *parentSize) {
                uint64_t rem = *parentSize - *off;
                if (np == 1 || isDynExtent(sargs[2]))
                  return applyTrims(rem);
                if (auto cnt = readUnsigned(sargs[2]))
                  return applyTrims(std::min(*cnt, rem));
              }
            }
          }
        }
      }
    }
    if (auto ld = storeInit.getValue().getDefiningOp<cir::LoadOp>();
        ld && !ld.getIsVolatile() && !ld.getMemOrder() &&
        ld->getBlock() == initBlock && ld->isBeforeInBlock(initOp))
      return applyTrims(resolveLocalSpanSize(
          stripPointerCasts(ld.getAddr()).getDefiningOp<cir::AllocaOp>(), ld,
          symbols, expectedRD, depth + 1));
    return std::nullopt;
  }
  if (!ctorInfo)
    return std::nullopt;
  const auto *ctorMd = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(ctorInfo->callee));
  if (!ctorMd || (!getStdSpanSpec(ctorMd->getParent()) &&
                  !getFollyRangeSpec(ctorMd->getParent())))
    return std::nullopt;
  if (expectedRD &&
      ctorMd->getParent()->getCanonicalDecl() != expectedRD->getCanonicalDecl())
    return std::nullopt;

  auto args = ctorCall.getArgOperands();
  if (ctorInfo->member == StdMember::CtorDefault)
    return applyTrims(uint64_t(0));
  if (ctorInfo->member == StdMember::CtorCopy && args.size() == 2)
    return applyTrims(resolveLocalSpanSize(
        stripPointerCasts(args[1]).getDefiningOp<cir::AllocaOp>(), ctorCall,
        symbols, expectedRD, depth + 1));
  if (ctorInfo->member == StdMember::CtorCStrLen && args.size() == 3)
    return applyTrims(resolveConstantInt(args[2]));
  if (ctorInfo->member == StdMember::CtorOther && ctorMd->getNumParams() == 1 &&
      args.size() == 2) {
    clang::QualType p0 = ctorMd->getParamDecl(0)->getType().getCanonicalType();
    if (auto *rt = p0->getAs<clang::ReferenceType>()) {
      clang::QualType pt = rt->getPointeeType().getCanonicalType();
      if (const auto *cat = llvm::dyn_cast<clang::ConstantArrayType>(pt)) {
        if (cat->getSize().getActiveBits() <= 64)
          return applyTrims(cat->getSize().getZExtValue());
      }
      if (const auto *srcSpan = getStdSpanSpec(pt->getAsCXXRecordDecl())) {
        if (auto ext = getStdSpanStaticExtent(srcSpan))
          return applyTrims(ext);
        return applyTrims(resolveLocalSpanSize(
            stripPointerCasts(args[1]).getDefiningOp<cir::AllocaOp>(), ctorCall,
            symbols, srcSpan, depth + 1));
      }
      if (const auto *srcRange = getFollyRangeSpec(pt->getAsCXXRecordDecl())) {
        if (auto n = resolveLocalSpanSize(
                stripPointerCasts(args[1]).getDefiningOp<cir::AllocaOp>(),
                ctorCall, symbols, srcRange, depth + 1))
          return applyTrims(n);
      }
      if (auto arrExt = getStdArrayExtent(pt->getAsCXXRecordDecl()))
        return applyTrims(arrExt);
      // Constructing a 1-byte-element `std::span` or `folly::Range` (such as
      // `std::span<const char>` or `folly::ByteRange`) from a known-length
      // `std::string_view`, `folly::StringPiece`, `std::string`, or
      // `folly::fbstring` preserves its exact character count 1:1.
      clang::QualType dstElem;
      if (const auto *sp = getStdSpanSpec(ctorMd->getParent()))
        dstElem = sp->getTemplateArgs()[0].getAsType().getCanonicalType();
      else if (const auto *rg = getFollyRangeSpec(ctorMd->getParent()))
        dstElem = rg->getTemplateArgs()[0]
                      .getAsType()
                      .getCanonicalType()
                      ->getPointeeType()
                      .getCanonicalType();
      bool isOneByteCharElem =
          !dstElem.isNull() &&
          (dstElem->isSpecificBuiltinType(clang::BuiltinType::Char_S) ||
           dstElem->isSpecificBuiltinType(clang::BuiltinType::Char_U) ||
           dstElem->isSpecificBuiltinType(clang::BuiltinType::SChar) ||
           dstElem->isSpecificBuiltinType(clang::BuiltinType::UChar));
      if (isOneByteCharElem) {
        const auto *srcRD = pt->getAsCXXRecordDecl();
        mlir::Value srcBase = stripPointerCasts(args[1]);
        if (isCharViewRecordDecl(srcRD)) {
          std::optional<ViewFacts> vf;
          if (auto gg = srcBase.getDefiningOp<cir::GetGlobalOp>())
            vf = resolveConstantGlobalStringView(gg, srcRD, symbols);
          else if (auto vslot = srcBase.getDefiningOp<cir::AllocaOp>())
            vf = resolveLocalStringViewSlot(vslot, ctorCall, symbols, ctorCall,
                                            srcRD);
          if (vf && vf->size.isExact())
            return applyTrims(vf->size.lo);
        } else if (isCharStringRecordDecl(srcRD)) {
          if (auto sslot = srcBase.getDefiningOp<cir::AllocaOp>()) {
            if (auto vf = resolveImmutableLocalStringSlot(
                    sslot, ctorCall, symbols, ctorCall,
                    /*contentsSafe=*/false);
                vf && vf->size.isExact())
              return applyTrims(vf->size.lo);
          }
        }
      }
    }
  }
  if (ctorInfo->member == StdMember::CtorOther && ctorMd->getNumParams() == 2 &&
      args.size() == 3) {
    clang::QualType p0 = ctorMd->getParamDecl(0)->getType().getCanonicalType();
    clang::QualType p1 = ctorMd->getParamDecl(1)->getType().getCanonicalType();
    if (p0->isPointerType() && p1->isPointerType()) {
      clang::QualType elemTy;
      if (const auto *sp = getStdSpanSpec(ctorMd->getParent()))
        elemTy = sp->getTemplateArgs()[0]
                     .getAsType()
                     .getCanonicalType()
                     .getUnqualifiedType();
      else if (const auto *rg = getFollyRangeSpec(ctorMd->getParent()))
        elemTy = rg->getTemplateArgs()[0]
                     .getAsType()
                     .getCanonicalType()
                     ->getPointeeType()
                     .getCanonicalType()
                     .getUnqualifiedType();
      if (!elemTy.isNull() &&
          p0->getPointeeType().getCanonicalType().getUnqualifiedType() ==
              elemTy &&
          p1->getPointeeType().getCanonicalType().getUnqualifiedType() ==
              elemTy &&
          args[1].getType() == args[2].getType()) {
        uint64_t elemBytes = 1;
        if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(args[1].getType())) {
          mlir::DataLayout dl(fn->getParentOfType<mlir::ModuleOp>());
          if (uint64_t sz = dl.getTypeSize(ptrTy.getPointee()); sz > 0)
            elemBytes = sz;
        }
        if (auto pp = resolvePointerPair(args[1], args[2],
                                         std::numeric_limits<int64_t>::max(),
                                         elemBytes))
          return applyTrims(pp->off2 - pp->off1);
      }
    }
  }
  return std::nullopt;
}

static std::optional<ViewFacts>
resolveLocalStringViewArg(mlir::Value arg, mlir::Operation *useOp,
                          clang::QualType paramTy,
                          mlir::SymbolTableCollection &symbols) {
  clang::QualType canon = paramTy.getCanonicalType();
  bool byRef = false;
  const clang::CXXRecordDecl *paramRd = nullptr;
  if (auto *rt = canon->getAs<clang::LValueReferenceType>()) {
    if (!rt->getPointeeType().isConstQualified())
      return std::nullopt;
    byRef = true;
    paramRd = rt->getPointeeType()->getAsCXXRecordDecl();
  } else {
    paramRd = canon->getAsCXXRecordDecl();
  }
  if (!isCharViewRecordDecl(paramRd))
    return std::nullopt;

  cir::AllocaOp slot;
  mlir::Operation *readOp = useOp;
  if (byRef) {
    mlir::Value base = stripPointerCasts(arg);
    if (auto gg = base.getDefiningOp<cir::GetGlobalOp>())
      return resolveConstantGlobalStringView(gg, paramRd, symbols);
    slot = base.getDefiningOp<cir::AllocaOp>();
  } else {
    if (auto subCall = arg.getDefiningOp<cir::CallOp>())
      return resolveCharViewSliceCall(subCall, paramRd, symbols, /*depth=*/0);
    auto ld = arg.getDefiningOp<cir::LoadOp>();
    if (!ld || ld.getIsVolatile() || ld.getMemOrder())
      return std::nullopt;
    readOp = ld;
    mlir::Value ldBase = stripPointerCasts(ld.getAddr());
    if (auto gg = ldBase.getDefiningOp<cir::GetGlobalOp>())
      return resolveConstantGlobalStringView(gg, paramRd, symbols);
    slot = ldBase.getDefiningOp<cir::AllocaOp>();
    if (!slot)
      return std::nullopt;
    // Step through CIRGen's by-value record-copy temporary (`cir.copy %src to
    // %tmp` followed by `%val = cir.load %tmp`).
    cir::CopyOp singleCopy;
    llvm::SmallVector<cir::LifetimeEndOp, 2> tmpEnds;
    bool onlyCopyTemp = true;
    for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
      if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
        tmpEnds.push_back(le);
        continue;
      }
      if (mlir::isa<cir::LoadOp, cir::LifetimeStartOp>(u))
        continue;
      if (auto c = mlir::dyn_cast<cir::CopyOp>(u);
          c && c.getDst() == slot.getResult() && !singleCopy) {
        singleCopy = c;
        continue;
      }
      onlyCopyTemp = false;
      break;
    }
    if (onlyCopyTemp && singleCopy) {
      if (singleCopy->getBlock() != ld->getBlock() ||
          !singleCopy->isBeforeInBlock(ld))
        return std::nullopt;
      for (cir::LifetimeEndOp le : tmpEnds)
        if (le->getBlock() == ld->getBlock() &&
            singleCopy->isBeforeInBlock(le) && le->isBeforeInBlock(ld))
          return std::nullopt;
      mlir::Value copySrc = stripPointerCasts(singleCopy.getSrc());
      if (auto gg = copySrc.getDefiningOp<cir::GetGlobalOp>())
        return resolveConstantGlobalStringView(gg, paramRd, symbols);
      slot = copySrc.getDefiningOp<cir::AllocaOp>();
      readOp = singleCopy;
    }
  }
  return resolveLocalStringViewSlot(slot, readOp, symbols, {}, paramRd);
}

} // namespace

/// Is it safe to delete `call` without breaking the exception structure?
static bool canEraseCallCleanup(cir::CallOp call) {
  if (call.getCleanup().empty())
    return true;
  // A call whose cleanup region a later call reuses must stay.
  if (auto tryOp = call->getParentOfType<cir::TryOp>()) {
    bool shared = false;
    tryOp.getTryRegion().walk([&](cir::CallOp other) {
      if (other != call && other->hasAttr("cir.share_synthetic_cleanup"))
        shared = true;
    });
    if (shared)
      return false;
  }
  return true;
}

static bool canEraseCall(cir::CallOp call) {
  if (call.getNumResults() && !call.getResult().use_empty())
    return false;
  return canEraseCallCleanup(call);
}

static void
eraseCall(cir::CallOp call,
          llvm::SmallPtrSetImpl<mlir::Operation *> *erasedOps = nullptr) {
  mlir::Operation *parent = call->getParentOp();
  mlir::Block *block = call->getBlock();
  if (erasedOps)
    erasedOps->insert(call.getOperation());
  call.erase();
  // A synthetic try left with nothing to protect goes too.
  if (auto tryOp = mlir::dyn_cast_if_present<cir::TryOp>(parent))
    if (tryOp.getSynthetic() && block == &tryOp.getTryRegion().front() &&
        block->getOperations().size() == 1 &&
        mlir::isa<cir::YieldOp>(block->front())) {
      if (erasedOps)
        tryOp.walk([&](mlir::Operation *o) { erasedOps->insert(o); });
      tryOp.erase();
    }
}

/// Uses of `object` inside exception regions are only destructor calls: an
/// exception between two points cannot observe the object's capacity.
static bool ehUsesAreOnlyDtors(mlir::Value object,
                               ContainerStateAnalysis &analysis) {
  for (mlir::Value v : analysis.valuesOf(object))
    for (mlir::Operation *user : v.getUsers()) {
      if (!ContainerStateAnalysis::isInExceptionRegion(user))
        continue;
      auto it = analysis.getStdCalls().find(user);
      if (it == analysis.getStdCalls().end() ||
          it->second.member != StdMember::Dtor)
        return false;
    }
  return true;
}

/// Does `op` (or anything nested in it) use `object` on the normal path?
/// Uses inside exception regions are the caller's to check
/// (ehUsesAreOnlyDtors).
static bool usesObject(mlir::Operation *op, mlir::Value object,
                       ContainerStateAnalysis &analysis) {
  bool uses = false;
  op->walk([&](mlir::Operation *inner) {
    if (ContainerStateAnalysis::isInExceptionRegion(inner) &&
        !ContainerStateAnalysis::isInExceptionRegion(op))
      return;
    for (mlir::Value operand : inner->getOperands())
      if (analysis.canonical(operand) == object)
        uses = true;
  });
  return uses;
}

/// A reserve(n) whose capacity no one can observe: on the only path forward
/// the object is destroyed, move-assigned, or re-reserved at least as large
/// before any other use of it.
/// When the reserve is dead because a later reserve supersedes it,
/// `superseding` is that reserve, which must then stay.
static bool isReserveDead(const StdCallInfo &info,
                          ContainerStateAnalysis &analysis, bool escaped,
                          bool knownEmpty, mlir::SymbolTableCollection &symbols,
                          WriteFreeCache &wfCache, cir::CallOp &superseding) {
  mlir::Value object = info.object;
  std::optional<uint64_t> n =
      resolveConstantInt(info.call.getArgOperands()[*info.indexOperand]);
  mlir::Value nValue = info.call.getArgOperands()[*info.indexOperand];
  // reserve(n) throws length_error when n exceeds max_size(); deleting it
  // must not drop that. n elements of at most 2^30 bytes in all are below
  // max_size() on 32-bit and 64-bit targets alike. (A failed allocation may
  // be elided like any allocation.)
  if (!n)
    return false;
  const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(info.callee));
  const auto *spec =
      md ? llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
               md->getParent())
         : nullptr;
  if (!spec || spec->getTemplateArgs().size() == 0 ||
      spec->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type)
    return false;
  clang::QualType elem = spec->getTemplateArgs()[0].getAsType();
  if (elem->isIncompleteType() || elem->isDependentType())
    return false;
  uint64_t elemSize =
      md->getASTContext().getTypeSizeInChars(elem).getQuantity();
  if (elemSize == 0 || *n > (uint64_t(1) << 30) / elemSize)
    return false;
  // A reserve that reallocates moves the elements already there: with a
  // constructor or destructor of the program's own, that runs code a
  // deletion would drop. Only an empty vector, or elements that are moved
  // as bytes, move nothing a program can see.
  if (!knownEmpty && !relocatesAsBytes(elem, md->getASTContext()))
    return false;
  bool ehSafe = ehUsesAreOnlyDtors(object, analysis);
  // The body a scan may enter: scopes, the body of a shared cleanup, and the
  // protected region of a synthetic try.
  auto enterable = [](mlir::Operation *op) -> mlir::Region * {
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(op))
      return &scope.getScopeRegion();
    if (auto cleanup = mlir::dyn_cast<cir::CleanupScopeOp>(op))
      return &cleanup.getBody();
    if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op))
      if (tryOp.getSynthetic())
        return &tryOp.getTryRegion();
    return nullptr;
  };
  mlir::Operation *next = info.call->getNextNode();
  for (unsigned steps = 0; steps < 512 && next; ++steps) {
    if (mlir::isa<cir::YieldOp>(next)) {
      mlir::Operation *parent = next->getParentOp();
      mlir::Region *region = next->getParentRegion();
      bool normalExit =
          mlir::isa<cir::IfOp>(parent) || enterable(parent) == region;
      if (!normalExit)
        return false;
      next = parent->getNextNode();
      continue;
    }
    if (mlir::Region *body = enterable(next)) {
      if (body->empty() || body->front().empty()) {
        next = next->getNextNode();
        continue;
      }
      next = &body->front().front();
      continue;
    }
    auto call = mlir::dyn_cast<cir::CallOp>(next);
    if (call) {
      auto it = analysis.getStdCalls().find(call);
      if (it != analysis.getStdCalls().end() && it->second.object == object) {
        const StdCallInfo &nextInfo = it->second;
        switch (nextInfo.member) {
        case StdMember::Dtor:
          return true;
        case StdMember::MoveAssign:
          return nextInfo.otherObject != object;
        case StdMember::Reserve: {
          mlir::Value m = call.getArgOperands()[*nextInfo.indexOperand];
          auto mc = resolveConstantInt(m);
          if (m == nValue || (n && mc && *mc >= *n)) {
            superseding = call;
            return true;
          }
          return false;
        }
        default:
          return false;
        }
      }
    }
    if (usesObject(next, object, analysis))
      return false;
    if (next->getNumRegions() && !call)
      return false;
    if (call) {
      if (call.getException() && !ehSafe)
        return false;
      // Any call may read the capacity of an escaped object through a
      // pointer it holds.
      if (escaped)
        return false;
    }
    if (mlir::isa<cir::ReturnOp, cir::BreakOp, cir::ContinueOp>(next))
      return false;
    next = next->getNextNode();
  }
  return false;
}

struct StrongOrderingValues {
  int64_t less;
  int64_t equal;
  int64_t greater;
};

/// Reads the signed 8-bit integer encodings of `std::strong_ordering::less`,
/// `equal`, and `greater` directly from Clang's AST so C++20 `operator<=>`
/// folding is ABI-exact across libstdc++ and libc++.
static std::optional<StrongOrderingValues>
extractStrongOrderingValues(const clang::FunctionDecl *fd, mlir::Type resTy) {
  auto recTy = mlir::dyn_cast<cir::RecordType>(resTy);
  if (!fd || !recTy || recTy.getMembers().size() != 1)
    return std::nullopt;
  auto fieldTy = mlir::dyn_cast<cir::IntType>(recTy.getMembers()[0]);
  if (!fieldTy || fieldTy.getWidth() != 8 || !fieldTy.isSigned())
    return std::nullopt;
  const auto *ordRD =
      fd->getReturnType().getCanonicalType()->getAsCXXRecordDecl();
  if (!ordRD || !ordRD->isInStdNamespace() || !ordRD->getIdentifier() ||
      ordRD->getName() != "strong_ordering")
    return std::nullopt;
  clang::ASTContext &astCtx = fd->getASTContext();
  auto evalMember = [&](llvm::StringRef name) -> std::optional<int64_t> {
    auto res = ordRD->lookup(&astCtx.Idents.get(name));
    if (!res.isSingleResult())
      return std::nullopt;
    const auto *vd = llvm::dyn_cast<clang::VarDecl>(res.front());
    if (!vd || !vd->isStaticDataMember())
      return std::nullopt;
    const clang::VarDecl *def = vd->getDefinition();
    const clang::APValue *ap = def ? def->evaluateValue() : vd->evaluateValue();
    if (!ap || !ap->isStruct() || ap->getStructNumFields() != 1)
      return std::nullopt;
    const clang::APValue &f0 = ap->getStructField(0);
    if (!f0.isInt())
      return std::nullopt;
    int64_t v = f0.getInt().getSExtValue();
    if (v < -128 || v > 127)
      return std::nullopt;
    return v;
  };
  auto l = evalMember("less");
  auto e = evalMember("equal");
  auto g = evalMember("greater");
  if (!l || !e || !g || *l == *e || *e == *g || *l == *g)
    return std::nullopt;
  return StrongOrderingValues{*l, *e, *g};
}

void StdContainerOptPass::runOnOperation() {
  mlir::ModuleOp module = getOperation();
  mlir::SymbolTableCollection symbols;
  WriteFreeCache wfCache;
  ParamSummaryCache paramCache;

  ContainerAnalysisOptions options;
  options.trustConstRef = trustConstRef;
  // With no list, every kind is on; with one, only the kinds it names. A
  // name that is not a kind turns nothing on.
  llvm::StringSet<> enabledKinds;
  for (const std::string &kind : rewrites) {
    if (llvm::is_contained(kRewriteKinds, kind))
      enabledKinds.insert(kind);
    else
      module.emitWarning() << "-cir-std-containers-rewrites: unknown kind '"
                           << kind << "'";
  }
  auto kindEnabled = [&](const Decision &d) {
    return rewrites.empty() || enabledKinds.contains(rewriteKind(d));
  };

  SpecializeBudget budget;
  FactSpecializer specializer(module, symbols, budget);
  // Symbol uses per function at the start, for the no-growth rule of
  // caller-driven specialization; originals it replaced are erased at the
  // end, once nothing refers to them.
  llvm::DenseMap<mlir::StringAttr, unsigned> symbolUses;
  if (auto uses = mlir::SymbolTable::getSymbolUses(&module.getBodyRegion()))
    for (const mlir::SymbolTable::SymbolUse &use : *uses)
      ++symbolUses[use.getSymbolRef().getRootReference()];
  llvm::SmallVector<cir::FuncOp> replacedOriginals;
  specializer.registerKind(makeShortStringKind());
  specializer.registerKind(makeLiteralStringKind());
  specializer.registerKind(makeSpareCapacityKind());
  mlir::MLIRContext *ctx = module.getContext();
  auto shortKind = mlir::StringAttr::get(ctx, "short");
  auto literalKind = mlir::StringAttr::get(ctx, "literal");
  auto spareKind = mlir::StringAttr::get(ctx, "spare_capacity");

  llvm::SmallVector<cir::FuncOp> functions;
  module.walk([&](cir::FuncOp fn) {
    if (!fn.isDeclaration() && !fn.getAliasee())
      functions.push_back(fn);
  });

  // Clones made for user callees are processed too, once, after the
  // function that made them: their bodies now carry folded facts.
  llvm::DenseSet<mlir::Operation *> processed;
  size_t clonesSeen = 0;
  for (size_t fi = 0; fi < functions.size(); ++fi) {
    cir::FuncOp fn = functions[fi];
    if (!processed.insert(fn).second || !fn->getBlock())
      continue;
    // Skip unmodeled control flow: there block order is not execution order.
    if (cir::findUnmodeledControlFlowOrReturnsTwice(fn))
      continue;
    ContainerStateAnalysis analysis(fn, symbols, options);
    for (auto &[op, info] : analysis.getStdCalls()) {
      if (getKind(info.family) == StdKind::String)
        count("raised.basic_string", NumRaisedString);
      else if (getKind(info.family) == StdKind::Sequence)
        count("raised.vector", NumRaisedVector);
      counts.add(("raised." + getFamilyName(info.family) + "." +
                  getMemberName(info.member))
                     .str());
    }
    // Iterator operations, and whether each one traces back to begin() or
    // end() of one container (the loop work's question).
    for (auto &[op, info] : analysis.getStdCalls()) {
      if (getKind(info.family) != StdKind::Iterator)
        continue;
      auto origin = traceIteratorOrigin(info.object, symbols);
      counts.add(origin
                     ? "iter_ops.traced." + getFamilyName(origin->family).str()
                     : std::string("iter_ops.untraced"));
    }

    llvm::SmallVector<Decision> decisions;
    llvm::SmallPtrSet<mlir::Operation *, 4> keepReserves;
    // Local unescaped `std::basic_string_view<char>` / `folly::StringPiece`
    // slots backed by a constant string literal (or default-constructed empty)
    // do not need `ContainerStateAnalysis` tracked locals to fold pure `size`,
    // `empty`, `front`/`back`/`operator[]`/`at` byte reads, `compare`, free
    // relational operators (`==`, `<`, `<=`, `>`, `>=`), prefix/suffix/
    // membership, and `find*`/`rfind` queries.
    for (auto &[op, info] : analysis.getStdCalls()) {
      auto call = mlir::cast<cir::CallOp>(op);
      bool isFollyRangeSizeOrEmpty =
          getKind(info.family) == StdKind::View &&
          (info.member == StdMember::Size || info.member == StdMember::Empty) &&
          call.getCleanup().empty() && [&]() {
            const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                getFunctionDecl(info.callee));
            return md && !md->isStatic() && md->isConst() &&
                   md->getNumParams() == 0 &&
                   getFollyRangeSpec(md->getParent()) != nullptr;
          }();
      if (ContainerStateAnalysis::isInExceptionRegion(call) ||
          !isAudited(info.family) || call.getNumResults() != 1 ||
          !call.getCleanup().empty() ||
          (call.getException() && !isFollyRangeSizeOrEmpty))
        continue;
      if (getKind(info.family) == StdKind::Fixed) {
        if (call.getArgOperands().size() != 1 ||
            (info.member != StdMember::Size &&
             info.member != StdMember::Empty &&
             info.member != StdMember::MaxSize))
          continue;
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0)
          continue;
        std::optional<uint64_t> arrExt = getStdArrayExtent(md->getParent());
        if (!arrExt)
          continue;
        if (info.member == StdMember::Empty) {
          if (mlir::isa<cir::BoolType>(call.getResult().getType()))
            decisions.push_back({Action::FoldEmpty, call, *arrExt == 0});
          continue;
        }
        auto intTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
        if (!intTy || intTy.getWidth() > 64)
          continue;
        unsigned maxBits =
            intTy.isSigned() ? intTy.getWidth() - 1 : intTy.getWidth();
        if (llvm::APInt(64, *arrExt).getActiveBits() <= maxBits)
          decisions.push_back({Action::FoldSize, call, *arrExt});
        continue;
      }
      if (getKind(info.family) != StdKind::View)
        continue;
      bool isViewRelOp = info.member == StdMember::EqualViewView ||
                         info.member == StdMember::LessViewView ||
                         info.member == StdMember::LessEqViewView ||
                         info.member == StdMember::GreaterViewView ||
                         info.member == StdMember::GreaterEqViewView ||
                         info.member == StdMember::ThreeWayViewView;
      bool isViewCStrRelOp = info.member == StdMember::EqualStrCStr ||
                             info.member == StdMember::LessStrCStr ||
                             info.member == StdMember::LessEqStrCStr ||
                             info.member == StdMember::GreaterStrCStr ||
                             info.member == StdMember::GreaterEqStrCStr ||
                             info.member == StdMember::ThreeWayStrCStr ||
                             info.member == StdMember::EqualCStrStr ||
                             info.member == StdMember::LessCStrStr ||
                             info.member == StdMember::LessEqCStrStr ||
                             info.member == StdMember::GreaterCStrStr ||
                             info.member == StdMember::GreaterEqCStrStr ||
                             info.member == StdMember::ThreeWayCStrStr;
      if (isViewRelOp || isViewCStrRelOp) {
        if (call.getArgOperands().size() != 2)
          continue;
        const clang::FunctionDecl *fd = getFunctionDecl(info.callee);
        if (!fd || fd->getNumParams() != 2)
          continue;
        bool isThreeWay = info.member == StdMember::ThreeWayViewView ||
                          info.member == StdMember::ThreeWayStrCStr ||
                          info.member == StdMember::ThreeWayCStrStr;
        std::optional<StrongOrderingValues> ordVals;
        if (isThreeWay) {
          ordVals = extractStrongOrderingValues(fd, call.getResult().getType());
          if (!ordVals)
            continue;
        } else if (!mlir::isa<cir::BoolType>(call.getResult().getType())) {
          continue;
        }
        bool isCStrLhs = info.member == StdMember::EqualCStrStr ||
                         info.member == StdMember::LessCStrStr ||
                         info.member == StdMember::LessEqCStrStr ||
                         info.member == StdMember::GreaterCStrStr ||
                         info.member == StdMember::GreaterEqCStrStr ||
                         info.member == StdMember::ThreeWayCStrStr;
        std::optional<ViewFacts> lhs, rhs;
        if (isViewRelOp) {
          lhs = resolveLocalStringViewArg(call.getArgOperands()[0], call,
                                          fd->getParamDecl(0)->getType(),
                                          symbols);
          rhs = resolveLocalStringViewArg(call.getArgOperands()[1], call,
                                          fd->getParamDecl(1)->getType(),
                                          symbols);
        } else {
          unsigned viewIdx = isCStrLhs ? 1u : 0u;
          unsigned cstrIdx = isCStrLhs ? 0u : 1u;
          auto view = resolveLocalStringViewArg(
              call.getArgOperands()[viewIdx], call,
              fd->getParamDecl(viewIdx)->getType(), symbols);
          auto lit = resolveCStringLiteral(call.getArgOperands()[cstrIdx]);
          if (view && lit) {
            ViewFacts litFacts{SizeInterval::exact(lit->size()), *lit};
            lhs = isCStrLhs ? std::move(litFacts) : std::move(*view);
            rhs = isCStrLhs ? std::move(*view) : std::move(litFacts);
          }
        }
        if (!lhs || !rhs)
          continue;
        if (isThreeWay) {
          std::optional<int> sign;
          if (lhs->contents && rhs->contents) {
            int cmp = lhs->contents->compare(*rhs->contents);
            sign = cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
          } else if (lhs->size.hi == 0 && rhs->size.hi == 0) {
            sign = 0;
          } else if (lhs->size.hi == 0 && rhs->size.lo > 0) {
            sign = -1;
          } else if (lhs->size.lo > 0 && rhs->size.hi == 0) {
            sign = 1;
          }
          if (sign) {
            int64_t enc = *sign < 0
                              ? ordVals->less
                              : (*sign > 0 ? ordVals->greater : ordVals->equal);
            decisions.push_back(
                {Action::FoldStrongOrdering, call, static_cast<uint64_t>(enc)});
          }
          continue;
        }
        std::optional<bool> res;
        if (lhs->contents && rhs->contents) {
          int cmp = lhs->contents->compare(*rhs->contents);
          switch (info.member) {
          case StdMember::EqualViewView:
          case StdMember::EqualStrCStr:
          case StdMember::EqualCStrStr:
            res = (cmp == 0);
            break;
          case StdMember::LessViewView:
          case StdMember::LessStrCStr:
          case StdMember::LessCStrStr:
            res = (cmp < 0);
            break;
          case StdMember::LessEqViewView:
          case StdMember::LessEqStrCStr:
          case StdMember::LessEqCStrStr:
            res = (cmp <= 0);
            break;
          case StdMember::GreaterViewView:
          case StdMember::GreaterStrCStr:
          case StdMember::GreaterCStrStr:
            res = (cmp > 0);
            break;
          case StdMember::GreaterEqViewView:
          case StdMember::GreaterEqStrCStr:
          case StdMember::GreaterEqCStrStr:
            res = (cmp >= 0);
            break;
          default:
            break;
          }
        } else {
          switch (info.member) {
          case StdMember::EqualViewView:
          case StdMember::EqualStrCStr:
          case StdMember::EqualCStrStr:
            if (lhs->size.hi == 0 && rhs->size.hi == 0)
              res = true;
            else if ((lhs->size.hi != SizeInterval::kInf &&
                      lhs->size.hi < rhs->size.lo) ||
                     (rhs->size.hi != SizeInterval::kInf &&
                      rhs->size.hi < lhs->size.lo))
              res = false;
            break;
          case StdMember::LessViewView:
          case StdMember::LessStrCStr:
          case StdMember::LessCStrStr:
            if (rhs->size.hi == 0)
              res = false;
            else if (lhs->size.hi == 0 && rhs->size.lo > 0)
              res = true;
            break;
          case StdMember::LessEqViewView:
          case StdMember::LessEqStrCStr:
          case StdMember::LessEqCStrStr:
            if (lhs->size.hi == 0)
              res = true;
            else if (lhs->size.lo > 0 && rhs->size.hi == 0)
              res = false;
            break;
          case StdMember::GreaterViewView:
          case StdMember::GreaterStrCStr:
          case StdMember::GreaterCStrStr:
            if (lhs->size.hi == 0)
              res = false;
            else if (lhs->size.lo > 0 && rhs->size.hi == 0)
              res = true;
            break;
          case StdMember::GreaterEqViewView:
          case StdMember::GreaterEqStrCStr:
          case StdMember::GreaterEqCStrStr:
            if (rhs->size.hi == 0)
              res = true;
            else if (lhs->size.hi == 0 && rhs->size.lo > 0)
              res = false;
            break;
          default:
            break;
          }
        }
        if (res)
          decisions.push_back({Action::FoldCompare, call, uint64_t(*res)});
        continue;
      }
      bool isCharElemAccess =
          info.member == StdMember::Front || info.member == StdMember::Back ||
          info.member == StdMember::Index || info.member == StdMember::At;
      bool isViewCompare = info.member == StdMember::CompareView ||
                           info.member == StdMember::CompareCStr ||
                           info.member == StdMember::CompareStr;
      if (info.member != StdMember::Size && info.member != StdMember::Empty &&
          info.member != StdMember::ObserveOther && !isCharElemAccess &&
          !isViewCompare)
        continue;
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      if (!md)
        continue;
      const auto *spanSpec = getStdSpanSpec(md->getParent());
      const auto *rangeSpec =
          spanSpec ? nullptr : getFollyRangeSpec(md->getParent());
      if (spanSpec || (rangeSpec && (info.member == StdMember::Size ||
                                     info.member == StdMember::Empty))) {
        if (!md->isConst() || md->getNumParams() != 0)
          continue;
        bool isSizeBytes = spanSpec && info.member == StdMember::ObserveOther &&
                           md->getIdentifier() && md->getName() == "size_bytes";
        if (info.member != StdMember::Size && info.member != StdMember::Empty &&
            !isSizeBytes)
          continue;
        std::optional<uint64_t> spanSize =
            spanSpec ? getStdSpanStaticExtent(spanSpec) : std::nullopt;
        if (!spanSize)
          spanSize = resolveLocalSpanSize(
              stripPointerCasts(info.object).getDefiningOp<cir::AllocaOp>(),
              call, symbols, md->getParent());
        if (spanSize) {
          if (info.member == StdMember::Empty) {
            if (mlir::isa<cir::BoolType>(call.getResult().getType()))
              decisions.push_back({Action::FoldEmpty, call, *spanSize == 0});
            continue;
          }
          auto retTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
          if (!retTy || !retTy.isUnsigned() ||
              (retTy.getWidth() != 32 && retTy.getWidth() != 64))
            continue;
          uint64_t maxVal = retTy.getWidth() == 32
                                ? uint64_t(std::numeric_limits<uint32_t>::max())
                                : std::numeric_limits<uint64_t>::max();
          if (info.member == StdMember::Size) {
            if (*spanSize <= maxVal)
              decisions.push_back({Action::FoldSize, call, *spanSize});
            continue;
          }
          clang::QualType elemTy = spanSpec->getTemplateArgs()[0].getAsType();
          if (elemTy.isNull() || elemTy->isIncompleteType() ||
              elemTy->isDependentType())
            continue;
          uint64_t elemBytes =
              md->getASTContext().getTypeSizeInChars(elemTy).getQuantity();
          if (elemBytes == 0 || *spanSize <= maxVal / elemBytes)
            decisions.push_back(
                {Action::FoldSize, call, *spanSize * elemBytes});
          continue;
        }
        if (spanSpec)
          continue;
      }
      if (!isCharViewRecordDecl(md->getParent()))
        continue;
      if (!md->isConst() && !isCharElemAccess)
        continue;
      mlir::Value objBase = stripPointerCasts(info.object);
      std::optional<ViewFacts> vf;
      if (auto gg = objBase.getDefiningOp<cir::GetGlobalOp>())
        vf = resolveConstantGlobalStringView(gg, md->getParent(), symbols);
      else
        vf = resolveLocalStringViewSlot(objBase.getDefiningOp<cir::AllocaOp>(),
                                        call, symbols, {}, md->getParent());
      if (!vf)
        continue;
      if (info.member == StdMember::Size) {
        if (auto retTy =
                mlir::dyn_cast<cir::IntType>(call.getResult().getType());
            retTy && retTy.isUnsigned() &&
            (retTy.getWidth() == 32 || retTy.getWidth() == 64) &&
            vf->size.isExact()) {
          uint64_t maxVal = retTy.getWidth() == 32
                                ? uint64_t(std::numeric_limits<uint32_t>::max())
                                : std::numeric_limits<uint64_t>::max();
          if (vf->size.lo <= maxVal)
            decisions.push_back({Action::FoldSize, call, vf->size.lo});
        }
        continue;
      }
      if (info.member == StdMember::Empty) {
        if (mlir::isa<cir::BoolType>(call.getResult().getType()) &&
            (vf->size.hi == 0 || vf->size.lo > 0))
          decisions.push_back({Action::FoldEmpty, call, vf->size.hi == 0});
        continue;
      }
      if (isCharElemAccess) {
        if (!vf->contents)
          continue;
        auto ptrTy =
            mlir::dyn_cast<cir::PointerType>(call.getResult().getType());
        auto elemTy = ptrTy ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                            : cir::IntType();
        if (!elemTy || elemTy.getWidth() != 8)
          continue;
        std::optional<uint8_t> byteVal;
        if (info.member == StdMember::Front && !vf->contents->empty()) {
          byteVal = static_cast<uint8_t>(vf->contents->front());
        } else if (info.member == StdMember::Back && !vf->contents->empty()) {
          byteVal = static_cast<uint8_t>(vf->contents->back());
        } else if ((info.member == StdMember::Index ||
                    info.member == StdMember::At) &&
                   info.indexOperand &&
                   *info.indexOperand < call.getArgOperands().size()) {
          // Strict `< size()` for views (never guaranteed NUL-terminated).
          if (auto k =
                  resolveConstantInt(call.getArgOperands()[*info.indexOperand]);
              k && *k < vf->contents->size())
            byteVal = static_cast<uint8_t>((*vf->contents)[*k]);
        }
        if (byteVal) {
          bool loadsOnly = true;
          for (mlir::Operation *u : cir::nonDebugUsers(call.getResult())) {
            auto ld = mlir::dyn_cast<cir::LoadOp>(u);
            if (!ld || ld.getAddr() != call.getResult() ||
                ld.getType() != elemTy || ld.getIsVolatile() ||
                ld.getMemOrder() || ld->getBlock() != call->getBlock() ||
                !call->isBeforeInBlock(ld)) {
              loadsOnly = false;
              break;
            }
            for (auto it = std::next(mlir::Block::iterator(call));
                 it != call->getBlock()->end() && &*it != ld.getOperation();
                 ++it) {
              mlir::Operation *mid = &*it;
              if (cir::isDebugOp(mid) ||
                  mlir::isa<cir::ConstantOp, cir::CastOp, cir::LifetimeStartOp,
                            cir::LifetimeEndOp>(mid))
                continue;
              if (auto otherLd = mlir::dyn_cast<cir::LoadOp>(mid);
                  otherLd && otherLd.getAddr() == call.getResult() &&
                  !otherLd.getIsVolatile() && !otherLd.getMemOrder())
                continue;
              loadsOnly = false;
              break;
            }
            if (!loadsOnly)
              break;
          }
          if (loadsOnly)
            decisions.push_back({Action::FoldCharRead, call, *byteVal});
        }
        continue;
      }
      if (!md->getIdentifier())
        continue;
      llvm::StringRef name = md->getName();
      if (isViewCompare ||
          (info.member == StdMember::ObserveOther && name == "compare")) {
        auto intTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
        if (!intTy || !intTy.isSigned() || intTy.getWidth() < 16 ||
            md->getNumParams() != 1 || call.getArgOperands().size() != 2)
          continue;
        auto isConstZero = [](mlir::Value v) {
          auto c = v.getDefiningOp<cir::ConstantOp>();
          if (!c)
            return false;
          auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
          return ia && ia.getValue().isZero();
        };
        auto onlySignTested = [&](mlir::Value res) {
          for (mlir::Operation *u : cir::nonDebugUsers(res)) {
            if (auto cast = mlir::dyn_cast<cir::CastOp>(u)) {
              if (cast.getKind() == cir::CastKind::int_to_bool)
                continue;
              return false;
            }
            if (auto cmpOp = mlir::dyn_cast<cir::CmpOp>(u)) {
              if ((cmpOp.getLhs() == res && isConstZero(cmpOp.getRhs())) ||
                  (cmpOp.getRhs() == res && isConstZero(cmpOp.getLhs())))
                continue;
              return false;
            }
            return false;
          }
          return true;
        };
        clang::QualType p0 = md->getParamDecl(0)->getType();
        auto *pt = p0.getCanonicalType()->getAs<clang::PointerType>();
        bool p0IsCStr = pt && pt->getPointeeType()->isCharType() &&
                        pt->getPointeeType().isConstQualified();
        std::optional<std::string> rhs;
        std::optional<SizeInterval> rhsSize;
        if (p0IsCStr) {
          rhs = resolveCStringLiteral(call.getArgOperands()[1]);
          if (rhs)
            rhsSize = SizeInterval::exact(rhs->size());
        } else if (auto vr = resolveLocalStringViewArg(call.getArgOperands()[1],
                                                       call, p0, symbols)) {
          rhs = vr->contents;
          rhsSize = vr->size;
        }
        std::optional<int64_t> norm;
        if (vf->contents && rhs) {
          int cmp = vf->contents->compare(*rhs);
          if (cmp == 0 || onlySignTested(call.getResult()))
            norm = cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
        } else if (rhsSize) {
          if (vf->size.hi == 0 && rhsSize->hi == 0)
            norm = 0;
          else if (vf->size.hi == 0 && rhsSize->lo > 0 &&
                   onlySignTested(call.getResult()))
            norm = -1;
          else if (vf->size.lo > 0 && rhsSize->hi == 0 &&
                   onlySignTested(call.getResult()))
            norm = 1;
        }
        if (norm)
          decisions.push_back(
              {Action::FoldCompareInt, call, static_cast<uint64_t>(*norm)});
        continue;
      }
      bool isStartsWith = name == "starts_with" || name == "startsWith";
      bool isEndsWith = name == "ends_with" || name == "endsWith";
      bool isBoolQuery = isStartsWith || isEndsWith || name == "contains";
      bool isSearchQuery = name == "find" || name == "rfind" ||
                           name == "find_first_of" ||
                           name == "find_first_not_of" ||
                           name == "find_last_of" || name == "find_last_not_of";
      if (!isBoolQuery && !isSearchQuery)
        continue;
      if (md->getNumParams() < 1 ||
          call.getArgOperands().size() != md->getNumParams() + 1)
        continue;
      clang::QualType p0 = md->getParamDecl(0)->getType();
      auto isConstCharRef = [](clang::QualType ty) {
        auto *rt = ty.getCanonicalType()->getAs<clang::LValueReferenceType>();
        return rt && rt->getPointeeType().isConstQualified() &&
               rt->getPointeeType()->isCharType();
      };
      auto isConstCharPtr = [](clang::QualType ty) {
        auto *pt = ty.getCanonicalType()->getAs<clang::PointerType>();
        return pt && pt->getPointeeType()->isCharType() &&
               pt->getPointeeType().isConstQualified();
      };
      auto constByte = [](mlir::Value v) -> std::optional<char> {
        auto c = v.getDefiningOp<cir::ConstantOp>();
        if (!c)
          return std::nullopt;
        auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
        auto ty = mlir::dyn_cast<cir::IntType>(c.getType());
        if (!ia || !ty || ty.getWidth() != 8)
          return std::nullopt;
        return static_cast<char>(ia.getValue().getZExtValue());
      };
      auto resolveConstChar = [&](mlir::Value v) -> std::optional<char> {
        if (p0->isCharType())
          return constByte(v);
        if (!isConstCharRef(p0))
          return std::nullopt;
        mlir::Value base = stripPointerCasts(v);
        if (auto cslot = base.getDefiningOp<cir::AllocaOp>()) {
          cir::StoreOp singleStore;
          llvm::SmallVector<cir::LifetimeEndOp, 2> cslotEnds;
          for (mlir::Operation *u : cir::nonDebugUsers(cslot.getResult())) {
            if (u == call.getOperation() || mlir::isa<cir::LifetimeStartOp>(u))
              continue;
            if (auto le = mlir::dyn_cast<cir::LifetimeEndOp>(u)) {
              cslotEnds.push_back(le);
              continue;
            }
            if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
              if (ld.getAddr() != cslot.getResult() || ld.getIsVolatile() ||
                  ld.getMemOrder())
                return std::nullopt;
              continue;
            }
            if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
              if (st.getAddr() != cslot.getResult() || st.getIsVolatile() ||
                  st.getMemOrder() || singleStore)
                return std::nullopt;
              singleStore = st;
              continue;
            }
            return std::nullopt;
          }
          if (!singleStore || singleStore->getBlock() != call->getBlock() ||
              !singleStore->isBeforeInBlock(call))
            return std::nullopt;
          for (cir::LifetimeEndOp le : cslotEnds)
            if (le->getBlock() == call->getBlock() &&
                singleStore->isBeforeInBlock(le) && le->isBeforeInBlock(call))
              return std::nullopt;
          return constByte(singleStore.getValue());
        }
        if (auto gg = base.getDefiningOp<cir::GetGlobalOp>()) {
          auto g = symbols.lookupNearestSymbolFrom<cir::GlobalOp>(
              call, gg.getNameAttr());
          if (!g || !g.getConstant() || g.getTlsModel() ||
              !g.getInitialValue() || !g.getCtorRegion().empty() ||
              !g.getDtorRegion().empty())
            return std::nullopt;
          auto lnk = g.getLinkage();
          bool nonInterposable =
              lnk == cir::GlobalLinkageKind::InternalLinkage ||
              lnk == cir::GlobalLinkageKind::PrivateLinkage ||
              (g.getDsoLocal() &&
               (lnk == cir::GlobalLinkageKind::ExternalLinkage ||
                lnk == cir::GlobalLinkageKind::LinkOnceODRLinkage ||
                lnk == cir::GlobalLinkageKind::WeakODRLinkage));
          if (!nonInterposable)
            return std::nullopt;
          auto ia = mlir::dyn_cast<cir::IntAttr>(*g.getInitialValue());
          auto ty =
              ia ? mlir::dyn_cast<cir::IntType>(ia.getType()) : cir::IntType();
          if (!ia || !ty || ty.getWidth() != 8)
            return std::nullopt;
          return static_cast<char>(ia.getValue().getZExtValue());
        }
        return std::nullopt;
      };
      if (isBoolQuery) {
        if (md->getNumParams() != 1 ||
            !mlir::isa<cir::BoolType>(call.getResult().getType()))
          continue;
        std::optional<bool> res;
        if (p0->isCharType() || isConstCharRef(p0)) {
          if (vf->size.hi == 0) {
            res = false;
          } else if (vf->contents) {
            if (std::optional<char> ch =
                    resolveConstChar(call.getArgOperands()[1])) {
              const std::string &s = *vf->contents;
              if (isStartsWith)
                res = !s.empty() && s.front() == *ch;
              else if (isEndsWith)
                res = !s.empty() && s.back() == *ch;
              else
                res = s.find(*ch) != std::string::npos;
            }
          }
        } else {
          std::optional<std::string> pat;
          std::optional<SizeInterval> patSize;
          if (isConstCharPtr(p0)) {
            pat = resolveCStringLiteral(call.getArgOperands()[1]);
            if (pat)
              patSize = SizeInterval::exact(pat->size());
          } else if (auto rhs = resolveLocalStringViewArg(
                         call.getArgOperands()[1], call, p0, symbols)) {
            pat = rhs->contents;
            patSize = rhs->size;
          }
          if (patSize && patSize->hi != SizeInterval::kInf &&
              patSize->hi == 0) {
            res = true;
          } else if (patSize && vf->size.hi != SizeInterval::kInf &&
                     vf->size.hi < patSize->lo) {
            res = false;
          } else if (pat && vf->contents) {
            const std::string &s = *vf->contents;
            if (isStartsWith)
              res = s.size() >= pat->size() &&
                    s.compare(0, pat->size(), *pat) == 0;
            else if (isEndsWith)
              res = s.size() >= pat->size() &&
                    s.compare(s.size() - pat->size(), pat->size(), *pat) == 0;
            else
              res = s.find(*pat) != std::string::npos;
          }
        }
        if (res)
          decisions.push_back({Action::FoldCompare, call, uint64_t(*res)});
        continue;
      }
      // `find` / `rfind` / `find_first_of` / `find_first_not_of` /
      // `find_last_of` / `find_last_not_of` on literal-backed char views
      // (1-arg `folly::Range` default-pos overloads, 2-arg `(pat, pos)`, and
      // 3-arg `(cstr, pos, count)`).
      auto retTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
      if (!retTy || !retTy.isUnsigned() ||
          (retTy.getWidth() != 32 && retTy.getWidth() != 64) || !vf->contents)
        continue;
      unsigned nParams = md->getNumParams();
      if (nParams > 3 ||
          (nParams >= 2 &&
           !md->getParamDecl(1)->getType()->isUnsignedIntegerType()) ||
          (nParams == 3 &&
           !md->getParamDecl(2)->getType()->isUnsignedIntegerType()))
        continue;
      bool posIsNpos = false;
      uint64_t posU64 = 0;
      if (nParams == 1) {
        posIsNpos = name == "rfind" || name == "find_last_of" ||
                    name == "find_last_not_of";
      } else {
        auto posC = call.getArgOperands()[2].getDefiningOp<cir::ConstantOp>();
        auto posAttr = posC ? mlir::dyn_cast<cir::IntAttr>(posC.getValue())
                            : cir::IntAttr();
        auto posTy = posC ? mlir::dyn_cast<cir::IntType>(posC.getType())
                          : cir::IntType();
        if (!posAttr || !posTy || !posTy.isUnsigned() || posTy.getWidth() > 64)
          continue;
        posIsNpos = posAttr.getValue().isAllOnes();
        posU64 = posAttr.getValue().getZExtValue();
      }
      size_t pos = posIsNpos ? std::string::npos : static_cast<size_t>(posU64);
      const std::string &s = *vf->contents;
      auto runCharSearch = [&](char ch) -> size_t {
        if (name == "find")
          return s.find(ch, pos);
        if (name == "rfind")
          return s.rfind(ch, pos);
        if (name == "find_first_of")
          return s.find_first_of(ch, pos);
        if (name == "find_first_not_of")
          return s.find_first_not_of(ch, pos);
        if (name == "find_last_of")
          return s.find_last_of(ch, pos);
        return s.find_last_not_of(ch, pos);
      };
      auto runStrSearch = [&](const std::string &pat) -> size_t {
        if (name == "find")
          return s.find(pat, pos);
        if (name == "rfind")
          return s.rfind(pat, pos);
        if (name == "find_first_of")
          return s.find_first_of(pat, pos);
        if (name == "find_first_not_of")
          return s.find_first_not_of(pat, pos);
        if (name == "find_last_of")
          return s.find_last_of(pat, pos);
        return s.find_last_not_of(pat, pos);
      };
      std::optional<uint64_t> idx;
      bool idxIsNpos = false;
      auto setFromSizeT = [&](size_t v) {
        if (v == std::string::npos)
          idxIsNpos = true;
        else
          idx = uint64_t(v);
      };
      if (nParams <= 2 && (p0->isCharType() || isConstCharRef(p0))) {
        if (std::optional<char> ch = resolveConstChar(call.getArgOperands()[1]))
          setFromSizeT(runCharSearch(*ch));
      } else if (isConstCharPtr(p0)) {
        if (std::optional<std::string> pat =
                resolveCStringLiteral(call.getArgOperands()[1])) {
          if (nParams <= 2) {
            setFromSizeT(runStrSearch(*pat));
          } else if (auto cnt = resolveConstantInt(call.getArgOperands()[3]);
                     cnt && *cnt <= pat->size()) {
            setFromSizeT(runStrSearch(pat->substr(0, *cnt)));
          }
        }
      } else if (nParams <= 2) {
        if (auto rhs = resolveLocalStringViewArg(call.getArgOperands()[1], call,
                                                 p0, symbols);
            rhs && rhs->contents)
          setFromSizeT(runStrSearch(*rhs->contents));
      }
      uint64_t maxValid = retTy.getWidth() == 32
                              ? uint64_t(std::numeric_limits<uint32_t>::max())
                              : std::numeric_limits<uint64_t>::max();
      if (idxIsNpos)
        decisions.push_back({Action::FoldSearchUInt, call,
                             std::numeric_limits<uint64_t>::max()});
      else if (idx && *idx < maxValid)
        decisions.push_back({Action::FoldSearchUInt, call, *idx});
    }
    // The rewrites below read the dataflow facts of tracked locals; the loop
    // rewrite after them also works without any.
    if (analysis.isValid()) {
      for (const TrackedObject &t : analysis.getTrackedObjects()) {
        if (getKind(t.record.family) == StdKind::String)
          count("tracked.basic_string", NumTrackedString);
        else
          count("tracked.vector", NumTrackedVector);
      }

      // What tracked objects escape to: calls the analysis could not see
      // through (declarations, indirect calls, and definitions whose body
      // writes or keeps the object).
      for (const TrackedObject &t : analysis.getTrackedObjects()) {
        std::string fam = getFamilyName(t.record.family).str();
        for (mlir::Value v : analysis.valuesOf(t.alloca))
          for (mlir::OpOperand &use : v.getUses()) {
            auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner());
            if (!call || analysis.getStdCalls().count(call) ||
                isIdentityCall(call, symbols))
              continue;
            unsigned operand = use.getOperandNumber();
            if (call.isIndirect()) {
              if (operand == 0)
                continue;
              operand -= 1;
            }
            cir::FuncOp callee =
                call.isIndirect()
                    ? cir::FuncOp()
                    : symbols.lookupNearestSymbolFrom<cir::FuncOp>(
                          call, call.getCalleeAttr());
            cir::FuncOp body = callee ? resolveAlias(callee, symbols) : callee;
            if (body && isReadOnlyNoCaptureOperand(body, operand, symbols,
                                                   wfCache, paramCache))
              continue;
            std::string dest;
            if (!callee) {
              mlir::Operation *def = call.getIndirectCall().getDefiningOp();
              while (def && mlir::isa<cir::LoadOp, cir::CastOp>(def) &&
                     def->getNumOperands())
                def = def->getOperand(0).getDefiningOp();
              dest = def && def->getName().getStringRef().contains("vtable")
                         ? "virtual"
                         : "pointer";
            } else {
              dest = body ? "defined" : "declared";
            }
            counts.add("escape." + fam + "." + dest);
          }
      }

      for (auto &[op, info] : analysis.getStdCalls()) {
        cir::CallOp call = info.call;
        // Observers whose bodies are verified write-free are pure, whatever
        // object they read.
        if (markObserversPure && isVerifiedObserver(info, symbols, wfCache) &&
            call.getSideEffect() == cir::SideEffect::All)
          decisions.push_back({Action::MarkPure, call});

        const TrackedObject *t = analysis.lookupTracked(info.object);
        if (!t || ContainerStateAnalysis::isInExceptionRegion(call))
          continue;
        ContainerFacts f = analysis.getFactsBefore(call, info.object);
        bool isString = getKind(t->record.family) == StdKind::String;
        std::string fam = getFamilyName(t->record.family).str();

        LLVM_DEBUG({
          llvm::dbgs() << "site " << getMemberName(info.member) << " size=["
                       << f.size.lo << ","
                       << (f.size.hi == SizeInterval::kInf
                               ? std::string("inf")
                               : std::to_string(f.size.hi))
                       << "] cap>=" << f.capacityLowerBound
                       << " rep=" << int(f.rep) << " esc=" << f.escaped
                       << " at " << call.getLoc() << "\n";
        });
        count("facts.sites." + fam, NumFactSites);
        if (f.size.isExact())
          count("facts.exact_size." + fam, NumFactExactSize);
        else if (f.size.hi != SizeInterval::kInf)
          count("facts.bounded_size." + fam, NumFactBoundedSize);
        if (f.rep == StringRep::Short)
          count("facts.short." + fam, NumFactShort);
        if (f.rep == StringRep::Long)
          count("facts.long." + fam, NumFactLong);
        if (f.contents)
          count("facts.contents." + fam, NumFactContents);
        if (!isString && (f.capacityLowerBound || f.capacitySymbol))
          count("facts.capacity." + fam, NumFactCapacity);
        if (!f.escaped)
          count("facts.not_escaped." + fam, NumFactNotEscaped);

        // Why the facts are what they are: what constructed the object, and
        // what its destructor call sees.
        if (getTraits(info.family, info.member).constructs)
          counts.add("construct." + fam + "." +
                     getMemberName(info.member).str());
        if (info.member == StdMember::Dtor) {
          const char *why = f.rep == StringRep::Short  ? "short"
                            : f.rep == StringRep::Long ? "long"
                            : f.escaped                ? "unknown_escaped"
                                                       : "unknown_local";
          counts.add("dtor_site." + fam + "." + why);
        }

        switch (info.member) {
        case StdMember::Size:
          if (f.size.isExact() && call.getNumResults() &&
              mlir::isa<cir::IntType>(call.getResult().getType()))
            decisions.push_back({Action::FoldSize, call, f.size.lo});
          else if (f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        case StdMember::Empty:
          if (f.size.lo > 0 || f.size.hi == 0)
            decisions.push_back({Action::FoldEmpty, call, f.size.hi == 0});
          else if (f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        case StdMember::EqualStrStr:
        case StdMember::EqualStrCStr:
        case StdMember::EqualCStrStr:
        case StdMember::LessStrStr:
        case StdMember::LessStrCStr:
        case StdMember::LessCStrStr:
        case StdMember::LessEqStrStr:
        case StdMember::LessEqStrCStr:
        case StdMember::LessEqCStrStr:
        case StdMember::GreaterStrStr:
        case StdMember::GreaterStrCStr:
        case StdMember::GreaterCStrStr:
        case StdMember::GreaterEqStrStr:
        case StdMember::GreaterEqStrCStr:
        case StdMember::GreaterEqCStrStr: {
          bool isStrStr = info.member == StdMember::EqualStrStr ||
                          info.member == StdMember::LessStrStr ||
                          info.member == StdMember::LessEqStrStr ||
                          info.member == StdMember::GreaterStrStr ||
                          info.member == StdMember::GreaterEqStrStr;
          bool isCStrLhs = info.member == StdMember::EqualCStrStr ||
                           info.member == StdMember::LessCStrStr ||
                           info.member == StdMember::LessEqCStrStr ||
                           info.member == StdMember::GreaterCStrStr ||
                           info.member == StdMember::GreaterEqCStrStr;
          bool folded = false;
          if (f.contents) {
            std::optional<std::string> rhs;
            if (isStrStr) {
              if (analysis.lookupTracked(info.otherObject))
                rhs = analysis.getFactsBefore(call, info.otherObject).contents;
            } else if (info.cstrOperand) {
              rhs = resolveCStringLiteral(
                  call.getArgOperands()[*info.cstrOperand]);
            }
            if (rhs && call.getNumResults() == 1 &&
                mlir::isa<cir::BoolType>(call.getResult().getType())) {
              const std::string &lhsStr = isCStrLhs ? *rhs : *f.contents;
              const std::string &rhsStr = isCStrLhs ? *f.contents : *rhs;
              bool res = false;
              switch (info.member) {
              case StdMember::EqualStrStr:
              case StdMember::EqualStrCStr:
              case StdMember::EqualCStrStr:
                res = (lhsStr == rhsStr);
                break;
              case StdMember::LessStrStr:
              case StdMember::LessStrCStr:
              case StdMember::LessCStrStr:
                res = (lhsStr < rhsStr);
                break;
              case StdMember::LessEqStrStr:
              case StdMember::LessEqStrCStr:
              case StdMember::LessEqCStrStr:
                res = (lhsStr <= rhsStr);
                break;
              case StdMember::GreaterStrStr:
              case StdMember::GreaterStrCStr:
              case StdMember::GreaterCStrStr:
                res = (lhsStr > rhsStr);
                break;
              case StdMember::GreaterEqStrStr:
              case StdMember::GreaterEqStrCStr:
              case StdMember::GreaterEqCStrStr:
                res = (lhsStr >= rhsStr);
                break;
              default:
                llvm_unreachable("unexpected string comparison member");
              }
              decisions.push_back({Action::FoldCompare, call, uint64_t(res)});
              folded = true;
            }
          }
          if (!folded && isAudited(info.family) &&
              getKind(info.family) == StdKind::String && !call.getException() &&
              call.getCleanup().empty() && call.getNumResults() == 1 &&
              mlir::isa<cir::BoolType>(call.getResult().getType())) {
            std::optional<SizeInterval> rhsSize;
            if (isStrStr) {
              if (analysis.lookupTracked(info.otherObject))
                rhsSize = analysis.getFactsBefore(call, info.otherObject).size;
            } else if (info.cstrOperand) {
              if (auto lit = resolveCStringLiteral(
                      call.getArgOperands()[*info.cstrOperand]))
                rhsSize = SizeInterval::exact(lit->size());
            }
            if (rhsSize) {
              SizeInterval ls = isCStrLhs ? *rhsSize : f.size;
              SizeInterval rs = isCStrLhs ? f.size : *rhsSize;
              std::optional<bool> res;
              switch (info.member) {
              case StdMember::EqualStrStr:
              case StdMember::EqualStrCStr:
              case StdMember::EqualCStrStr:
                if (ls.hi == 0 && rs.hi == 0)
                  res = true;
                else if (ls.hi < rs.lo || rs.hi < ls.lo)
                  res = false;
                break;
              case StdMember::LessStrStr:
              case StdMember::LessStrCStr:
              case StdMember::LessCStrStr:
                if (rs.hi == 0)
                  res = false;
                else if (ls.hi == 0 && rs.lo > 0)
                  res = true;
                break;
              case StdMember::LessEqStrStr:
              case StdMember::LessEqStrCStr:
              case StdMember::LessEqCStrStr:
                if (ls.hi == 0)
                  res = true;
                else if (ls.lo > 0 && rs.hi == 0)
                  res = false;
                break;
              case StdMember::GreaterStrStr:
              case StdMember::GreaterStrCStr:
              case StdMember::GreaterCStrStr:
                if (ls.hi == 0)
                  res = false;
                else if (ls.lo > 0 && rs.hi == 0)
                  res = true;
                break;
              case StdMember::GreaterEqStrStr:
              case StdMember::GreaterEqStrCStr:
              case StdMember::GreaterEqCStrStr:
                if (rs.hi == 0)
                  res = true;
                else if (ls.hi == 0 && rs.lo > 0)
                  res = false;
                break;
              default:
                break;
              }
              if (res) {
                decisions.push_back(
                    {Action::FoldCompare, call, uint64_t(*res)});
                folded = true;
              }
            }
          }
          if (!folded && f.rep == StringRep::Short) {
            if (isCStrLhs) {
              if (call.getArgOperands().size() >= 2 &&
                  analysis.canonical(call.getArgOperands()[1]) == info.object)
                decisions.push_back(
                    {Action::SpecializeCopy, call, 0, f.escaped});
            } else if (call.getArgOperands().size() >= 1 &&
                       analysis.canonical(call.getArgOperands()[0]) ==
                           info.object) {
              decisions.push_back(
                  {Action::SpecializeAccess, call, 0, f.escaped});
            }
          }
          break;
        }
        case StdMember::ThreeWayStrStr:
        case StdMember::ThreeWayStrCStr:
        case StdMember::ThreeWayCStrStr: {
          bool isStrStr = info.member == StdMember::ThreeWayStrStr;
          bool isCStrLhs = info.member == StdMember::ThreeWayCStrStr;
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String && !call.getException() &&
              call.getCleanup().empty() && call.getNumResults() == 1) {
            if (auto ordVals = extractStrongOrderingValues(
                    getFunctionDecl(info.callee), call.getResult().getType())) {
              std::optional<int> sign;
              if (f.contents) {
                std::optional<std::string> rhs;
                if (isStrStr) {
                  if (analysis.lookupTracked(info.otherObject))
                    rhs = analysis.getFactsBefore(call, info.otherObject)
                              .contents;
                } else if (info.cstrOperand) {
                  rhs = resolveCStringLiteral(
                      call.getArgOperands()[*info.cstrOperand]);
                }
                if (rhs) {
                  const std::string &lhsStr = isCStrLhs ? *rhs : *f.contents;
                  const std::string &rhsStr = isCStrLhs ? *f.contents : *rhs;
                  int cmp = lhsStr.compare(rhsStr);
                  sign = cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
                }
              }
              if (!sign) {
                std::optional<SizeInterval> rhsSize;
                if (isStrStr) {
                  if (analysis.lookupTracked(info.otherObject))
                    rhsSize =
                        analysis.getFactsBefore(call, info.otherObject).size;
                } else if (info.cstrOperand) {
                  if (auto lit = resolveCStringLiteral(
                          call.getArgOperands()[*info.cstrOperand]))
                    rhsSize = SizeInterval::exact(lit->size());
                }
                if (rhsSize) {
                  SizeInterval ls = isCStrLhs ? *rhsSize : f.size;
                  SizeInterval rs = isCStrLhs ? f.size : *rhsSize;
                  if (ls.hi == 0 && rs.hi == 0)
                    sign = 0;
                  else if (ls.hi == 0 && rs.lo > 0)
                    sign = -1;
                  else if (ls.lo > 0 && rs.hi == 0)
                    sign = 1;
                }
              }
              if (sign) {
                int64_t enc =
                    *sign < 0 ? ordVals->less
                              : (*sign > 0 ? ordVals->greater : ordVals->equal);
                decisions.push_back({Action::FoldStrongOrdering, call,
                                     static_cast<uint64_t>(enc)});
              }
            }
          }
          break;
        }
        case StdMember::Dtor:
          if (f.rep == StringRep::Short)
            decisions.push_back(
                {Action::ElideOrSpecializeDtor, call, 0, f.escaped});
          break;
        case StdMember::Index:
        case StdMember::Front:
        case StdMember::Back: {
          bool folded = false;
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String && f.contents &&
              call.getNumResults() == 1 && !call.getException() &&
              call.getCleanup().empty() && !call.getResult().use_empty()) {
            auto ptrTy =
                mlir::dyn_cast<cir::PointerType>(call.getResult().getType());
            auto elemTy = ptrTy
                              ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                              : cir::IntType();
            if (elemTy && elemTy.getWidth() == 8) {
              std::optional<uint8_t> byteVal;
              if (info.member == StdMember::Front && !f.contents->empty()) {
                byteVal = static_cast<uint8_t>(f.contents->front());
              } else if (info.member == StdMember::Back &&
                         !f.contents->empty()) {
                byteVal = static_cast<uint8_t>(f.contents->back());
              } else if (info.member == StdMember::Index && info.indexOperand &&
                         *info.indexOperand < call.getArgOperands().size()) {
                if (auto k = resolveConstantInt(
                        call.getArgOperands()[*info.indexOperand]);
                    k && *k <= f.contents->size())
                  byteVal = (*k == f.contents->size())
                                ? uint8_t(0)
                                : static_cast<uint8_t>((*f.contents)[*k]);
              }
              if (byteVal) {
                // Every use must be an immediate non-volatile/non-atomic load
                // in the same block with no intervening writes or calls
                // (prevents stale reads if a retained reference is read after a
                // mutation).
                bool loadsOnly = true;
                for (mlir::Operation *u : call.getResult().getUsers()) {
                  auto ld = mlir::dyn_cast<cir::LoadOp>(u);
                  if (!ld || ld.getAddr() != call.getResult() ||
                      ld.getType() != elemTy || ld.getIsVolatile() ||
                      ld.getMemOrder() || ld->getBlock() != call->getBlock() ||
                      !call->isBeforeInBlock(ld)) {
                    loadsOnly = false;
                    break;
                  }
                  for (mlir::Operation *mid = call->getNextNode();
                       mid && mid != ld.getOperation();
                       mid = mid->getNextNode()) {
                    if (mlir::isa<cir::ConstantOp, cir::CastOp,
                                  cir::LifetimeStartOp, cir::LifetimeEndOp>(
                            mid))
                      continue;
                    if (auto otherLd = mlir::dyn_cast<cir::LoadOp>(mid);
                        otherLd && otherLd.getAddr() == call.getResult() &&
                        !otherLd.getIsVolatile() && !otherLd.getMemOrder())
                      continue;
                    loadsOnly = false;
                    break;
                  }
                  if (!loadsOnly)
                    break;
                }
                if (loadsOnly) {
                  decisions.push_back({Action::FoldCharRead, call, *byteVal});
                  folded = true;
                }
              }
            }
          }
          if (!folded && f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        }
        case StdMember::Data: {
          bool folded = false;
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String && f.contents &&
              call.getNumResults() == 1 && !call.getException() &&
              call.getCleanup().empty() &&
              !cir::hasNoNonDebugUses(call.getResult())) {
            auto ptrTy =
                mlir::dyn_cast<cir::PointerType>(call.getResult().getType());
            auto elemTy = ptrTy
                              ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                              : cir::IntType();
            if (elemTy && elemTy.getWidth() == 8) {
              auto pureBetween = [&](mlir::Operation *target) {
                if (target->getBlock() != call->getBlock() ||
                    !call->isBeforeInBlock(target))
                  return false;
                for (mlir::Operation *mid = cir::nextNonDebugOp(call);
                     mid && mid != target; mid = cir::nextNonDebugOp(mid)) {
                  if (mlir::isa<cir::ConstantOp, cir::CastOp, cir::PtrStrideOp,
                                cir::LifetimeStartOp, cir::LifetimeEndOp>(mid))
                    continue;
                  if (auto otherLd = mlir::dyn_cast<cir::LoadOp>(mid);
                      otherLd && !otherLd.getIsVolatile() &&
                      !otherLd.getMemOrder()) {
                    mlir::Value a = otherLd.getAddr();
                    if (a == call.getResult())
                      continue;
                    if (auto ps = a.getDefiningOp<cir::PtrStrideOp>();
                        ps && ps.getBase() == call.getResult())
                      continue;
                  }
                  return false;
                }
                return true;
              };
              bool ok = true;
              llvm::SmallVector<std::pair<cir::LoadOp, uint8_t>, 4> loads;
              llvm::SmallVector<cir::PtrStrideOp, 4> strides;
              for (mlir::Operation *u : cir::nonDebugUsers(call.getResult())) {
                if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
                  if (ld.getAddr() != call.getResult() ||
                      ld.getType() != elemTy || ld.getIsVolatile() ||
                      ld.getMemOrder() || !pureBetween(ld)) {
                    ok = false;
                    break;
                  }
                  uint8_t byteVal =
                      f.contents->empty()
                          ? uint8_t(0)
                          : static_cast<uint8_t>((*f.contents)[0]);
                  loads.push_back({ld, byteVal});
                  continue;
                }
                auto ps = mlir::dyn_cast<cir::PtrStrideOp>(u);
                if (!ps || ps.getBase() != call.getResult() ||
                    ps->getBlock() != call->getBlock() ||
                    !call->isBeforeInBlock(ps)) {
                  ok = false;
                  break;
                }
                auto idxConst = ps.getStride().getDefiningOp<cir::ConstantOp>();
                auto idxAttr =
                    idxConst ? mlir::dyn_cast<cir::IntAttr>(idxConst.getValue())
                             : cir::IntAttr();
                auto idxTy =
                    idxAttr ? mlir::dyn_cast<cir::IntType>(idxAttr.getType())
                            : cir::IntType();
                if (!idxAttr || !idxTy || idxTy.getWidth() > 64 ||
                    (idxTy.isSigned() && idxAttr.getSInt() < 0)) {
                  ok = false;
                  break;
                }
                uint64_t k = idxTy.isSigned()
                                 ? static_cast<uint64_t>(idxAttr.getSInt())
                                 : idxAttr.getUInt();
                if (k > f.contents->size()) {
                  ok = false;
                  break;
                }
                uint8_t byteVal = (k == f.contents->size())
                                      ? uint8_t(0)
                                      : static_cast<uint8_t>((*f.contents)[k]);
                for (mlir::Operation *su : cir::nonDebugUsers(ps.getResult())) {
                  auto ld = mlir::dyn_cast<cir::LoadOp>(su);
                  if (!ld || ld.getAddr() != ps.getResult() ||
                      ld.getType() != elemTy || ld.getIsVolatile() ||
                      ld.getMemOrder() || !ps->isBeforeInBlock(ld) ||
                      !pureBetween(ld)) {
                    ok = false;
                    break;
                  }
                  loads.push_back({ld, byteVal});
                }
                if (!ok)
                  break;
                strides.push_back(ps);
              }
              if (ok && !loads.empty()) {
                Decision dec;
                dec.action = Action::FoldDataCharReads;
                dec.call = call;
                dec.dataLoads = std::move(loads);
                dec.dataStrides = std::move(strides);
                decisions.push_back(std::move(dec));
                folded = true;
              }
            }
          }
          if (!folded && f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        }
        case StdMember::Begin:
        case StdMember::End:
        case StdMember::Capacity:
        case StdMember::ToView:
          if (f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        case StdMember::CompareStr:
        case StdMember::CompareCStr:
        case StdMember::CompareView: {
          bool folded = false;
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String &&
              call.getNumResults() == 1 && !call.getException() &&
              call.getCleanup().empty()) {
            auto intTy =
                mlir::dyn_cast<cir::IntType>(call.getResult().getType());
            if (intTy && intTy.isSigned() && intTy.getWidth() >= 16) {
              auto isConstZero = [](mlir::Value v) {
                auto c = v.getDefiningOp<cir::ConstantOp>();
                if (!c)
                  return false;
                auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
                return ia && ia.getValue().isZero();
              };
              auto onlySignTested = [&](mlir::Value res) {
                for (mlir::Operation *u : res.getUsers()) {
                  if (auto cast = mlir::dyn_cast<cir::CastOp>(u)) {
                    if (cast.getKind() == cir::CastKind::int_to_bool)
                      continue;
                    return false;
                  }
                  if (auto cmpOp = mlir::dyn_cast<cir::CmpOp>(u)) {
                    if ((cmpOp.getLhs() == res &&
                         isConstZero(cmpOp.getRhs())) ||
                        (cmpOp.getRhs() == res && isConstZero(cmpOp.getLhs())))
                      continue;
                    return false;
                  }
                  return false;
                }
                return true;
              };
              std::optional<ViewFacts> viewRhs;
              if (info.member == StdMember::CompareView &&
                  call.getArgOperands().size() == 2) {
                if (const auto *md =
                        llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                            getFunctionDecl(info.callee));
                    md && md->getNumParams() == 1)
                  viewRhs = resolveLocalStringViewArg(
                      call.getArgOperands()[1], call,
                      md->getParamDecl(0)->getType(), symbols);
              }
              if (f.contents) {
                std::optional<std::string> rhs;
                if (info.member == StdMember::CompareStr) {
                  if (analysis.lookupTracked(info.otherObject))
                    rhs = analysis.getFactsBefore(call, info.otherObject)
                              .contents;
                } else if (info.member == StdMember::CompareView) {
                  if (viewRhs)
                    rhs = viewRhs->contents;
                } else if (info.cstrOperand) {
                  rhs = resolveCStringLiteral(
                      call.getArgOperands()[*info.cstrOperand]);
                }
                if (rhs) {
                  int cmp = f.contents->compare(*rhs);
                  // Equal strings always return exact 0 on every stdlib. For
                  // unequal strings, stdlibs differ in return magnitude
                  // (`memcmp` vs `-1`/`+1`), so fold to `-1`/`+1` only when
                  // every user tests solely the sign against 0 (`cmp == 0`, `<
                  // 0`, `!= 0`, etc. or `int_to_bool`).
                  if (cmp == 0 || onlySignTested(call.getResult())) {
                    int64_t norm = cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
                    decisions.push_back({Action::FoldCompareInt, call,
                                         static_cast<uint64_t>(norm)});
                    folded = true;
                  }
                }
              }
              if (!folded) {
                std::optional<SizeInterval> rhsSize;
                if (info.member == StdMember::CompareStr) {
                  if (analysis.lookupTracked(info.otherObject))
                    rhsSize =
                        analysis.getFactsBefore(call, info.otherObject).size;
                } else if (info.member == StdMember::CompareView) {
                  if (viewRhs)
                    rhsSize = viewRhs->size;
                } else if (info.cstrOperand) {
                  if (auto lit = resolveCStringLiteral(
                          call.getArgOperands()[*info.cstrOperand]))
                    rhsSize = SizeInterval::exact(lit->size());
                }
                if (rhsSize) {
                  std::optional<int64_t> norm;
                  if (f.size.hi == 0 && rhsSize->hi == 0)
                    norm = 0;
                  else if (f.size.hi == 0 && rhsSize->lo > 0 &&
                           onlySignTested(call.getResult()))
                    norm = -1;
                  else if (f.size.lo > 0 && rhsSize->hi == 0 &&
                           onlySignTested(call.getResult()))
                    norm = 1;
                  if (norm) {
                    decisions.push_back({Action::FoldCompareInt, call,
                                         static_cast<uint64_t>(*norm)});
                    folded = true;
                  }
                }
              }
            }
          }
          if (!folded && f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        }
        case StdMember::CompareSub: {
          bool folded = false;
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String && f.contents &&
              call.getNumResults() == 1 && !call.getException() &&
              call.getCleanup().empty()) {
            auto intTy =
                mlir::dyn_cast<cir::IntType>(call.getResult().getType());
            const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                getFunctionDecl(info.callee));
            if (intTy && intTy.isSigned() && intTy.getWidth() >= 16 && md &&
                md->isConst() && md->getIdentifier() &&
                md->getName() == "compare") {
              auto constU64 = [](mlir::Value v) -> std::optional<uint64_t> {
                auto c = v.getDefiningOp<cir::ConstantOp>();
                if (!c)
                  return std::nullopt;
                auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
                auto ty = mlir::dyn_cast<cir::IntType>(c.getType());
                if (!ia || !ty || ty.getWidth() > 64 ||
                    (ty.isSigned() && ia.getSInt() < 0))
                  return std::nullopt;
                return ty.isSigned() ? static_cast<uint64_t>(ia.getSInt())
                                     : ia.getUInt();
              };
              auto isConstZero = [](mlir::Value v) {
                auto c = v.getDefiningOp<cir::ConstantOp>();
                if (!c)
                  return false;
                auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
                return ia && ia.getValue().isZero();
              };
              auto onlySignTested = [&](mlir::Value res) {
                for (mlir::Operation *u : cir::nonDebugUsers(res)) {
                  if (auto cast = mlir::dyn_cast<cir::CastOp>(u)) {
                    if (cast.getKind() == cir::CastKind::int_to_bool)
                      continue;
                    return false;
                  }
                  if (auto cmpOp = mlir::dyn_cast<cir::CmpOp>(u)) {
                    if ((cmpOp.getLhs() == res &&
                         isConstZero(cmpOp.getRhs())) ||
                        (cmpOp.getRhs() == res && isConstZero(cmpOp.getLhs())))
                      continue;
                    return false;
                  }
                  return false;
                }
                return true;
              };
              auto isConstCharPtr = [](clang::QualType t) {
                auto *pt = t.getCanonicalType()->getAs<clang::PointerType>();
                return pt && pt->getPointeeType()->isCharType() &&
                       pt->getPointeeType().isConstQualified();
              };
              auto isSameStringRef = [&](clang::QualType t) {
                const auto *ref =
                    t.getCanonicalType()->getAs<clang::LValueReferenceType>();
                if (!ref || !ref->getPointeeType().isConstQualified())
                  return false;
                const auto *rd = ref->getPointeeType()->getAsCXXRecordDecl();
                return rd && rd->getCanonicalDecl() ==
                                 md->getParent()->getCanonicalDecl();
              };
              unsigned nArgs = call.getArgOperands().size();
              unsigned nParams = md->getNumParams();
              if (nArgs == nParams + 1 && nParams >= 3 && nParams <= 5 &&
                  md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
                  md->getParamDecl(1)->getType()->isUnsignedIntegerType()) {
                std::optional<uint64_t> pos1 =
                    constU64(call.getArgOperands()[1]);
                std::optional<uint64_t> n1 = constU64(call.getArgOperands()[2]);
                if (pos1 && n1 && *pos1 <= f.contents->size()) {
                  size_t p1 = static_cast<size_t>(*pos1);
                  size_t len1 = static_cast<size_t>(
                      std::min<uint64_t>(*n1, f.contents->size() - p1));
                  std::optional<int> cmp;
                  clang::QualType p2 = md->getParamDecl(2)->getType();
                  if (nParams == 3 && isConstCharPtr(p2)) {
                    if (auto rhs =
                            resolveCStringLiteral(call.getArgOperands()[3]))
                      cmp = f.contents->compare(p1, len1, *rhs);
                  } else if (nParams == 4 && isConstCharPtr(p2) &&
                             md->getParamDecl(3)
                                 ->getType()
                                 ->isUnsignedIntegerType()) {
                    auto rhs = resolveCStringLiteral(call.getArgOperands()[3]);
                    auto n2 = constU64(call.getArgOperands()[4]);
                    if (rhs && n2 && *n2 <= rhs->size())
                      cmp = f.contents->compare(p1, len1, rhs->data(),
                                                static_cast<size_t>(*n2));
                  } else if (nParams == 3 && isSameStringRef(p2)) {
                    mlir::Value other =
                        analysis.canonical(call.getArgOperands()[3]);
                    if (analysis.lookupTracked(other))
                      if (const auto &of = analysis.getFactsBefore(call, other);
                          of.contents)
                        cmp = f.contents->compare(p1, len1, *of.contents);
                  } else if (nParams == 5 && isSameStringRef(p2) &&
                             md->getParamDecl(3)
                                 ->getType()
                                 ->isUnsignedIntegerType() &&
                             md->getParamDecl(4)
                                 ->getType()
                                 ->isUnsignedIntegerType()) {
                    mlir::Value other =
                        analysis.canonical(call.getArgOperands()[3]);
                    auto pos2 = constU64(call.getArgOperands()[4]);
                    auto n2 = constU64(call.getArgOperands()[5]);
                    if (pos2 && n2 && analysis.lookupTracked(other)) {
                      const auto &of = analysis.getFactsBefore(call, other);
                      if (of.contents && *pos2 <= of.contents->size()) {
                        size_t p2i = static_cast<size_t>(*pos2);
                        size_t len2 = static_cast<size_t>(
                            std::min<uint64_t>(*n2, of.contents->size() - p2i));
                        cmp = f.contents->compare(p1, len1, *of.contents, p2i,
                                                  len2);
                      }
                    }
                  }
                  if (cmp && (*cmp == 0 || onlySignTested(call.getResult()))) {
                    int64_t norm = *cmp < 0 ? -1 : (*cmp > 0 ? 1 : 0);
                    decisions.push_back({Action::FoldCompareInt, call,
                                         static_cast<uint64_t>(norm)});
                    folded = true;
                  }
                }
              }
            }
          }
          if (!folded && f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        }
        case StdMember::ObserveOther: {
          bool folded = false;
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String &&
              call.getNumResults() == 1 && !call.getException() &&
              call.getCleanup().empty()) {
            const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
                getFunctionDecl(info.callee));
            if (md && md->isConst() && md->getIdentifier()) {
              llvm::StringRef name = md->getName();
              auto isConstCharPtr = [](clang::QualType t) {
                auto *pt = t.getCanonicalType()->getAs<clang::PointerType>();
                return pt && pt->getPointeeType()->isCharType() &&
                       pt->getPointeeType().isConstQualified();
              };
              auto constByte = [](mlir::Value v) -> std::optional<char> {
                auto c = v.getDefiningOp<cir::ConstantOp>();
                if (!c)
                  return std::nullopt;
                auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
                auto ty = mlir::dyn_cast<cir::IntType>(c.getType());
                if (!ia || !ty || ty.getWidth() != 8)
                  return std::nullopt;
                return static_cast<char>(ia.getValue().getZExtValue());
              };
              // Fold `starts_with`, `ends_with`, and `contains` (`char` or
              // `const char *`) on known contents OR size-interval bounds
              // (empty string, empty needle `""`, or `size.hi <
              // needle.size()`).
              if ((name == "starts_with" || name == "ends_with" ||
                   name == "contains") &&
                  md->getNumParams() == 1 &&
                  call.getArgOperands().size() == 2 &&
                  mlir::isa<cir::BoolType>(call.getResult().getType())) {
                clang::QualType p0 = md->getParamDecl(0)->getType();
                if (p0->isCharType()) {
                  if (f.size.hi == 0) {
                    decisions.push_back({Action::FoldCompare, call, 0});
                    folded = true;
                  } else if (f.contents) {
                    if (std::optional<char> ch =
                            constByte(call.getArgOperands()[1])) {
                      const std::string &s = *f.contents;
                      bool res = false;
                      if (name == "starts_with")
                        res = !s.empty() && s.front() == *ch;
                      else if (name == "ends_with")
                        res = !s.empty() && s.back() == *ch;
                      else
                        res = s.find(*ch) != std::string::npos;
                      decisions.push_back(
                          {Action::FoldCompare, call, uint64_t(res)});
                      folded = true;
                    }
                  }
                } else {
                  std::optional<std::string> pat;
                  std::optional<SizeInterval> patSize;
                  if (isConstCharPtr(p0)) {
                    pat = resolveCStringLiteral(call.getArgOperands()[1]);
                    if (pat)
                      patSize = SizeInterval::exact(pat->size());
                  } else if (auto vf = resolveLocalStringViewArg(
                                 call.getArgOperands()[1], call, p0, symbols)) {
                    pat = vf->contents;
                    patSize = vf->size;
                  }
                  std::optional<bool> res;
                  if (patSize && patSize->hi != SizeInterval::kInf &&
                      patSize->hi == 0) {
                    res = true;
                  } else if (patSize && f.size.hi != SizeInterval::kInf &&
                             f.size.hi < patSize->lo) {
                    res = false;
                  } else if (pat && f.contents) {
                    const std::string &s = *f.contents;
                    if (name == "starts_with")
                      res = s.size() >= pat->size() &&
                            s.compare(0, pat->size(), *pat) == 0;
                    else if (name == "ends_with")
                      res = s.size() >= pat->size() &&
                            s.compare(s.size() - pat->size(), pat->size(),
                                      *pat) == 0;
                    else
                      res = s.find(*pat) != std::string::npos;
                  }
                  if (res) {
                    decisions.push_back(
                        {Action::FoldCompare, call, uint64_t(*res)});
                    folded = true;
                  }
                }
              } else if (
                  (name == "find" || name == "rfind" ||
                   name == "find_first_of" || name == "find_first_not_of" ||
                   name == "find_last_of" || name == "find_last_not_of") &&
                  ((md->getNumParams() == 2 &&
                    call.getArgOperands().size() == 3 &&
                    md->getParamDecl(1)->getType()->isUnsignedIntegerType()) ||
                   (md->getNumParams() == 3 &&
                    call.getArgOperands().size() == 4 &&
                    md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
                    md->getParamDecl(2)->getType()->isUnsignedIntegerType()))) {
                auto retTy =
                    mlir::dyn_cast<cir::IntType>(call.getResult().getType());
                if (retTy && retTy.isUnsigned() &&
                    (retTy.getWidth() == 32 || retTy.getWidth() == 64)) {
                  auto posC =
                      call.getArgOperands()[2].getDefiningOp<cir::ConstantOp>();
                  auto posAttr =
                      posC ? mlir::dyn_cast<cir::IntAttr>(posC.getValue())
                           : cir::IntAttr();
                  auto posTy =
                      posC ? mlir::dyn_cast<cir::IntType>(posC.getType())
                           : cir::IntType();
                  if (posAttr && posTy && posTy.isUnsigned() &&
                      posTy.getWidth() <= 64) {
                    bool posIsNpos = posAttr.getValue().isAllOnes();
                    uint64_t posU64 = posAttr.getValue().getZExtValue();
                    size_t pos = posIsNpos ? std::string::npos
                                           : static_cast<size_t>(posU64);
                    clang::QualType p0 = md->getParamDecl(0)->getType();
                    std::optional<uint64_t> idx;
                    bool idxIsNpos = false;
                    auto setFromSizeT = [&](size_t v) {
                      if (v == std::string::npos)
                        idxIsNpos = true;
                      else
                        idx = uint64_t(v);
                    };
                    if (f.contents) {
                      const std::string &s = *f.contents;
                      auto runCharSearch = [&](char ch) -> size_t {
                        if (name == "find")
                          return s.find(ch, pos);
                        if (name == "rfind")
                          return s.rfind(ch, pos);
                        if (name == "find_first_of")
                          return s.find_first_of(ch, pos);
                        if (name == "find_first_not_of")
                          return s.find_first_not_of(ch, pos);
                        if (name == "find_last_of")
                          return s.find_last_of(ch, pos);
                        return s.find_last_not_of(ch, pos);
                      };
                      auto runStrSearch =
                          [&](const std::string &pat) -> size_t {
                        if (name == "find")
                          return s.find(pat, pos);
                        if (name == "rfind")
                          return s.rfind(pat, pos);
                        if (name == "find_first_of")
                          return s.find_first_of(pat, pos);
                        if (name == "find_first_not_of")
                          return s.find_first_not_of(pat, pos);
                        if (name == "find_last_of")
                          return s.find_last_of(pat, pos);
                        return s.find_last_not_of(pat, pos);
                      };
                      if (md->getNumParams() == 2 && p0->isCharType()) {
                        if (std::optional<char> ch =
                                constByte(call.getArgOperands()[1]))
                          setFromSizeT(runCharSearch(*ch));
                      } else if (isConstCharPtr(p0)) {
                        if (std::optional<std::string> pat =
                                resolveCStringLiteral(
                                    call.getArgOperands()[1])) {
                          if (md->getNumParams() == 2) {
                            setFromSizeT(runStrSearch(*pat));
                          } else if (auto cnt = resolveConstantInt(
                                         call.getArgOperands()[3]);
                                     cnt && *cnt <= pat->size()) {
                            setFromSizeT(runStrSearch(pat->substr(0, *cnt)));
                          }
                        }
                      } else if (md->getNumParams() == 2) {
                        if (auto vf = resolveLocalStringViewArg(
                                call.getArgOperands()[1], call, p0, symbols);
                            vf && vf->contents) {
                          setFromSizeT(runStrSearch(*vf->contents));
                        } else {
                          auto *rt = p0.getCanonicalType()
                                         ->getAs<clang::LValueReferenceType>();
                          if (rt && rt->getPointeeType().isConstQualified() &&
                              rt->getPointeeType()->getAsCXXRecordDecl() ==
                                  md->getParent()) {
                            mlir::Value other =
                                analysis.canonical(call.getArgOperands()[1]);
                            if (analysis.lookupTracked(other))
                              if (const auto &rhs =
                                      analysis.getFactsBefore(call, other)
                                          .contents)
                                setFromSizeT(runStrSearch(*rhs));
                          }
                        }
                      }
                    } else {
                      // Size-interval folds when `s`'s contents are unknown.
                      // For `const char *` overloads, require a resolved
                      // literal so null pointers (which throw in
                      // `folly::fbstring`) or bad buffers are never folded.
                      bool isCharSearch =
                          md->getNumParams() == 2 && p0->isCharType();
                      std::optional<SizeInterval> patSize;
                      if (isCharSearch) {
                        patSize = SizeInterval::exact(1);
                      } else if (isConstCharPtr(p0)) {
                        if (std::optional<std::string> pat =
                                resolveCStringLiteral(
                                    call.getArgOperands()[1])) {
                          if (md->getNumParams() == 2) {
                            patSize = SizeInterval::exact(pat->size());
                          } else if (auto cnt = resolveConstantInt(
                                         call.getArgOperands()[3]);
                                     cnt && *cnt <= pat->size()) {
                            patSize = SizeInterval::exact(*cnt);
                          }
                        }
                      } else if (md->getNumParams() == 2) {
                        if (auto vf = resolveLocalStringViewArg(
                                call.getArgOperands()[1], call, p0, symbols)) {
                          patSize = vf->size;
                        } else {
                          auto *rt = p0.getCanonicalType()
                                         ->getAs<clang::LValueReferenceType>();
                          if (rt && rt->getPointeeType().isConstQualified() &&
                              rt->getPointeeType()->getAsCXXRecordDecl() ==
                                  md->getParent()) {
                            mlir::Value other =
                                analysis.canonical(call.getArgOperands()[1]);
                            if (analysis.lookupTracked(other))
                              patSize =
                                  analysis.getFactsBefore(call, other).size;
                          }
                        }
                      }
                      if (patSize) {
                        bool sBounded = f.size.hi != SizeInterval::kInf;
                        uint64_t sMin = f.size.lo;
                        uint64_t sMax = f.size.hi;
                        uint64_t pMin = patSize->lo;
                        uint64_t pMax = patSize->hi;
                        bool patEmpty =
                            patSize->hi != SizeInterval::kInf && pMax == 0;
                        if (name == "find") {
                          if (patEmpty) {
                            if (!posIsNpos && posU64 <= sMin)
                              idx = posU64;
                            else if (sBounded && (posIsNpos || posU64 > sMax))
                              idxIsNpos = true;
                          } else if (sBounded && (posIsNpos || posU64 > sMax ||
                                                  pMin > sMax - posU64)) {
                            idxIsNpos = true;
                          }
                        } else if (name == "rfind") {
                          if (patEmpty) {
                            if (!posIsNpos && posU64 <= sMin)
                              idx = posU64;
                            else if (sBounded && sMin == sMax)
                              idx = posIsNpos ? sMin : std::min(posU64, sMin);
                          } else if (sBounded && pMin > sMax) {
                            idxIsNpos = true;
                          }
                        } else if (name == "find_first_of") {
                          if (patEmpty ||
                              (sBounded &&
                               (sMax == 0 || posIsNpos || posU64 >= sMax)))
                            idxIsNpos = true;
                        } else if (name == "find_last_of") {
                          if (patEmpty || (sBounded && sMax == 0))
                            idxIsNpos = true;
                        } else if (name == "find_first_not_of") {
                          if (sBounded &&
                              (sMax == 0 || posIsNpos || posU64 >= sMax))
                            idxIsNpos = true;
                          else if (patEmpty && !posIsNpos && posU64 < sMin)
                            idx = posU64;
                        } else if (name == "find_last_not_of") {
                          if (sBounded && sMax == 0)
                            idxIsNpos = true;
                          else if (patEmpty && sMin >= 1) {
                            if (!posIsNpos && posU64 < sMin)
                              idx = posU64;
                            else if (sBounded && sMin == sMax)
                              idx = (posIsNpos || posU64 >= sMin) ? (sMin - 1)
                                                                  : posU64;
                          }
                        }
                      }
                    }
                    uint64_t maxValid =
                        retTy.getWidth() == 32
                            ? uint64_t(std::numeric_limits<uint32_t>::max())
                            : std::numeric_limits<uint64_t>::max();
                    if (idxIsNpos) {
                      decisions.push_back(
                          {Action::FoldSearchUInt, call,
                           std::numeric_limits<uint64_t>::max()});
                      folded = true;
                    } else if (idx && *idx < maxValid) {
                      decisions.push_back({Action::FoldSearchUInt, call, *idx});
                      folded = true;
                    }
                  }
                }
              }
            }
          }
          if (!folded && f.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeAccess, call, 0, f.escaped});
          break;
        }
        case StdMember::Clear: {
          // On an audited sequence or non-COW string already proven empty,
          // `clear()` destroys zero elements and leaves capacity unchanged.
          // Require `!f.bufferExposed` and `tierRule != TierRule::None` for
          // strings so COW strings (`folly::basic_fbstring`) stay untouched
          // even under `-fno-exceptions` and exposed `data()` still restores
          // NUL.
          StdKind kind = getKind(info.family);
          auto *model = getModel(info.family);
          if (isAudited(info.family) &&
              (kind == StdKind::Sequence ||
               (kind == StdKind::String && !f.bufferExposed && model &&
                model->tierRule(info.family) != TierRule::None)) &&
              f.size.hi == 0 && call.getNumResults() == 0 &&
              !call.getException() && call.getCleanup().empty())
            decisions.push_back({Action::DeleteEmptyClear, call});
          break;
        }
        case StdMember::ShrinkToFit: {
          // On an audited non-COW SSO string already inline
          // (`StringRep::Short`), `shrink_to_fit()` (and GCC 0-arg `reserve()`)
          // has no heap buffer to shrink and returns immediately without side
          // effects.
          auto *model = getModel(info.family);
          if (isAudited(info.family) &&
              getKind(info.family) == StdKind::String && model &&
              model->tierRule(info.family) == TierRule::SizeThreshold &&
              f.rep == StringRep::Short && call.getNumResults() == 0 &&
              !call.getException() && call.getCleanup().empty())
            decisions.push_back({Action::DeleteNoopShrinkToFit, call});
          break;
        }
        case StdMember::Resize: {
          // On an audited sequence or non-COW string whose exact size already
          // equals the requested constant `n`, `resize(n)` / `resize(n, val)`
          // allocates, constructs, and destroys nothing.
          StdKind kind = getKind(info.family);
          auto *model = getModel(info.family);
          if (isAudited(info.family) &&
              (kind == StdKind::Sequence ||
               (kind == StdKind::String && !f.bufferExposed && model &&
                model->tierRule(info.family) != TierRule::None)) &&
              f.size.lo == f.size.hi && f.size.lo != SizeInterval::kInf &&
              info.indexOperand &&
              *info.indexOperand < call.getArgOperands().size() &&
              call.getNumResults() == 0 && !call.getException() &&
              call.getCleanup().empty()) {
            if (auto n = resolveConstantInt(
                    call.getArgOperands()[*info.indexOperand]);
                n && *n == f.size.lo)
              decisions.push_back({Action::DeleteNoopResize, call});
          }
          break;
        }
        case StdMember::Reserve: {
          mlir::Value nValue = call.getArgOperands()[*info.indexOperand];
          auto n = resolveConstantInt(nValue);
          bool covered = (n && *n <= f.capacityLowerBound) ||
                         (f.capacitySymbol && f.capacitySymbol == nValue);
          // A reserve that supersedes one deleted as dead gives the capacity
          // the analysis credits to both: it stays.
          cir::CallOp superseding;
          if (covered && !keepReserves.contains(call)) {
            decisions.push_back({Action::DeleteReserveCovered, call});
          } else if (!isString && !keepReserves.contains(call) &&
                     isReserveDead(info, analysis, f.escaped, f.size.hi == 0,
                                   symbols, wfCache, superseding)) {
            decisions.push_back({Action::DeleteReserveDead, call});
            if (superseding)
              keepReserves.insert(superseding);
          }
          break;
        }
        case StdMember::AppendCStr:
        case StdMember::AppendStr:
        case StdMember::AppendOther: {
          // `s.append("")` / `s += ""` / `s.append(empty)` / `s.append(0, ch)`
          // / `s.append(nonnull_lit, 0)` is a guaranteed non-throwing no-op
          // returning `*this` on audited non-COW strings.
          StdKind kind = getKind(info.family);
          auto *model = getModel(info.family);
          auto args = call.getArgOperands();
          bool retOk = call.getNumResults() == 0 ||
                       (call.getNumResults() == 1 && !args.empty() &&
                        call.getResult().getType() == args[0].getType());
          if (kind == StdKind::String && isAudited(info.family) &&
              !f.bufferExposed && model &&
              model->tierRule(info.family) != TierRule::None && retOk) {
            bool isEmptyAppend = false;
            if (info.member == StdMember::AppendCStr && args.size() == 2 &&
                info.cstrOperand && *info.cstrOperand < args.size()) {
              if (auto lit = resolveCStringLiteral(args[*info.cstrOperand]);
                  lit && lit->empty())
                isEmptyAppend = true;
            } else if (info.member == StdMember::AppendStr &&
                       args.size() == 2 && info.otherObject &&
                       analysis.lookupTracked(info.otherObject)) {
              ContainerFacts other =
                  analysis.getFactsBefore(call, info.otherObject);
              if (other.size.lo == 0 && other.size.hi == 0)
                isEmptyAppend = true;
            } else if (info.member == StdMember::AppendOther &&
                       args.size() == 3) {
              auto isCharPtr = [](mlir::Type t) {
                auto pt = mlir::dyn_cast<cir::PointerType>(t);
                auto it = pt ? mlir::dyn_cast<cir::IntType>(pt.getPointee())
                             : cir::IntType();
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
              if (isSizeInt(args[1].getType()) &&
                  isCharInt(args[2].getType())) {
                if (auto n = resolveConstantInt(args[1]); n && *n == 0)
                  isEmptyAppend = true;
              } else if (isCharPtr(args[1].getType()) &&
                         isSizeInt(args[2].getType())) {
                if (auto n = resolveConstantInt(args[2]);
                    n && *n == 0 && resolveCStringLiteral(args[1]))
                  isEmptyAppend = true;
              }
            }
            if (isEmptyAppend)
              decisions.push_back({Action::DeleteNoopAppend, call});
          }
          break;
        }
        case StdMember::Erase: {
          // Indexed `basic_string::erase` with proven `pos <= size()` and zero
          // erased chars (`count == 0`, or `pos == size()`, or `erase()` on
          // empty string) is a guaranteed non-throwing no-op returning `*this`.
          StdKind kind = getKind(info.family);
          auto *model = getModel(info.family);
          auto args = call.getArgOperands();
          bool retOk = call.getNumResults() == 0 ||
                       (call.getNumResults() == 1 && !args.empty() &&
                        call.getResult().getType() == args[0].getType());
          if (kind == StdKind::String && isAudited(info.family) &&
              !f.bufferExposed && model &&
              model->tierRule(info.family) != TierRule::None && retOk) {
            bool isNoopErase = false;
            if (args.size() == 1) {
              isNoopErase = (f.size.hi == 0);
            } else if (args.size() == 2 &&
                       mlir::isa<cir::IntType>(args[1].getType())) {
              if (auto pos = resolveConstantInt(args[1]);
                  pos && f.size.lo == f.size.hi &&
                  f.size.lo != SizeInterval::kInf && *pos == f.size.lo)
                isNoopErase = true;
            } else if (args.size() == 3 &&
                       mlir::isa<cir::IntType>(args[1].getType()) &&
                       mlir::isa<cir::IntType>(args[2].getType())) {
              auto pos = resolveConstantInt(args[1]);
              auto cnt = resolveConstantInt(args[2]);
              if (pos && cnt && *pos <= f.size.lo && *cnt == 0)
                isNoopErase = true;
              else if (pos && f.size.lo == f.size.hi &&
                       f.size.lo != SizeInterval::kInf && *pos == f.size.lo)
                isNoopErase = true;
            }
            if (isNoopErase)
              decisions.push_back({Action::DeleteNoopErase, call});
          }
          break;
        }
        case StdMember::PushBack:
        case StdMember::EmplaceBack:
        case StdMember::AppendChar:
          if (canNoGrowAppend(info.family) && f.size.hi != SizeInterval::kInf &&
              f.capacityLowerBound > f.size.hi)
            decisions.push_back({Action::NoGrowPush, call, 0, f.escaped});
          break;
        default:
          break;
        }
        // The source of a copy or move constructor.
        if ((info.member == StdMember::CtorCopy ||
             info.member == StdMember::CtorMove) &&
            info.otherObject && info.otherObject != info.object &&
            call.getArgOperands().size() >= 2 &&
            analysis.canonical(call.getArgOperands()[1]) == info.otherObject &&
            analysis.lookupTracked(info.otherObject)) {
          ContainerFacts src = analysis.getFactsBefore(call, info.otherObject);
          if (src.rep == StringRep::Short)
            decisions.push_back({Action::SpecializeCopy, call, 0, src.escaped});
        }
      }
      // A copy or move whose destination is not tracked (a field, a return
      // value, a temporary handed on) still benefits when its source is.
      for (auto &[op, info] : analysis.getStdCalls()) {
        if ((info.member != StdMember::CtorCopy &&
             info.member != StdMember::CtorMove) ||
            analysis.lookupTracked(info.object) || !info.otherObject ||
            info.otherObject == info.object ||
            info.call.getArgOperands().size() < 2 ||
            analysis.canonical(info.call.getArgOperands()[1]) !=
                info.otherObject ||
            !analysis.lookupTracked(info.otherObject) ||
            ContainerStateAnalysis::isInExceptionRegion(info.call))
          continue;
        ContainerFacts src =
            analysis.getFactsBefore(info.call, info.otherObject);
        if (src.rep == StringRep::Short)
          decisions.push_back(
              {Action::SpecializeCopy, info.call, 0, src.escaped});
      }
    }

    // A loop that appends to a tracked vector exactly once per iteration,
    // entered with the vector at a known size s and a capacity of at least
    // s plus the loop's trip count: every push_back in it has room.
    // LoopAnalysis recognizes a loop with a break or continue of its own
    // only in place, and appendsPerIteration finds no append in it; a jump
    // of an inner loop or switch cannot skip an append that runs in every
    // iteration. The straight-line checks below (opsBetween) hold with jumps
    // that only leave their loop or switch, through cleanup scope bodies
    // too: the cleanups such a jump runs are inline before it.
    if (!hasUnmodeledControlFlowForContainers(fn) &&
        !fn.getFunctionBody().empty() && !analysis.getStdCalls().empty()) {
      mlir::DataLayout dataLayout(module);
      cir::loopopt::LoopAnalysis loops(fn, dataLayout);
      // Loops whose counter only feeds push_back(counter) are recognized
      // in place; this rewrite changes no loop structure.
      loops.allowInPlace = true;
      loops.recognizeAll();
      // Region-local proof for a vector that is not a tracked local (a
      // parameter, a member, ...): from a reserve on it to the end of the
      // loop, nothing may write it but the loop's one append. Its size at
      // the reserve must be known: 0 after a clear() or default construction
      // with nothing writing in between, or the reserve is of size() + m.
      // A source container's size() read before a reserve() stays equal at the
      // loop when nothing between them mutates the source AND either nothing
      // writes outside locals or the source is a non-escaped tracked local
      // distinct from the destination (so replaceable ::operator new in
      // dst.reserve(src.size()) cannot reach src).
      auto sourceUnchangedBetween =
          [&](cir::CallOp sizeCall, mlir::Operation *loopOp, mlir::Value srcObj,
              mlir::Value dstObj) {
            mlir::Value srcCanon = analysis.canonical(srcObj);
            cir::AllocaOp srcViewSlot = nullptr;
            if (!analysis.lookupTracked(srcCanon) &&
                canonicalPointer(srcObj) != canonicalPointer(dstObj)) {
              if (auto slot =
                      canonicalPointer(srcObj).getDefiningOp<cir::AllocaOp>();
                  slot && isUnescapedLocalViewSlot(slot, analysis))
                srcViewSlot = slot;
            }
            if (!objectUnchangedBetween(sizeCall, loopOp, srcObj, analysis,
                                        srcViewSlot))
              return false;
            if (srcViewSlot)
              return true;
            if (analysis.isValid() && analysis.lookupTracked(srcCanon) &&
                !analysis.isEscapedBefore(loopOp, srcCanon) &&
                srcCanon != analysis.canonical(dstObj))
              return true;
            return noWriteBetween(sizeCall, loopOp, analysis, symbols, wfCache);
          };
      // Room for `bound` elements covers the loop's trip (see coversCount;
      // `inSum` as there).
      auto tripFits = [&](mlir::Value bound,
                          const cir::loopopt::EntryTrip &trip,
                          mlir::Operation *loopOp, mlir::Value dstObj,
                          bool inSum) {
        auto boundTy = mlir::dyn_cast<cir::IntType>(bound.getType());
        if (!boundTy || boundTy.getWidth() > 64)
          return false;
        if (trip.constant && *trip.constant >= 0)
          if (auto n = resolveConstantInt(bound))
            return *n >= uint64_t(*trip.constant) &&
                   (!inSum || *n < (uint64_t(1) << (boundTy.getWidth() - 1)));
        if (trip.value && coversCount(bound, trip.value, inSum))
          return true;
        // A size() is at most max_size(), below 2^(W-1): an add of it to
        // another size() does not wrap.
        if (trip.sizeOf) {
          auto sizeCall = countRoot(bound).getDefiningOp<cir::CallOp>();
          auto it = sizeCall ? analysis.getStdCalls().find(sizeCall)
                             : analysis.getStdCalls().end();
          return it != analysis.getStdCalls().end() &&
                 it->second.member == StdMember::Size &&
                 samePointer(it->second.object, trip.sizeOf->root) &&
                 sourceUnchangedBetween(sizeCall, loopOp, trip.sizeOf->root,
                                        dstObj);
        }
        return false;
      };
      auto regionLocalRoom = [&](mlir::Operation *loopOp, cir::CallOp append,
                                 const StdCallInfo &appendInfo,
                                 const cir::loopopt::EntryTrip &trip) {
        // Constructing the element runs no code that could reach the vector
        // (see appendElementIsSafe).
        if (!appendElementIsSafe(append, appendInfo)) {
          counts.add("loop_append.region_fail.element_not_trivial");
          return false;
        }
        // Nothing in the loop but the append writes outside this function's
        // locals.
        bool quiet = true;
        loopOp->walk([&](mlir::Operation *op) {
          if (op == append.getOperation() || append->isProperAncestor(op))
            return;
          if (!writesNoOutsideObject(op, analysis, symbols, wfCache))
            quiet = false;
        });
        if (!quiet) {
          counts.add("loop_append.region_fail.loop_writes");
          return false;
        }
        if (!isCallResultUnused(append)) {
          counts.add("loop_append.region_fail.loop_writes");
          return false;
        }
        bool sawReserve = false, sawQuietReserve = false;
        for (auto &[op, info] : analysis.getStdCalls()) {
          if (info.family != appendInfo.family ||
              info.member != StdMember::Reserve || !info.indexOperand ||
              !samePointer(info.object, appendInfo.object))
            continue;
          sawReserve = true;
          if (!noWriteBetween(op, loopOp, analysis, symbols, wfCache))
            continue;
          sawQuietReserve = true;
          cir::CallOp reserve = info.call;
          mlir::Value n = reserve.getArgOperands()[*info.indexOperand];
          // Empty at the reserve.
          for (auto &[op2, info2] : analysis.getStdCalls())
            if ((info2.member == StdMember::Clear ||
                 info2.member == StdMember::CtorDefault) &&
                info2.family == appendInfo.family &&
                samePointer(info2.object, appendInfo.object) &&
                noWriteBetween(op2, op, analysis, symbols, wfCache) &&
                tripFits(n, trip, loopOp, appendInfo.object, /*inSum=*/false))
              return true;
          // reserve(size() + m), where the add cannot wrap.
          if (auto add = countRoot(n).getDefiningOp<cir::BinOp>()) {
            if (add.getKind() != cir::BinOpKind::Add)
              continue;
            for (unsigned side = 0; side < 2; ++side) {
              mlir::Value x = side ? add.getRhs() : add.getLhs();
              mlir::Value m = side ? add.getLhs() : add.getRhs();
              auto sizeCall = countRoot(x).getDefiningOp<cir::CallOp>();
              auto it = sizeCall ? analysis.getStdCalls().find(sizeCall)
                                 : analysis.getStdCalls().end();
              if (it != analysis.getStdCalls().end() &&
                  it->second.member == StdMember::Size &&
                  samePointer(it->second.object, appendInfo.object) &&
                  noWriteBetween(sizeCall, op, analysis, symbols, wfCache) &&
                  tripFits(m, trip, loopOp, appendInfo.object, /*inSum=*/true))
                return true;
            }
          }
        }
        counts.add(!sawReserve ? "loop_append.region_fail.no_reserve"
                   : !sawQuietReserve
                       ? "loop_append.region_fail.write_before_loop"
                       : "loop_append.region_fail.size_or_trip");
        return false;
      };
      for (auto &[loopOp, shape] : loops.shapes) {
        cir::loopopt::EntryTrip trip = cir::loopopt::entryTrip(shape);
        if (!trip.constant && !trip.value && !trip.sizeOf) {
          counts.add("loop_append.no_trip",
                     loops.appendsPerIteration(shape).size());
          continue;
        }
        for (const cir::loopopt::AppendPerIteration &append :
             loops.appendsPerIteration(shape)) {
          cir::CallOp call = append.call;
          counts.add("loop_append.seen");
          auto infoIt = analysis.getStdCalls().find(call);
          if (infoIt == analysis.getStdCalls().end() ||
              !canNoGrowAppend(infoIt->second.family))
            continue;
          mlir::Value object = analysis.canonical(infoIt->second.object);
          const TrackedObject *t = analysis.lookupTracked(object);
          if (!t) {
            // What the appended vector is when it is not a tracked local.
            mlir::Value root = canonicalPointer(object);
            const char *kind = "other";
            if (mlir::isa<mlir::BlockArgument>(root))
              kind = "parameter";
            else if (root.getDefiningOp<cir::GetMemberOp>())
              kind = "member";
            else if (root.getDefiningOp<cir::AllocaOp>())
              kind = "local";
            counts.add(std::string("loop_append.untracked.") + kind);
            if (regionLocalRoom(loopOp, call, infoIt->second, trip)) {
              counts.add(std::string("loop_append.region_room.") + kind);
              Decision d{Action::NoGrowPush, call, 1, /*escaped=*/true};
              decisions.push_back(std::move(d));
            }
            continue;
          }
          if (!analysis.isValid())
            continue;
          counts.add("loop_append.tracked");
          // Nothing in the loop but this call (and destructor calls on the
          // unwind path) touches the container. A call that returns a
          // reference to the container (e.g. operator+=) must leave it unused.
          bool alone = isCallResultUnused(call);
          for (mlir::Value v : analysis.valuesOf(object))
            for (mlir::OpOperand &use : v.getUses()) {
              mlir::Operation *user = use.getOwner();
              if (!loopOp->isProperAncestor(user) ||
                  user == call.getOperation() ||
                  isUnusedCallResultStore(user, call))
                continue;
              auto it = analysis.getStdCalls().find(user);
              if (ContainerStateAnalysis::isInExceptionRegion(user) &&
                  it != analysis.getStdCalls().end() &&
                  it->second.member == StdMember::Dtor)
                continue;
              alone = false;
            }
          if (!alone)
            continue;
          counts.add("loop_append.alone");
          ContainerFacts f = analysis.getFactsBefore(loopOp, object);
          if (f.escaped || !f.size.isExact())
            continue;
          counts.add("loop_append.size_known");
          if (f.capacityLowerBound || f.capacitySymbol)
            counts.add("loop_append.reserved");
          uint64_t s0 = f.size.lo;
          bool room = false;
          if (trip.constant && *trip.constant >= 0) {
            uint64_t k = uint64_t(*trip.constant);
            room = k <= f.capacityLowerBound && s0 <= f.capacityLowerBound - k;
          }
          if (!room && s0 == 0 && f.capacitySymbol)
            room = tripFits(f.capacitySymbol, trip, loopOp, object,
                            /*inSum=*/false);
          if (!room && s0 > 0 && f.capacitySymbol) {
            // Tracked non-empty vector with `reserve(k + m)` or
            // `reserve(v.size() + m)` where `k >= s0` (or `v.size()` held
            // `>= s0` at the call), both summands stay strictly below 2^(W-1)
            // so the unsigned add cannot wrap, and `m` covers the loop's trip.
            if (auto add =
                    countRoot(f.capacitySymbol).getDefiningOp<cir::BinOp>();
                add && add.getKind() == cir::BinOpKind::Add) {
              if (auto addTy = mlir::dyn_cast<cir::IntType>(add.getType());
                  addTy && addTy.getWidth() <= 64) {
                uint64_t half = uint64_t(1) << (addTy.getWidth() - 1);
                auto baseCoversS0 = [&](mlir::Value x) {
                  if (s0 >= half)
                    return false;
                  if (auto k = resolveConstantInt(x))
                    return *k >= s0 && *k < half;
                  auto sizeCall = countRoot(x).getDefiningOp<cir::CallOp>();
                  auto it = sizeCall ? analysis.getStdCalls().find(sizeCall)
                                     : analysis.getStdCalls().end();
                  if (it == analysis.getStdCalls().end() ||
                      it->second.member != StdMember::Size ||
                      analysis.canonical(it->second.object) != object)
                    return false;
                  ContainerFacts atSz =
                      analysis.getFactsBefore(sizeCall, object);
                  return !atSz.escaped && atSz.size.isExact() &&
                         atSz.size.lo >= s0 && atSz.size.lo < half;
                };
                for (unsigned side = 0; side < 2 && !room; ++side) {
                  mlir::Value x = side ? add.getRhs() : add.getLhs();
                  mlir::Value m = side ? add.getLhs() : add.getRhs();
                  if (baseCoversS0(x) &&
                      tripFits(m, trip, loopOp, object, /*inSum=*/true))
                    room = true;
                }
              }
            }
          }
          if (!room)
            continue;
          Decision d{Action::NoGrowPush, call, 0, false};
          d.value = 1; // In a loop.
          decisions.push_back(std::move(d));
        }
      }
    }

    // Caller-driven specialization: a direct call to a function defined
    // here (not a library member) that receives a tracked string known to be
    // short, or known to hold a literal, gets a clone of the callee under
    // those facts.
    // Can an argument of `call` other than argument `index` reach the
    // tracked object `t`? Only `t` itself (under any of its names) and
    // values computed from it can while it has not escaped: another local
    // or tracked object, a global, a parameter of the caller and a
    // non-pointer cannot.
    auto otherArgMayReach = [&](cir::CallOp call, unsigned index,
                                const TrackedObject &t) {
      for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
        if (i == index || !mlir::isa<cir::PointerType>(operand.getType()))
          continue;
        if (const TrackedObject *other = analysis.lookupTracked(operand)) {
          if (other == &t)
            return true;
          continue;
        }
        mlir::Value base = stripPointerCasts(operand);
        if (base == t.alloca)
          return true;
        if (base.getDefiningOp<cir::AllocaOp>() ||
            base.getDefiningOp<cir::GetGlobalOp>())
          continue;
        if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(base))
          if (arg.getOwner()->isEntryBlock() &&
              mlir::isa<cir::FuncOp>(arg.getOwner()->getParentOp()))
            continue;
        return true;
      }
      return false;
    };
    auto otherArgMayReachSlot = [&](cir::CallOp call, unsigned paramIdx,
                                    mlir::Value slotVal) {
      for (auto [j, operand] : llvm::enumerate(call.getArgOperands())) {
        if (j == paramIdx)
          continue;
        if (!mlir::isa<cir::PointerType>(operand.getType()))
          continue;
        mlir::Value base = stripPointerCasts(operand);
        if (base == slotVal)
          return true;
        if (base.getDefiningOp<cir::AllocaOp>() ||
            base.getDefiningOp<cir::GetGlobalOp>())
          continue;
        if (auto arg = mlir::dyn_cast<mlir::BlockArgument>(base))
          if (arg.getOwner()->isEntryBlock() &&
              mlir::isa<cir::FuncOp>(arg.getOwner()->getParentOp()))
            continue;
        return true;
      }
      return false;
    };
    bool callerHasLabels = false;
    fn.walk([&](mlir::Operation *o) {
      if (mlir::isa<cir::LabelOp, cir::GotoOp>(o))
        callerHasLabels = true;
    });
    fn.walk([&](cir::CallOp call) {
      if (call.isIndirect() || analysis.getStdCalls().count(call) ||
          isIdentityCall(call, symbols) ||
          ContainerStateAnalysis::isInExceptionRegion(call))
        return;
      auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
          call, call.getCalleeAttr());
      cir::FuncOp body = callee ? resolveAlias(callee, symbols) : callee;
      if (!body || body.isDeclaration() || classifyFunction(body))
        return;
      // The clone replaces the callee when the callee is private to this TU
      // and this call is its only use; otherwise it is declined.
      bool replaces =
          body == callee && body.isPrivate() &&
          body.getLinkage() == cir::GlobalLinkageKind::InternalLinkage &&
          symbolUses.lookup(body.getSymNameAttr()) == 1;
      Decision d{Action::SpecializeCallee, call};
      d.value = replaces;
      d.escaped = false;
      const clang::FunctionDecl *bodyFd = getFunctionDecl(body);
      const auto *bodyMd =
          llvm::dyn_cast_if_present<clang::CXXMethodDecl>(bodyFd);
      unsigned bodyArgOffset = (bodyMd && !bodyMd->isStatic()) ? 1u : 0u;
      bool hasBodyParams = bodyFd && call.getArgOperands().size() ==
                                         bodyFd->getNumParams() + bodyArgOffset;
      bool canSpecConstView = hasBodyParams && !callerHasLabels &&
                              !call->getParentOfType<cir::LoopOpInterface>();
      for (auto [i, operand] : llvm::enumerate(call.getArgOperands())) {
        const TrackedObject *t =
            analysis.isValid() ? analysis.lookupTracked(operand) : nullptr;
        if (t) {
          bool isString = getKind(t->record.family) == StdKind::String;
          bool isInlineSeq = getKind(t->record.family) == StdKind::Sequence &&
                             t->record.shortCapacity > 0;
          if (!isString && !isInlineSeq)
            continue;
          ContainerFacts f = analysis.getFactsBefore(call, operand);
          if (f.rep == StringRep::Short)
            d.facts.push_back({unsigned(i), shortKind, {}});
          if (isString && f.contents)
            d.facts.push_back({unsigned(i), literalKind,
                               mlir::StringAttr::get(ctx, *f.contents)});
          // When another argument can reach the container, the callee can
          // write it through that parameter: the clone then treats every
          // write it cannot place as a write of the container.
          if (f.rep == StringRep::Short || (isString && f.contents))
            d.escaped |= f.escaped || otherArgMayReach(call, i, *t);
          continue;
        }
        if (hasBodyParams && i >= bodyArgOffset) {
          clang::QualType paramTy =
              bodyFd->getParamDecl(i - bodyArgOffset)->getType();
          clang::QualType canon = paramTy.getCanonicalType();
          if (auto *rt = canon->getAs<clang::LValueReferenceType>()) {
            const clang::CXXRecordDecl *viewRD =
                rt->getPointeeType()->getAsCXXRecordDecl();
            if (!rt->getPointeeType().isConstQualified() ||
                !isCharViewRecordDecl(viewRD))
              continue;
            mlir::Value base = stripPointerCasts(operand);
            if (auto gg = base.getDefiningOp<cir::GetGlobalOp>()) {
              // Constant read-only global views cannot legally be mutated:
              // safe even inside loops or functions with labels.
              if (auto vf =
                      resolveConstantGlobalStringView(gg, viewRD, symbols);
                  vf && vf->contents)
                d.facts.push_back({unsigned(i), literalKind,
                                   mlir::StringAttr::get(ctx, *vf->contents)});
              continue;
            }
            if (!canSpecConstView)
              continue;
            auto vslot = base.getDefiningOp<cir::AllocaOp>();
            if (auto vf = resolveLocalStringViewSlot(vslot, call, symbols, call,
                                                     viewRD);
                vf && vf->contents) {
              d.facts.push_back({unsigned(i), literalKind,
                                 mlir::StringAttr::get(ctx, *vf->contents)});
              d.escaped |= otherArgMayReachSlot(call, i, vslot.getResult());
            }
          } else if (isCharViewRecordDecl(canon->getAsCXXRecordDecl())) {
            // A by-value char view passes a fresh copy: safe even inside loops
            // or functions with labels, and cannot alias caller slots.
            if (auto vf =
                    resolveLocalStringViewArg(operand, call, paramTy, symbols);
                vf && vf->contents)
              d.facts.push_back({unsigned(i), literalKind,
                                 mlir::StringAttr::get(ctx, *vf->contents)});
          }
        }
      }
      if (!d.facts.empty())
        decisions.push_back(std::move(d));
    });

    // Apply after all queries: the solver's states refer to these ops. Track
    // erased calls explicitly so later decisions targeting an already-erased
    // call never dereference freed MLIR Operation memory.
    llvm::SmallPtrSet<mlir::Operation *, 32> erasedOps;
    auto eraseAndRecord = [&](cir::CallOp c) {
      erasedOps.insert(c.getOperation());
      c.erase();
    };
    for (Decision &d : decisions) {
      cir::CallOp call = d.call;
      if (erasedOps.contains(call.getOperation()) || !call->getBlock() ||
          !kindEnabled(d))
        continue;
      cir::CIRBaseBuilderTy builder(*ctx);
      builder.setInsertionPoint(call);
      switch (d.action) {
      case Action::MarkPure:
        call.setSideEffect(cir::SideEffect::Pure);
        count("xform.observer_pure", NumObserverPure);
        break;
      case Action::FoldSize: {
        mlir::Value c = builder.getConstantInt(
            call.getLoc(), call.getResult().getType(), d.value);
        call.getResult().replaceAllUsesWith(c);
        eraseAndRecord(call);
        count("xform.size_folded", NumSizeFolded);
        break;
      }
      case Action::FoldStrongOrdering: {
        auto recTy = mlir::cast<cir::RecordType>(call.getResult().getType());
        auto fieldTy = mlir::cast<cir::IntType>(recTy.getMembers()[0]);
        auto valAttr =
            cir::IntAttr::get(fieldTy, static_cast<int64_t>(d.value));
        auto recAttr = cir::ConstRecordAttr::get(
            recTy, mlir::ArrayAttr::get(builder.getContext(), {valAttr}));
        mlir::Value c =
            cir::ConstantOp::create(builder, call.getLoc(), recAttr);
        call.getResult().replaceAllUsesWith(c);
        eraseAndRecord(call);
        count("xform.compare_folded", NumCompareFolded);
        break;
      }
      case Action::FoldEmpty:
      case Action::FoldCompare: {
        mlir::Value c = builder.getBool(d.value != 0, call.getLoc());
        if (c.getType() != call.getResult().getType()) {
          c.getDefiningOp()->erase();
          break;
        }
        call.getResult().replaceAllUsesWith(c);
        eraseAndRecord(call);
        if (d.action == Action::FoldEmpty)
          count("xform.size_folded", NumSizeFolded);
        else
          count("xform.compare_folded", NumCompareFolded);
        break;
      }
      case Action::FoldCompareInt: {
        auto intTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
        if (!intTy || !intTy.isSigned())
          break;
        mlir::Value c = cir::ConstantOp::create(
            builder, call.getLoc(),
            cir::IntAttr::get(intTy, static_cast<int64_t>(d.value)));
        call.getResult().replaceAllUsesWith(c);
        eraseAndRecord(call);
        count("xform.compare_folded", NumCompareFolded);
        break;
      }
      case Action::FoldSearchUInt: {
        auto intTy = mlir::dyn_cast<cir::IntType>(call.getResult().getType());
        if (!intTy || !intTy.isUnsigned())
          break;
        llvm::APInt val = (d.value == std::numeric_limits<uint64_t>::max())
                              ? llvm::APInt::getAllOnes(intTy.getWidth())
                              : llvm::APInt(intTy.getWidth(), d.value);
        mlir::Value c = cir::ConstantOp::create(builder, call.getLoc(),
                                                cir::IntAttr::get(intTy, val));
        call.getResult().replaceAllUsesWith(c);
        eraseAndRecord(call);
        count("xform.compare_folded", NumCompareFolded);
        break;
      }
      case Action::FoldCharRead: {
        auto ptrTy =
            mlir::dyn_cast<cir::PointerType>(call.getResult().getType());
        auto elemTy = ptrTy ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                            : cir::IntType();
        if (!elemTy || elemTy.getWidth() != 8)
          break;
        mlir::Value c = cir::ConstantOp::create(
            builder, call.getLoc(),
            cir::IntAttr::get(elemTy, llvm::APInt(8, d.value)));
        llvm::SmallVector<mlir::Operation *, 4> loads;
        for (mlir::Operation *u : cir::nonDebugUsers(call.getResult()))
          loads.push_back(u);
        for (mlir::Operation *u : loads) {
          u->getResult(0).replaceAllUsesWith(c);
          erasedOps.insert(u);
          cir::eraseWithDebugUses(u);
        }
        erasedOps.insert(call.getOperation());
        cir::eraseWithDebugUses(call);
        count("xform.compare_folded", NumCompareFolded);
        break;
      }
      case Action::FoldDataCharReads: {
        auto ptrTy =
            mlir::dyn_cast<cir::PointerType>(call.getResult().getType());
        auto elemTy = ptrTy ? mlir::dyn_cast<cir::IntType>(ptrTy.getPointee())
                            : cir::IntType();
        if (!elemTy || elemTy.getWidth() != 8)
          break;
        for (auto &[ld, byteVal] : d.dataLoads) {
          builder.setInsertionPoint(ld);
          mlir::Value c = cir::ConstantOp::create(
              builder, ld.getLoc(),
              cir::IntAttr::get(elemTy, llvm::APInt(8, byteVal)));
          ld.getResult().replaceAllUsesWith(c);
          cir::eraseWithDebugUses(ld);
        }
        for (cir::PtrStrideOp ps : d.dataStrides)
          if (cir::hasNoNonDebugUses(ps.getResult()))
            cir::eraseWithDebugUses(ps);
        if (cir::hasNoNonDebugUses(call.getResult())) {
          erasedOps.insert(call.getOperation());
          cir::eraseWithDebugUses(call);
        }
        count("xform.compare_folded", NumCompareFolded);
        break;
      }
      case Action::ElideOrSpecializeDtor: {
        auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
            call, call.getCalleeAttr());
        cir::FuncOp clone = specializer.getOrCreate(
            callee, {ParamFact{0, shortKind, {}}}, d.escaped);
        if (!clone)
          break;
        if ((isEffectFreeVoidFunction(clone, symbols, wfCache) ||
             isEffectFreeDestructor(clone, symbols)) &&
            canEraseCall(call)) {
          eraseCall(call, &erasedOps);
          count("xform.dtor_elided", NumDtorElided);
        } else {
          call.setCalleeAttr(
              mlir::FlatSymbolRefAttr::get(clone.getSymNameAttr()));
          count("xform.dtor_specialized", NumDtorSpecialized);
        }
        break;
      }
      case Action::SpecializeCopy:
        if (specializer.specializeCall(call, {ParamFact{1, shortKind, {}}},
                                       d.escaped))
          count("xform.copy_short", NumCopyShort);
        break;
      case Action::SpecializeAccess:
        if (specializer.specializeCall(call, {ParamFact{0, shortKind, {}}},
                                       d.escaped))
          count("xform.inline_access", NumInlineAccess);
        break;
      case Action::DeleteReserveCovered:
      case Action::DeleteReserveDead:
      case Action::DeleteEmptyClear:
      case Action::DeleteNoopShrinkToFit:
      case Action::DeleteNoopResize:
        if (!canEraseCall(call))
          break;
        erasedOps.insert(call.getOperation());
        eraseCall(call);
        if (d.action == Action::DeleteReserveCovered)
          count("xform.reserve_covered", NumReserveCovered);
        else if (d.action == Action::DeleteReserveDead)
          count("xform.reserve_dead", NumReserveDead);
        else if (d.action == Action::DeleteEmptyClear)
          count("xform.clear_empty", NumClearEmpty);
        else
          count("xform.shrink_noop", NumShrinkNoop);
        break;
      case Action::DeleteNoopAppend:
      case Action::DeleteNoopErase:
        if (!canEraseCallCleanup(call))
          break;
        if (call.getNumResults() == 1) {
          if (call.getArgOperands().empty() ||
              call.getResult().getType() != call.getArgOperand(0).getType())
            break;
          call.getResult().replaceAllUsesWith(call.getArgOperand(0));
        } else if (call.getNumResults() != 0) {
          break;
        }
        erasedOps.insert(call.getOperation());
        eraseCall(call);
        count("xform.shrink_noop", NumShrinkNoop);
        break;
      case Action::NoGrowPush:
        if (specializer.specializeCall(call, {ParamFact{0, spareKind, {}}},
                                       d.escaped)) {
          count("xform.push_no_grow", NumPushNoGrow);
          if (d.value)
            counts.add("xform.push_no_grow_loop");
        }
        break;
      case Action::SpecializeCallee: {
        // When the original stays, a clone is extra code: declined before
        // one is made.
        if (!d.value) {
          counts.add("xform.callee_spec_declined");
          break;
        }
        auto original = symbols.lookupNearestSymbolFrom<cir::FuncOp>(
            call, call.getCalleeAttr());
        cir::FuncOp clone =
            original ? specializer.getOrCreate(original, d.facts, d.escaped)
                     : cir::FuncOp();
        if (!clone)
          break;
        call.setCalleeAttr(
            mlir::FlatSymbolRefAttr::get(clone.getSymNameAttr()));
        {
          counts.add("xform.callee_specialized");
          // Each original is erased once, at the end.
          if (!llvm::is_contained(replacedOriginals, original))
            replacedOriginals.push_back(original);
          if (llvm::any_of(d.facts, [&](const ParamFact &f) {
                return f.kind == literalKind;
              }))
            counts.add("xform.callee_specialized_literal");
        }
        break;
      }
      }
    }
    // Queue the clones made while rewriting this function.
    llvm::ArrayRef<cir::FuncOp> made = specializer.getClones();
    for (; clonesSeen < made.size(); ++clonesSeen)
      if (made[clonesSeen] && made[clonesSeen]->getBlock())
        functions.push_back(made[clonesSeen]);
  }

  for (cir::FuncOp original : replacedOriginals)
    if (original->getBlock() &&
        mlir::SymbolTable::symbolKnownUseEmpty(original, module)) {
      symbols.getSymbolTable(module).erase(original);
      counts.add("xform.callee_replaced");
    }
  specializer.eraseUnusedClones();
  unsigned kept = 0;
  module.walk([&](cir::FuncOp fn) {
    if (fn.getSymName().contains(".spec."))
      ++kept;
  });
  NumClones += kept;
  counts.add("clones", kept);

  if (printStdStats()) {
    llvm::json::Object obj;
    for (auto &entry : counts.map)
      obj[entry.getKey()] = int64_t(entry.getValue());
    llvm::errs() << "CIR-STD-STATS " << llvm::json::Value(std::move(obj))
                 << "\n";
  }
}

std::unique_ptr<Pass> mlir::createStdContainerOptPass() {
  return std::make_unique<StdContainerOptPass>();
}

std::unique_ptr<Pass> mlir::createStdContainerOptPassIfEnabled() {
  if (!isStdContainersEnabled())
    return nullptr;
  StdContainerOptOptions options;
  options.trustConstRef = clTrustConstRef;
  options.markObserversPure = clMarkPure;
  options.rewrites.assign(clRewrites.begin(), clRewrites.end());
  return std::make_unique<StdContainerOptPass>(options);
}
