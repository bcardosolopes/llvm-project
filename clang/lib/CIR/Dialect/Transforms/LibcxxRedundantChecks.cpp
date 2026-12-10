//===- LibcxxRedundantChecks.cpp - Drop libc++ checks library meaning proves
//===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// libc++'s hardened modes guard library preconditions with
// `_LIBCPP_ASSERT_<category>(cond, msg)`, which expands to a branch to
// `__builtin_verbose_trap`. CIRGen emits each one, inside the CIR function of
// the libc++ declaration that holds it, as a `cir.ternary` whose false region
// calls the `trap` intrinsic. This pass removes the traps whose condition
// follows from what the library guarantees or what the caller already knows,
// and keeps every other trap:
//
//  - Sort guards: the "would read out of bounds" checks of the unguarded
//    scans in std::sort and std::nth_element, in a function whose comparator
//    is a key comparison and so a strict weak order: `key(a) < key(b)` or
//    `>`, where `key` reads the same fields (directly or through getters
//    that return a field) on both sides, and the key is an integer,
//    enumeration or pointer, a std string, or a std pair, tuple or
//    `std::tie` of such keys.
//  - String view length: the `len <= PTRDIFF_MAX` check of
//    `basic_string_view(const C *, size_t)`, at call sites whose length is
//    the size() of a std::basic_string, basic_string_view, vector or array, a
//    constant, or a zero-extended narrower unsigned value. Those calls go to
//    a private copy of the constructor without the check.
//  - Element access: the `index < size()` check of operator[] and the
//    `!empty()` check of front() and back() of a std::vector, basic_string,
//    basic_string_view, array or span, at call sites where the caller proves
//    it. A counted loop `for (i = lb; i < c.size(); ++i)` whose loop does not
//    change c's size proves `c[i]`, `c[i - k]` and `c[k]` for constants
//    k <= lb, and front() and back() of c, in its body. The container
//    layer's size facts (ContainerStateAnalysis) prove `c[k]` when c holds
//    more than k elements, and front() and back() when it holds one. Those
//    calls go to a private copy of the accessor without the check.
//
// A check is recognized from the AST of the function that holds it: the
// `__builtin_verbose_trap` call, the outermost `_LIBCPP_ASSERT_*` macro it was
// expanded from, and its message. A function is changed only when every trap
// in its CIR body has a matching trap call in its AST body and all of them
// are of a kind this pass removes.
//
//===----------------------------------------------------------------------===//

#include "ContainerStateAnalysis.h"
#include "LibraryVetting.h"
#include "LoopAnalysis.h"
#include "LoopContainerAdapter.h"
#include "PassDetail.h"
#include "StdHelpers.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Basic/Builtins.h"
#include "clang/Basic/SourceManager.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/Lex/Lexer.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

using namespace mlir;
using namespace cir;

namespace mlir {
#define GEN_PASS_DEF_LIBCXXREDUNDANTCHECKS
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

enum class CheckKind : uint8_t {
  // A trap this pass does not reason about.
  Unknown,
  // A guard of an unguarded scan in std::sort or std::nth_element.
  SortGuard,
  // `len <= PTRDIFF_MAX` in basic_string_view(const C *, size_t).
  StringViewLength,
  // `index < size()` (`index <= size()` for basic_string) in operator[] of a
  // vector, basic_string, basic_string_view, array or span.
  IndexAccess,
  // `!empty()` in front() or back() of a vector, basic_string,
  // basic_string_view or span.
  NonEmptyAccess,
  // `has_value()` / `_M_is_engaged()` in std::optional operator* or operator->.
  OptionalEngaged,
};

/// The element accessors whose check a caller can prove.
enum class Accessor : uint8_t {
  None,
  Index,
  SlicePos,
  Front,
  Back,
  OptionalDeref,
  ExpectedError,
  VariantGet,
};

constexpr llvm::StringLiteral kSortGuardMacro =
    "_LIBCPP_ASSERT_VALID_ELEMENT_ACCESS";
constexpr llvm::StringLiteral kSortGuardMessage =
    "does your comparator satisfy the strict-weak ordering requirement";
constexpr llvm::StringLiteral kElementAccessMacro =
    "_LIBCPP_ASSERT_VALID_ELEMENT_ACCESS";
constexpr llvm::StringLiteral kStringViewLengthMacro =
    "_LIBCPP_ASSERT_VALID_INPUT_RANGE";
constexpr llvm::StringLiteral kStringViewLengthMessage =
    "length does not fit in difference_type";

const clang::FunctionDecl *getFunctionDecl(cir::FuncOp fn) {
  mlir::Attribute ast = fn.getAstAttr();
  if (!ast)
    return nullptr;
  if (auto a = mlir::dyn_cast<cir::ASTCXXConstructorDeclAttr>(ast))
    return a.getAst();
  if (auto a = mlir::dyn_cast<cir::ASTCXXConversionDeclAttr>(ast))
    return a.getAst();
  if (auto a = mlir::dyn_cast<cir::ASTCXXDestructorDeclAttr>(ast))
    return a.getAst();
  if (auto a = mlir::dyn_cast<cir::ASTCXXMethodDeclAttr>(ast))
    return a.getAst();
  if (auto a = mlir::dyn_cast<cir::ASTFunctionDeclAttr>(ast))
    return a.getAst();
  return nullptr;
}

bool isTrap(mlir::Operation *op) {
  auto call = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(op);
  return call && call.getIntrinsicName() == "trap";
}

bool isGlibcxxAssertCall(mlir::Operation *op) {
  auto call = mlir::dyn_cast<cir::CallOp>(op);
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  return sym == "_ZSt20__replacement_assertPKciS0_S0_" ||
         sym == "_ZSt21__glibcxx_assert_failPKciS0_S0_";
}

bool isLibcxxVerboseAbortCall(mlir::Operation *op) {
  auto call = mlir::dyn_cast<cir::CallOp>(op);
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  return sym.consume_front("_ZN") &&
         cir::consumeMangledStdLibcxxNamespace(sym) &&
         sym == "22__libcpp_verbose_abortEPKcz";
}

bool isCheckOp(mlir::Operation *op) {
  return isTrap(op) || isGlibcxxAssertCall(op) || isLibcxxVerboseAbortCall(op);
}

/// True when `tryOp` is a synthetic noexcept-enforcement try catching all
/// exceptions into `std::terminate()`.
bool isSyntheticTerminateTry(cir::TryOp tryOp) {
  if (!tryOp.getSynthetic() || tryOp.getCleanup() ||
      tryOp.getHandlerRegions().size() != 1)
    return false;
  auto handlerTypes = tryOp.getHandlerTypesAttr();
  if (!handlerTypes || handlerTypes.size() != 1 ||
      !mlir::isa<cir::CatchAllAttr>(handlerTypes[0]))
    return false;
  mlir::Region &handler = tryOp.getHandlerRegions().front();
  if (!llvm::hasSingleElement(handler))
    return false;
  bool sawTerminate = false, sawUnreachable = false;
  for (mlir::Operation &op : handler.front()) {
    if (mlir::isa<cir::CatchParamOp>(op))
      continue;
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call.getCalleeAttr().getValue() != "_ZSt9terminatev")
        return false;
      sawTerminate = true;
      continue;
    }
    if (mlir::isa<cir::UnreachableOp>(op)) {
      sawUnreachable = true;
      continue;
    }
    return false;
  }
  return sawTerminate && sawUnreachable;
}

/// If `assertCall` is the sole side effect of an abort-only `cir.if` emitted
/// by libstdc++'s `__glibcxx_assert_impl` (`if (failed) { __replacement_assert;
/// unreachable; }`), return that `cir.if`; otherwise return null.
cir::IfOp findRemovableGlibcxxAssertIf(cir::CallOp assertCall) {
  auto ifOp = assertCall->getParentOfType<cir::IfOp>();
  if (!ifOp || ifOp->getNumResults() != 0 || !ifOp.getElseRegion().empty() ||
      !ifOp.getThenRegion().hasOneBlock())
    return {};
  mlir::Block &thenBlock = ifOp.getThenRegion().front();
  if (!mlir::isa<cir::UnreachableOp>(thenBlock.getTerminator()))
    return {};
  unsigned assertCalls = 0;
  bool ok = true;
  std::function<void(mlir::Region &)> verifyRegion = [&](mlir::Region &r) {
    for (mlir::Block &b : r) {
      for (mlir::Operation &op : b) {
        if (!ok)
          return;
        if (&op == assertCall.getOperation()) {
          if (!assertCall.getCleanup().empty()) {
            if (!llvm::hasSingleElement(assertCall.getCleanup()) ||
                !llvm::hasSingleElement(assertCall.getCleanup().front()) ||
                !mlir::isa<cir::YieldOp>(
                    assertCall.getCleanup().front().front())) {
              ok = false;
              return;
            }
          }
          ++assertCalls;
          continue;
        }
        if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
          if (!isSyntheticTerminateTry(tryOp)) {
            ok = false;
            return;
          }
          verifyRegion(tryOp.getTryRegion());
          continue;
        }
        if (mlir::isa<cir::ConstantOp, cir::CastOp, cir::YieldOp,
                      cir::UnreachableOp>(op))
          continue;
        if (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(&op))
          continue;
        ok = false;
        return;
      }
    }
  };
  verifyRegion(ifOp.getThenRegion());
  return ok && assertCalls == 1 ? ifOp : cir::IfOp();
}

/// If `abortCall` (`__libcpp_verbose_abort`) is the sole side effect of the
/// false branch of a void `cir.ternary` emitted by libc++'s
/// `_LIBCPP_ASSERT` (`__builtin_expect(cond, 1) ? (void)0 :
/// __libcpp_verbose_abort(...)`), return that `cir.ternary`; otherwise return
/// null.
cir::TernaryOp findRemovableLibcxxVerboseAbortTernary(cir::CallOp abortCall) {
  auto tern = abortCall->getParentOfType<cir::TernaryOp>();
  if (!tern || tern->getNumResults() != 0 ||
      !tern.getTrueRegion().hasOneBlock() || tern.getFalseRegion().empty())
    return {};
  mlir::Block &trueBlock = tern.getTrueRegion().front();
  if (!llvm::hasSingleElement(trueBlock) ||
      !mlir::isa<cir::YieldOp>(trueBlock.front()))
    return {};
  auto &falseBlocks = tern.getFalseRegion().getBlocks();
  auto it = falseBlocks.begin();
  mlir::Block &entryBlock = *it++;
  if (!mlir::isa<cir::UnreachableOp>(entryBlock.getTerminator()))
    return {};
  if (it != falseBlocks.end()) {
    mlir::Block &deadBlock = *it++;
    if (it != falseBlocks.end() || !deadBlock.hasNoPredecessors() ||
        !llvm::hasSingleElement(deadBlock) ||
        !mlir::isa<cir::YieldOp>(deadBlock.front()))
      return {};
  }
  unsigned abortCalls = 0;
  bool ok = true;
  std::function<void(mlir::Block &)> verifyBlock = [&](mlir::Block &b) {
    for (mlir::Operation &op : b) {
      if (!ok)
        return;
      if (&op == abortCall.getOperation()) {
        if (!abortCall.getCleanup().empty()) {
          if (!llvm::hasSingleElement(abortCall.getCleanup()) ||
              !llvm::hasSingleElement(abortCall.getCleanup().front()) ||
              !mlir::isa<cir::YieldOp>(
                  abortCall.getCleanup().front().front())) {
            ok = false;
            return;
          }
        }
        ++abortCalls;
        continue;
      }
      if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isSyntheticTerminateTry(tryOp) ||
            !tryOp.getTryRegion().hasOneBlock()) {
          ok = false;
          return;
        }
        verifyBlock(tryOp.getTryRegion().front());
        continue;
      }
      if (mlir::isa<cir::ConstantOp, cir::CastOp, cir::YieldOp,
                    cir::UnreachableOp>(op))
        continue;
      if (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(&op))
        continue;
      ok = false;
      return;
    }
  };
  verifyBlock(entryBlock);
  return ok && abortCalls == 1 ? tern : cir::TernaryOp();
}

bool isStdRecordNamed(const clang::CXXRecordDecl *rd,
                      std::initializer_list<llvm::StringRef> names);
bool isStdOrCudaStdRecordNamed(const clang::CXXRecordDecl *rd,
                               std::initializer_list<llvm::StringRef> names);
bool isGlibcxxOptionalBaseImpl(const clang::CXXRecordDecl *rd);

bool isDeadGlibcxxAssertDo(cir::DoWhileOp doOp, mlir::SymbolTable &symbolTable);

void eraseRemovableCheckOp(mlir::Operation *trap,
                           mlir::SymbolTable &symbolTable) {
  if (auto assertCall = mlir::dyn_cast<cir::CallOp>(trap)) {
    if (isLibcxxVerboseAbortCall(assertCall)) {
      if (cir::TernaryOp tern =
              findRemovableLibcxxVerboseAbortTernary(assertCall)) {
        tern.erase();
        return;
      }
    }
    cir::IfOp ifOp = findRemovableGlibcxxAssertIf(assertCall);
    assert(ifOp && "verified by analyzeFunction");
    cir::DoWhileOp doOp = ifOp->getParentOfType<cir::DoWhileOp>();
    ifOp.erase();
    if (doOp && isDeadGlibcxxAssertDo(doOp, symbolTable)) {
      auto scope = mlir::dyn_cast_if_present<cir::ScopeOp>(doOp->getParentOp());
      doOp.erase();
      if (scope && scope.getScopeRegion().hasOneBlock() &&
          llvm::hasSingleElement(scope.getScopeRegion().front()) &&
          mlir::isa<cir::YieldOp>(scope.getScopeRegion().front().front()))
        scope.erase();
    }
  } else {
    trap->erase();
  }
}

/// True when `doOp` is `do { <read-only condition eval> } while (false)` left
/// behind after erasing `__glibcxx_assert_impl`'s `cir.if`.
bool isDeadGlibcxxAssertDo(cir::DoWhileOp doOp,
                           mlir::SymbolTable &symbolTable) {
  if (!doOp.getCond().hasOneBlock())
    return false;
  mlir::Block &condBlock = doOp.getCond().front();
  auto condOp = mlir::dyn_cast<cir::ConditionOp>(condBlock.getTerminator());
  if (!condOp)
    return false;
  auto c = condOp.getCondition().getDefiningOp<cir::ConstantOp>();
  auto b = c ? mlir::dyn_cast<cir::BoolAttr>(c.getValue()) : cir::BoolAttr();
  if (!b || b.getValue())
    return false;
  for (mlir::Operation &op : condBlock)
    if (&op != condOp.getOperation() && &op != c.getOperation())
      return false;

  bool ok = true;
  doOp.getBody().walk([&](mlir::Operation *op) {
    if (!ok)
      return mlir::WalkResult::interrupt();
    if (mlir::isa<cir::ScopeOp, cir::YieldOp, cir::ConstantOp, cir::GetMemberOp,
                  cir::BaseClassAddrOp, cir::CastOp, cir::UnaryOp, cir::CmpOp,
                  cir::ExpectOp>(op))
      return mlir::WalkResult::advance();
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        ok = false;
      return mlir::WalkResult::advance();
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() || call.getArgOperands().size() != 1) {
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      auto callee =
          symbolTable.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      const clang::FunctionDecl *fd =
          callee ? getFunctionDecl(callee) : nullptr;
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      bool okContainerObs =
          md && md->isConst() && md->getIdentifier() &&
          (isStdRecordNamed(md->getParent(),
                            {"vector", "basic_string", "basic_string_view",
                             "array", "span"}) ||
           isStdOrCudaStdRecordNamed(
               md->getParent(),
               {"basic_string_view", "array", "span", "inplace_vector"})) &&
          (md->getName() == "size" || md->getName() == "empty");
      bool okOptionalObs = md && md->isConst() && md->getIdentifier() &&
                           isGlibcxxOptionalBaseImpl(md->getParent()) &&
                           md->getName() == "_M_is_engaged";
      if (!okContainerObs && !okOptionalObs) {
        ok = false;
        return mlir::WalkResult::interrupt();
      }
      return mlir::WalkResult::advance();
    }
    ok = false;
    return mlir::WalkResult::interrupt();
  });
  return ok;
}

/// The outermost `_LIBCPP_ASSERT_<category>` macro that `loc` was expanded
/// from, or an empty string.
llvm::StringRef libcxxAssertMacro(clang::SourceLocation loc,
                                  const clang::SourceManager &sm,
                                  const clang::LangOptions &langOpts) {
  llvm::StringRef found;
  for (unsigned depth = 0; loc.isMacroID() && depth < 64; ++depth) {
    llvm::StringRef name =
        clang::Lexer::getImmediateMacroName(loc, sm, langOpts);
    if (name.starts_with("_LIBCPP_ASSERT_"))
      found = name;
    loc = sm.getImmediateMacroCallerLoc(loc);
  }
  return found;
}

/// The outermost libstdc++ assertion macro that `loc` was expanded from, or an
/// empty string.
llvm::StringRef glibcxxAssertMacro(clang::SourceLocation loc,
                                   const clang::SourceManager &sm,
                                   const clang::LangOptions &langOpts) {
  llvm::StringRef found;
  for (unsigned depth = 0; loc.isMacroID() && depth < 64; ++depth) {
    llvm::StringRef name =
        clang::Lexer::getImmediateMacroName(loc, sm, langOpts);
    if (name == "__glibcxx_requires_subscript" ||
        name == "__glibcxx_requires_nonempty" || name == "__glibcxx_assert" ||
        name == "__glibcxx_assert_impl")
      found = name;
    loc = sm.getImmediateMacroCallerLoc(loc);
  }
  return found;
}

bool isInCudaStdNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline()) {
      if (!ns->getIdentifier() || ns->getName() != "std")
        return false;
      const auto *outer =
          llvm::dyn_cast_if_present<clang::NamespaceDecl>(ns->getParent());
      return outer && !outer->isInline() && outer->getIdentifier() &&
             outer->getName() == "cuda" &&
             outer->getParent()->getRedeclContext()->isTranslationUnit();
    }
    dc = ns->getParent();
  }
  return false;
}

bool isInStdOrCudaStdNamespace(const clang::Decl *d) {
  return d && (d->isInStdNamespace() ||
               isInCudaStdNamespace(
                   d->getDeclContext()->getEnclosingNamespaceContext()));
}

bool isStdOrCudaStdRecordNamed(const clang::CXXRecordDecl *rd,
                               std::initializer_list<llvm::StringRef> names) {
  if (!rd || !isInStdOrCudaStdNamespace(rd) || !rd->getIdentifier())
    return false;
  return llvm::is_contained(names, rd->getName());
}

bool isZeroSizedStdArray(const clang::CXXRecordDecl *rd) {
  if (!rd || !isInStdOrCudaStdNamespace(rd) || !rd->getIdentifier() ||
      (rd->getName() != "array" && rd->getName() != "inplace_vector"))
    return false;
  auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->getTemplateArgs().size() < 2 ||
      spec->getTemplateArgs()[1].getKind() != clang::TemplateArgument::Integral)
    return false;
  return spec->getTemplateArgs()[1].getAsIntegral().isZero();
}

/// True when `rd` is declared inside `std::__cxx11` (the C++11 SSO ABI of
/// libstdc++ `basic_string`, excluding pre-C++11 COW `std::basic_string` whose
/// non-const `operator[]`/`front()`/`back()` call `_M_leak()` -> `operator
/// new`).
bool isInGlibcxxCxx11Namespace(const clang::CXXRecordDecl *rd) {
  const auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(
      rd ? rd->getDeclContext() : nullptr);
  return ns && ns->isInline() && ns->getIdentifier() &&
         ns->getName() == "__cxx11" && ns->getParent()->isStdNamespace();
}

/// True when `rd` is a primary-template specialization of a supported
/// non-COW libstdc++ container (rejecting explicit/partial specializations
/// such as `vector<bool>` and legacy COW `std::basic_string`).
bool isSupportedGlibcxxContainer(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (isZeroSizedStdArray(rd))
    return false;
  if (rd->getIdentifier() && rd->getName() == "basic_string" &&
      !isInGlibcxxCxx11Namespace(rd))
    return false;
  return true;
}

bool isStdRecordNamed(const clang::CXXRecordDecl *rd,
                      std::initializer_list<llvm::StringRef> names) {
  if (!rd || !rd->isInStdNamespace() || !rd->getIdentifier())
    return false;
  return llvm::is_contained(names, rd->getName());
}

/// `basic_string_view(const C *, size_type)`.
bool isStringViewPtrLenCtor(const clang::FunctionDecl *fd) {
  auto *ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(fd);
  if (!ctor || ctor->getNumParams() != 2 ||
      !isStdOrCudaStdRecordNamed(ctor->getParent(), {"basic_string_view"}))
    return false;
  return ctor->getParamDecl(0)->getType()->isPointerType() &&
         ctor->getParamDecl(1)->getType()->isUnsignedIntegerType();
}

bool isInFollyNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline()) {
      const clang::DeclContext *parent = ns->getParent()->getRedeclContext();
      return parent->isTranslationUnit() && ns->getIdentifier() &&
             ns->getName() == "folly";
    }
    dc = ns->getParent();
  }
  return false;
}

bool isInApacheThriftNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline()) {
      if (!ns->getIdentifier() || ns->getName() != "thrift")
        return false;
      const clang::DeclContext *p = ns->getParent()->getRedeclContext();
      while (const auto *pns = llvm::dyn_cast<clang::NamespaceDecl>(p)) {
        if (!pns->isInline()) {
          return pns->getParent()->getRedeclContext()->isTranslationUnit() &&
                 pns->getIdentifier() && pns->getName() == "apache";
        }
        p = pns->getParent();
      }
      return false;
    }
    dc = ns->getParent();
  }
  return false;
}

bool isInApacheThriftDetailNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline())
      return ns->getIdentifier() && ns->getName() == "detail" &&
             isInApacheThriftNamespace(ns->getParent()->getRedeclContext());
    dc = ns->getParent();
  }
  return false;
}

bool isPrimaryThriftOptionalFieldRef(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         rd->getIdentifier() && rd->getName() == "optional_field_ref" &&
         isInApacheThriftNamespace(rd->getDeclContext());
}

bool isPrimaryThriftOptionalBoxedFieldRef(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         rd->getIdentifier() && rd->getName() == "optional_boxed_field_ref" &&
         isInApacheThriftNamespace(rd->getDeclContext());
}

bool isPrimaryThriftBoxedValuePtr(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         rd->getIdentifier() && rd->getName() == "boxed_value_ptr" &&
         isInApacheThriftDetailNamespace(rd->getDeclContext());
}

bool isPrimaryThriftUnionFieldRef(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         rd->getIdentifier() && rd->getName() == "union_field_ref" &&
         isInApacheThriftNamespace(rd->getDeclContext());
}

bool isPrimaryThriftBitRef(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         rd->getIdentifier() && rd->getName() == "BitRef" &&
         isInApacheThriftDetailNamespace(rd->getDeclContext());
}

bool isInNonstdExpectedLiteNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline()) {
      if (!ns->getIdentifier() || ns->getName() != "expected_lite")
        return false;
      const clang::DeclContext *p = ns->getParent()->getRedeclContext();
      while (const auto *pns = llvm::dyn_cast<clang::NamespaceDecl>(p)) {
        if (!pns->isInline())
          return pns->getParent()->getRedeclContext()->isTranslationUnit() &&
                 pns->getIdentifier() && pns->getName() == "nonstd";
        p = pns->getParent();
      }
      return false;
    }
    dc = ns->getParent();
  }
  return false;
}

bool isInNonstdExpectedLiteDetailNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline())
      return ns->getIdentifier() && ns->getName() == "detail" &&
             isInNonstdExpectedLiteNamespace(
                 ns->getParent()->getRedeclContext());
    dc = ns->getParent();
  }
  return false;
}

bool isPrimaryNonstdExpected(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() || !rd->getIdentifier() ||
      rd->getName() != "expected" ||
      !isInNonstdExpectedLiteNamespace(rd->getDeclContext()))
    return false;
  auto specialized = spec->getSpecializedTemplateOrPartial();
  if (specialized.is<clang::ClassTemplateDecl *>())
    return true;
  if (auto *ps =
          specialized
              .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>()) {
    const auto &args = ps->getTemplateArgs();
    return args.size() == 2 &&
           args[0].getKind() == clang::TemplateArgument::Type &&
           args[0].getAsType()->isVoidType() &&
           args[1].getKind() == clang::TemplateArgument::Type &&
           llvm::isa<clang::TemplateTypeParmType>(
               args[1].getAsType().getTypePtr());
  }
  return false;
}

bool isNonstdExpectedRethrowDecl(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || !md->isStatic() || md->getNumParams() != 1 ||
      !md->getIdentifier() || md->getName() != "rethrow")
    return false;
  auto *spec =
      llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(md->getParent());
  if (!spec || !spec->getIdentifier() || spec->getName() != "error_traits" ||
      !isInNonstdExpectedLiteNamespace(spec->getDeclContext()))
    return false;
  if (!spec->isExplicitSpecialization() &&
      spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return true;
  // Standard specializations `error_traits<std::exception_ptr>` and
  // `error_traits<std::error_code>`.
  if (spec->isExplicitSpecialization() && spec->getTemplateArgs().size() == 1 &&
      spec->getTemplateArgs()[0].getKind() == clang::TemplateArgument::Type) {
    const clang::CXXRecordDecl *argRD =
        spec->getTemplateArgs()[0].getAsType()->getAsCXXRecordDecl();
    if (argRD && argRD->isInStdNamespace() && argRD->getIdentifier() &&
        (argRD->getName() == "exception_ptr" ||
         argRD->getName() == "error_code"))
      return true;
  }
  return false;
}

bool isNonstdExpectedRethrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isNonstdExpectedRethrowDecl(fd);
  return false;
}

bool isPrimaryFollyOptional(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         rd->getIdentifier() && rd->getName() == "Optional" &&
         isInFollyNamespace(rd->getDeclContext());
}

bool isPrimaryFollyExpected(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         spec->getTemplateArgs().size() == 2 && rd->getIdentifier() &&
         rd->getName() == "Expected" &&
         isInFollyNamespace(rd->getDeclContext());
}

bool isPrimaryFollyTry(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         spec->getTemplateArgs().size() == 1 && rd->getIdentifier() &&
         rd->getName() == "Try" && isInFollyNamespace(rd->getDeclContext());
}

/// Primary `std::unique_ptr<T, D>` or standard array partial specialization
/// `std::unique_ptr<T[], D>` whose `get() const` returns a raw C++ pointer
/// (rejecting explicit specializations, non-standard partial specializations,
/// and deleters with fancy pointer types whose `operator!=` or `operator bool`
/// could execute arbitrary user code).
bool isPrimaryStdUniquePtr(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !isStdRecordNamed(rd, {"unique_ptr"}) ||
      spec->getTemplateArgs().size() != 2)
    return false;
  auto from = spec->getSpecializedTemplateOrPartial();
  if (auto *partial =
          from.dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>()) {
    const auto &pArgs = partial->getTemplateArgs();
    if (pArgs.size() != 2 ||
        pArgs[0].getKind() != clang::TemplateArgument::Type ||
        pArgs[1].getKind() != clang::TemplateArgument::Type)
      return false;
    auto *arrTy = llvm::dyn_cast<clang::IncompleteArrayType>(
        pArgs[0].getAsType().getCanonicalType());
    if (!arrTy ||
        !llvm::isa<clang::TemplateTypeParmType>(
            arrTy->getElementType().getCanonicalType()) ||
        !llvm::isa<clang::TemplateTypeParmType>(
            pArgs[1].getAsType().getCanonicalType()))
      return false;
  } else if (!from.is<clang::ClassTemplateDecl *>()) {
    return false;
  }
  const clang::CXXRecordDecl *def = spec->getDefinition();
  if (!def)
    return false;
  for (const clang::CXXMethodDecl *m : def->methods()) {
    if (!m->isStatic() && m->isConst() && m->getNumParams() == 0 &&
        m->getIdentifier() && m->getName() == "get")
      return m->getReturnType()->isPointerType();
  }
  return false;
}

bool isPrimaryStdSharedPtr(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         spec->getTemplateArgs().size() == 1 &&
         isStdRecordNamed(rd, {"shared_ptr"});
}

/// Primary `std::expected<T, E>` or standard `void` partial specialization
/// `std::expected<void, E>` (rejecting explicit and non-standard partial
/// specializations).
bool isPrimaryStdExpected(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !isStdOrCudaStdRecordNamed(rd, {"expected"}) ||
      spec->getTemplateArgs().size() != 2)
    return false;
  auto from = spec->getSpecializedTemplateOrPartial();
  if (from.is<clang::ClassTemplateDecl *>())
    return true;
  auto *partial =
      from.dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>();
  if (!partial)
    return false;
  const auto &pArgs = partial->getTemplateArgs();
  if (pArgs.size() != 2 ||
      pArgs[0].getKind() != clang::TemplateArgument::Type ||
      pArgs[1].getKind() != clang::TemplateArgument::Type ||
      !llvm::isa<clang::TemplateTypeParmType>(
          pArgs[1].getAsType().getCanonicalType()))
    return false;
  clang::QualType p0 = pArgs[0].getAsType().getCanonicalType();
  if (p0->isVoidType())
    return true;
  // libc++ defines the void partial specialization as
  // `template <class _Tp, class _Err> requires is_void_v<_Tp> class
  // expected<_Tp, _Err>`.
  return llvm::isa<clang::TemplateTypeParmType>(p0) &&
         partial->hasAssociatedConstraints() &&
         spec->getTemplateArgs()[0].getKind() ==
             clang::TemplateArgument::Type &&
         spec->getTemplateArgs()[0]
             .getAsType()
             .getCanonicalType()
             ->isVoidType();
}

bool isGlibcxxSharedPtrBase(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         spec->getTemplateArgs().size() == 2 &&
         isStdRecordNamed(rd, {"__shared_ptr"});
}

/// Primary non-array, non-void `std::__shared_ptr_access<T, _Lp, false, false>`
/// (rejecting `shared_ptr<T[]>` whose `operator[]` carries a second `extent`
/// bounds assertion and `shared_ptr<void>`).
bool isGlibcxxSharedPtrAccessNonArray(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !isStdRecordNamed(rd, {"__shared_ptr_access"}) ||
      spec->getTemplateArgs().size() != 4)
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args[2].getKind() != clang::TemplateArgument::Integral ||
      args[3].getKind() != clang::TemplateArgument::Integral)
    return false;
  return args[2].getAsIntegral().isZero() && args[3].getAsIntegral().isZero();
}

mlir::Value stripSharedPtrBaseAddr(mlir::Value v) {
  for (unsigned i = 0; i < 4; ++i) {
    auto bca = v.getDefiningOp<cir::BaseClassAddrOp>();
    if (!bca)
      break;
    auto resPtr = mlir::dyn_cast<cir::PointerType>(bca.getType());
    auto resRec = resPtr ? mlir::dyn_cast<cir::RecordType>(resPtr.getPointee())
                         : cir::RecordType();
    auto resAst = resRec ? resRec.getAst() : cir::ASTRecordDeclInterface();
    auto *resRD =
        resAst
            ? llvm::dyn_cast_or_null<clang::CXXRecordDecl>(resAst.getRawDecl())
            : nullptr;
    if (!isGlibcxxSharedPtrAccessNonArray(resRD) &&
        !isGlibcxxSharedPtrBase(resRD))
      break;
    auto drvPtr =
        mlir::dyn_cast<cir::PointerType>(bca.getDerivedAddr().getType());
    auto drvRec = drvPtr ? mlir::dyn_cast<cir::RecordType>(drvPtr.getPointee())
                         : cir::RecordType();
    auto drvAst = drvRec ? drvRec.getAst() : cir::ASTRecordDeclInterface();
    auto *drvRD =
        drvAst
            ? llvm::dyn_cast_or_null<clang::CXXRecordDecl>(drvAst.getRawDecl())
            : nullptr;
    if (!isPrimaryStdSharedPtr(drvRD) && !isGlibcxxSharedPtrBase(drvRD))
      break;
    v = bca.getDerivedAddr();
  }
  return v;
}

bool isPrimaryStdDeque(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         isStdRecordNamed(rd, {"deque"});
}

bool isPrimaryStdList(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         isStdRecordNamed(rd, {"list"});
}

bool isSupportedStdContainer(const clang::CXXRecordDecl *rd);

/// Primary `std::queue<T, Container>`, `std::stack<T, Container>`, or
/// `std::priority_queue<T, Container, Compare>` backed by an audited standard
/// sequence container (`std::deque`, `std::list`, or non-bool `std::vector`).
bool isPrimaryStdContainerAdaptor(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !isStdRecordNamed(rd, {"queue", "stack", "priority_queue"}))
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args.size() < 2 || args[1].getKind() != clang::TemplateArgument::Type)
    return false;
  const auto *cRD = args[1].getAsType()->getAsCXXRecordDecl();
  if (!cRD)
    return false;
  return isPrimaryStdDeque(cRD) || isPrimaryStdList(cRD) ||
         (isStdRecordNamed(cRD, {"vector"}) && isSupportedStdContainer(cRD));
}

/// Compile-time bit count `N > 0` for primary `std::bitset<N>` (rejects
/// `std::bitset<0>` and explicit specializations).
std::optional<uint64_t> stdBitsetExtent(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !isStdOrCudaStdRecordNamed(rd, {"bitset"}))
    return std::nullopt;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 1 ||
      args[0].getKind() != clang::TemplateArgument::Integral)
    return std::nullopt;
  llvm::APSInt n = args[0].getAsIntegral();
  if (!n.isUnsigned() || n.isZero() || n.getBitWidth() > 64)
    return std::nullopt;
  return n.getZExtValue();
}

/// Compile-time positive extent `N` for `std::array<T, N>`, fixed-extent
/// `std::span<T, N>`, or `std::bitset<N>` (`N > 0`).
std::optional<uint64_t> getFixedContainerExtent(mlir::Type ptrType,
                                                mlir::ModuleOp mod) {
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(ptrType);
  if (!ptrTy)
    return std::nullopt;
  if (auto rec = mlir::dyn_cast<cir::RecordType>(ptrTy.getPointee()))
    if (auto ast = rec.getAst()) {
      const auto *rd =
          llvm::dyn_cast_or_null<clang::CXXRecordDecl>(ast.getRawDecl());
      if (isZeroSizedStdArray(rd))
        return std::nullopt;
      if (std::optional<uint64_t> bs = stdBitsetExtent(rd))
        return bs;
      if (const auto *spec =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  rd);
          spec && !spec->isExplicitSpecialization() &&
          spec->getSpecializedTemplateOrPartial()
              .is<clang::ClassTemplateDecl *>() &&
          isStdOrCudaStdRecordNamed(rd, {"array", "span"})) {
        const auto &args = spec->getTemplateArgs();
        if (args.size() == 2 &&
            args[1].getKind() == clang::TemplateArgument::Integral) {
          llvm::APSInt n = args[1].getAsIntegral();
          if (n.isUnsigned() && !n.isZero() && !n.isAllOnes() &&
              n.getBitWidth() <= 64)
            return n.getZExtValue();
        }
      }
    }
  if (std::optional<uint64_t> ext =
          cir::loopopt::getStdArrayExtent(ptrTy.getPointee(), mod);
      ext && *ext > 0)
    return ext;
  return std::nullopt;
}

bool isPrimaryFollyFBString(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !rd->getIdentifier() || rd->getName() != "basic_fbstring" ||
      !isInFollyNamespace(rd->getDeclContext()))
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 4 || args[3].getKind() != clang::TemplateArgument::Type)
    return false;
  auto *stSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          args[3].getAsType()->getAsCXXRecordDecl());
  return stSpec && stSpec->getIdentifier() &&
         stSpec->getName() == "fbstring_core" &&
         isInFollyNamespace(stSpec->getDeclContext());
}

bool isSupportedFollyAtContainer(const clang::CXXRecordDecl *rd) {
  return cir::stdlib::isPrimaryClassTemplateInstInNamespace(rd, {"folly"},
                                                            "fbvector") ||
         cir::stdlib::isPrimaryClassTemplateInstInNamespace(rd, {"folly"},
                                                            "small_vector") ||
         cir::stdlib::isPrimaryClassTemplateInstInNamespace(rd, {"folly"},
                                                            "Range");
}

bool isFollyPtrRange(const clang::CXXRecordDecl *rd) {
  if (!isSupportedFollyAtContainer(rd) || rd->getName() != "Range")
    return false;
  auto *spec = llvm::cast<clang::ClassTemplateSpecializationDecl>(rd);
  const auto &args = spec->getTemplateArgs();
  return args.size() == 1 &&
         args[0].getKind() == clang::TemplateArgument::Type &&
         args[0].getAsType()->isPointerType();
}

bool isGlibcxxSvCheck(const clang::FunctionDecl *fd) {
  if (!fd || llvm::isa<clang::CXXMethodDecl>(fd) || !fd->isInStdNamespace() ||
      !fd->getIdentifier() || fd->getName() != "__sv_check" ||
      fd->getNumParams() != 3)
    return false;
  return fd->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
         fd->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
         fd->getParamDecl(2)->getType()->isPointerType() &&
         fd->getReturnType()->isUnsignedIntegerType();
}

bool isGlibcxxBasicStringCheck(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
      md->getName() != "_M_check" || md->getNumParams() != 2 ||
      !isStdRecordNamed(md->getParent(), {"basic_string"}) ||
      !isSupportedStdContainer(md->getParent()))
    return false;
  return md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
         md->getParamDecl(1)->getType()->isPointerType() &&
         md->getReturnType()->isUnsignedIntegerType();
}

bool isInFollyExpectedDetailNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline()) {
      return ns->getIdentifier() && ns->getName() == "expected_detail" &&
             isInFollyNamespace(ns->getParent());
    }
    dc = ns->getParent();
  }
  return false;
}

bool isFollyOptionalEmptyThrowDecl(const clang::FunctionDecl *callee) {
  if (!callee || !callee->getIdentifier() ||
      callee->getName() != "throw_exception" ||
      !isInFollyNamespace(callee->getDeclContext()))
    return false;
  const clang::TemplateArgumentList *targs =
      callee->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1 ||
      (*targs)[0].getKind() != clang::TemplateArgument::Type)
    return false;
  const clang::CXXRecordDecl *exRD =
      (*targs)[0].getAsType()->getAsCXXRecordDecl();
  return exRD && exRD->getIdentifier() &&
         exRD->getName() == "OptionalEmptyException" &&
         isInFollyNamespace(exRD->getDeclContext());
}

bool isFollyBadExpectedThrowDecl(const clang::FunctionDecl *callee) {
  if (!callee || !callee->getIdentifier() ||
      callee->getName() != "throw_exception" ||
      !isInFollyNamespace(callee->getDeclContext()))
    return false;
  const clang::TemplateArgumentList *targs =
      callee->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1 ||
      (*targs)[0].getKind() != clang::TemplateArgument::Type)
    return false;
  const clang::CXXRecordDecl *exRD =
      (*targs)[0].getAsType()->getAsCXXRecordDecl();
  return exRD && exRD->getIdentifier() &&
         exRD->getName() == "BadExpectedAccess" &&
         isInFollyNamespace(exRD->getDeclContext());
}

bool isFollyOutOfRangeThrowDecl(const clang::FunctionDecl *callee) {
  if (!callee || !callee->getIdentifier() ||
      callee->getName() != "throw_exception" ||
      !isInFollyNamespace(callee->getDeclContext()))
    return false;
  const clang::TemplateArgumentList *targs =
      callee->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1 ||
      (*targs)[0].getKind() != clang::TemplateArgument::Type)
    return false;
  const clang::CXXRecordDecl *exRD =
      (*targs)[0].getAsType()->getAsCXXRecordDecl();
  return isStdRecordNamed(exRD, {"out_of_range"});
}

bool isFollyOptionalEmptyThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isFollyOptionalEmptyThrowDecl(fd);
  return sym.starts_with(
      "_ZN5folly15throw_exceptionINS_22OptionalEmptyExceptionE");
}

bool isFollyBadExpectedThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isFollyBadExpectedThrowDecl(fd);
  return sym.starts_with("_ZN5folly15throw_exceptionINS_17BadExpectedAccess");
}

bool isFollyTryExceptionThrowDecl(const clang::FunctionDecl *callee) {
  if (!callee || !callee->getIdentifier() ||
      callee->getName() != "throw_exception" ||
      !isInFollyNamespace(callee->getDeclContext()))
    return false;
  const clang::TemplateArgumentList *targs =
      callee->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1 ||
      (*targs)[0].getKind() != clang::TemplateArgument::Type)
    return false;
  const clang::CXXRecordDecl *exRD =
      (*targs)[0].getAsType()->getAsCXXRecordDecl();
  return exRD && exRD->getIdentifier() && exRD->getName() == "TryException" &&
         isInFollyNamespace(exRD->getDeclContext());
}

bool isFollyTryExceptionThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isFollyTryExceptionThrowDecl(fd);
  return sym.starts_with("_ZN5folly15throw_exceptionINS_12TryExceptionE");
}

bool isThriftBadOptionalFieldThrowDecl(const clang::FunctionDecl *fd) {
  return fd && fd->getIdentifier() &&
         fd->getName() == "throw_on_bad_optional_field_access" &&
         isInApacheThriftDetailNamespace(fd->getDeclContext());
}

bool isThriftBadUnionFieldThrowDecl(const clang::FunctionDecl *fd) {
  return fd && fd->getIdentifier() &&
         fd->getName() == "throw_on_bad_union_field_access" &&
         isInApacheThriftDetailNamespace(fd->getDeclContext());
}

bool isThriftBadOptionalFieldThrowCall(cir::CallOp call,
                                       mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isThriftBadOptionalFieldThrowDecl(fd);
  return sym ==
         "_ZN6apache6thrift6detail34throw_on_bad_optional_field_accessEv";
}

bool isThriftBadUnionFieldThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isThriftBadUnionFieldThrowDecl(fd);
  return sym.starts_with(
      "_ZN6apache6thrift6detail31throw_on_bad_union_field_access");
}

bool isThriftOptionalFieldRefThrowIfUnset(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "throw_if_unset" &&
         isPrimaryThriftOptionalFieldRef(md->getParent());
}

bool isThriftOptionalBoxedFieldRefThrowIfUnset(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "throw_if_unset" &&
         isPrimaryThriftOptionalBoxedFieldRef(md->getParent());
}

bool isThriftUnionFieldRefThrowIfUnset(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "throw_if_unset" &&
         isPrimaryThriftUnionFieldRef(md->getParent());
}

bool isFollyOptionalRequireValue(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "require_value" &&
         isPrimaryFollyOptional(md->getParent()) &&
         cir::stdlib::isVettedLibraryMember(fd, md->getParent());
}

bool isFollyExpectedRequireValue(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || !md->getIdentifier() || !isPrimaryFollyExpected(md->getParent()) ||
      !cir::stdlib::isVettedLibraryMember(fd, md->getParent()))
    return false;
  if (!md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
      md->getName() == "requireValue")
    return true;
  if (md->isStatic() && md->getNumParams() == 1 &&
      md->getName() == "requireValueMove")
    return true;
  return false;
}

bool isFollyExpectedRequireValueMoveWrapper(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "requireValueMove" &&
         isPrimaryFollyExpected(md->getParent()) &&
         cir::stdlib::isVettedLibraryMember(fd, md->getParent());
}

bool isFollyExpectedRequireError(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "requireError" &&
         isPrimaryFollyExpected(md->getParent()) &&
         cir::stdlib::isVettedLibraryMember(fd, md->getParent());
}

bool isFollyTryThrowUnlessValue(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "throwUnlessValue" &&
         isPrimaryFollyTry(md->getParent()) &&
         cir::stdlib::isVettedLibraryMember(fd, md->getParent());
}

bool isPrimaryStdOptional(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         isStdOrCudaStdRecordNamed(rd, {"optional"});
}

bool isGlibcxxOptionalBaseImpl(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         isStdRecordNamed(rd, {"_Optional_base_impl"});
}

bool isLibcxxOptionalStorageBase(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() &&
         isStdOrCudaStdRecordNamed(rd, {"__optional_storage_base"});
}

bool isSupportedStdContainer(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (isZeroSizedStdArray(rd))
    return false;
  if (rd->getIdentifier() && rd->getName() == "basic_string") {
    // Reject pre-C++11 COW libstdc++ `std::basic_string` (declared directly in
    // `namespace std`, not in an inline ABI namespace such as `__cxx11`,
    // `__1`, `__ndk1`, or `__2`).
    const auto *ns =
        llvm::dyn_cast_if_present<clang::NamespaceDecl>(rd->getDeclContext());
    if (!ns || !ns->isInline() || !ns->getParent()->isStdNamespace())
      return false;
  }
  return true;
}

bool hasPrimaryStdAllocator(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->getTemplateArgs().size() != 3 ||
      spec->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type ||
      spec->getTemplateArgs()[2].getKind() != clang::TemplateArgument::Type)
    return false;
  clang::QualType charTy = spec->getTemplateArgs()[0].getAsType();
  clang::QualType allocTy = spec->getTemplateArgs()[2].getAsType();
  auto *allocSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          allocTy->getAsCXXRecordDecl());
  if (!allocSpec || allocSpec->isExplicitSpecialization() ||
      !allocSpec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !isStdRecordNamed(allocSpec, {"allocator"}) ||
      allocSpec->getTemplateArgs().size() != 1 ||
      allocSpec->getTemplateArgs()[0].getKind() !=
          clang::TemplateArgument::Type)
    return false;
  return rd->getASTContext().hasSameUnqualifiedType(
      allocSpec->getTemplateArgs()[0].getAsType(), charTy);
}

bool isStdOutOfRangeThrowDecl(const clang::FunctionDecl *callee) {
  if (!callee || !callee->getIdentifier())
    return false;
  if (isFollyOutOfRangeThrowDecl(callee))
    return true;
  llvm::StringRef name = callee->getName();
  if (name != "__throw_out_of_range" && name != "__throw_out_of_range_fmt")
    return false;
  if (isInStdOrCudaStdNamespace(callee))
    return true;
  if (auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(callee))
    return isStdRecordNamed(md->getParent(),
                            {"vector", "basic_string", "basic_string_view",
                             "array", "span"}) ||
           isStdOrCudaStdRecordNamed(
               md->getParent(),
               {"basic_string_view", "array", "span", "inplace_vector"});
  return false;
}

bool isStdBadOptionalThrowDecl(const clang::FunctionDecl *callee) {
  return callee && isInStdOrCudaStdNamespace(callee) &&
         callee->getIdentifier() &&
         callee->getName() == "__throw_bad_optional_access";
}

bool isStdBadExpectedThrowDecl(const clang::FunctionDecl *callee) {
  return callee && isInStdOrCudaStdNamespace(callee) &&
         callee->getIdentifier() &&
         callee->getName() == "__throw_bad_expected_access";
}

bool isStdBadVariantThrowDecl(const clang::FunctionDecl *callee) {
  return callee && isInStdOrCudaStdNamespace(callee) &&
         callee->getIdentifier() &&
         callee->getName() == "__throw_bad_variant_access";
}

bool isPrimaryStdVariant(const clang::CXXRecordDecl *rd) {
  if (!isStdOrCudaStdRecordNamed(rd, {"variant"}))
    return false;
  const auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  const auto &args = spec->getTemplateArgs();
  return args.size() == 1 &&
         args[0].getKind() == clang::TemplateArgument::Pack &&
         args[0].pack_size() >= 1;
}

const clang::ClassTemplateSpecializationDecl *
stdVariantParamSpec(const clang::FunctionDecl *fd) {
  if (!fd || !isInStdOrCudaStdNamespace(fd) || fd->getNumParams() != 1)
    return nullptr;
  clang::QualType pty = fd->getParamDecl(0)->getType();
  if (!pty->isReferenceType())
    return nullptr;
  const clang::CXXRecordDecl *rd =
      pty.getNonReferenceType()->getAsCXXRecordDecl();
  if (!isPrimaryStdVariant(rd))
    return nullptr;
  return llvm::cast<clang::ClassTemplateSpecializationDecl>(rd);
}

std::optional<uint64_t> stdVariantTargetIndex(const clang::FunctionDecl *fd) {
  const clang::ClassTemplateSpecializationDecl *spec = stdVariantParamSpec(fd);
  if (!spec)
    return std::nullopt;
  const clang::TemplateArgumentList *targs =
      fd->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1)
    return std::nullopt;
  llvm::ArrayRef<clang::TemplateArgument> pack =
      spec->getTemplateArgs()[0].getPackAsArray();
  const clang::TemplateArgument &first = (*targs)[0];
  if (first.getKind() == clang::TemplateArgument::Integral) {
    const llvm::APSInt &iv = first.getAsIntegral();
    if (iv.isNegative() || iv.getActiveBits() > 64)
      return std::nullopt;
    uint64_t idx = iv.getZExtValue();
    return idx < pack.size() ? std::optional<uint64_t>(idx) : std::nullopt;
  }
  if (first.getKind() == clang::TemplateArgument::Type) {
    clang::QualType target = first.getAsType().getCanonicalType();
    std::optional<uint64_t> found;
    for (uint64_t i = 0; i < pack.size(); ++i) {
      if (pack[i].getKind() != clang::TemplateArgument::Type)
        return std::nullopt;
      if (pack[i].getAsType().getCanonicalType() == target) {
        if (found)
          return std::nullopt; // Ambiguous duplicate alternative type.
        found = i;
      }
    }
    return found;
  }
  return std::nullopt;
}

bool isIdentityStdRefCastDecl(const clang::FunctionDecl *fd) {
  return fd && isInStdOrCudaStdNamespace(fd) && fd->getNumParams() == 1 &&
         fd->getIdentifier() &&
         (fd->getName() == "move" || fd->getName() == "forward" ||
          fd->getName() == "as_const" || fd->getName() == "__addressof" ||
          fd->getName() == "addressof");
}

mlir::Value stripIdentityStdRefCasts(mlir::Value v, mlir::SymbolTable &st) {
  for (unsigned hop = 0; hop < 4 && v; ++hop) {
    auto call = v.getDefiningOp<cir::CallOp>();
    if (!call || call.isIndirect() || call.getException() ||
        !call.getCleanup().empty() || call.getArgOperands().size() != 1)
      break;
    auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    if (!callee || !isIdentityStdRefCastDecl(getFunctionDecl(callee)))
      break;
    v = call.getArgOperands()[0];
  }
  return v;
}

bool isStdOutOfRangeThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isStdOutOfRangeThrowDecl(fd);
  if (sym == "_ZSt24__throw_out_of_range_fmtPKcz" ||
      sym == "_ZSt20__throw_out_of_rangePKc" ||
      sym.starts_with("_ZN5folly15throw_exceptionISt12out_of_range"))
    return true;
  return (sym.starts_with("_ZNSt") || sym.starts_with("_ZNKSt") ||
          sym.starts_with("_ZN4cuda3std")) &&
         (sym.contains("20__throw_out_of_range") ||
          sym.contains("24__throw_out_of_range_fmt"));
}

bool isStdBadOptionalThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isStdBadOptionalThrowDecl(fd);
  if (sym == "_ZSt27__throw_bad_optional_accessv")
    return true;
  return (sym.starts_with("_ZNSt") || sym.starts_with("_ZN4cuda3std")) &&
         sym.contains("27__throw_bad_optional_access");
}

bool isStdBadExpectedThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isStdBadExpectedThrowDecl(fd);
  return (sym.starts_with("_ZNSt") || sym.starts_with("_ZN4cuda3std")) &&
         sym.contains("27__throw_bad_expected_access");
}

bool isStdBadExpectedDirectThrow(cir::ThrowOp th) {
  return th && !th.rethrows() && th.getTypeInfoAttr() &&
         th.getTypeInfoAttr().getValue().starts_with(
             "_ZTISt19bad_expected_access");
}

bool isStdBadExpectedCxaThrowCall(cir::CallOp call) {
  if (!call || call.isIndirect() ||
      call.getCalleeAttr().getValue() != "__cxa_throw" ||
      call.getArgOperands().size() < 2)
    return false;
  mlir::Value rtti = call.getArgOperands()[1];
  if (auto bc = rtti.getDefiningOp<cir::CastOp>();
      bc && bc.getKind() == cir::CastKind::bitcast)
    rtti = bc.getSrc();
  auto gg = rtti.getDefiningOp<cir::GetGlobalOp>();
  return gg && gg.getName().starts_with("_ZTISt19bad_expected_access");
}

bool isStdBadExpectedAccessType(clang::QualType qt) {
  const clang::CXXRecordDecl *rd = qt->getAsCXXRecordDecl();
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  return spec && !spec->isExplicitSpecialization() &&
         isStdRecordNamed(rd, {"bad_expected_access"});
}

bool isStdBadVariantThrowCall(cir::CallOp call, mlir::SymbolTable &st) {
  if (!call || call.isIndirect())
    return false;
  llvm::StringRef sym = call.getCalleeAttr().getValue();
  if (auto callee = st.lookup<cir::FuncOp>(sym))
    if (const clang::FunctionDecl *fd = getFunctionDecl(callee))
      return isStdBadVariantThrowDecl(fd);
  if (sym.starts_with("_ZSt26__throw_bad_variant_access"))
    return true;
  return (sym.starts_with("_ZNSt") || sym.starts_with("_ZN4cuda3std")) &&
         sym.contains("26__throw_bad_variant_access");
}

bool isGlibcxxVectorRangeCheck(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier())
    return false;
  if (md->getName() == "_M_range_check" && md->getNumParams() == 1 &&
      md->getParamDecl(0)->getType()->isUnsignedIntegerType())
    return (isStdRecordNamed(md->getParent(), {"vector"}) &&
            isSupportedStdContainer(md->getParent())) ||
           isPrimaryStdDeque(md->getParent());
  if (md->getName() == "_M_check" && md->getNumParams() == 2 &&
      md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
      md->getParamDecl(1)->getType()->isPointerType() &&
      stdBitsetExtent(md->getParent()))
    return true;
  return false;
}

/// True when `v` is the function's `idx`-th parameter or a load from its
/// single-store parameter alloca.
/// Resolves `ld` from a local `cir::AllocaOp` to the value stored into it.
/// When `ld` is directly in a predecessor-free function entry block, uses of
/// `slot` strictly after `ld` (such as `__pos += ...` or `__sz += __n` later
/// in `libc++`'s `basic_string::insert`/`replace`) cannot affect `ld`, so only
/// uses preceding `ld` must be non-escaping entry-block accesses.
static mlir::Value getLoadedLocalSlotValue(cir::LoadOp ld, cir::FuncOp fn) {
  if (!ld || ld.getIsVolatile() || ld.getMemOrder())
    return {};
  auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot)
    return {};
  mlir::Block *ldBlock = ld->getBlock();
  mlir::Block *entryBlock = nullptr;
  if (!fn.getBody().empty()) // debug-ops: entry block address only
    entryBlock = &fn.getBody().front();
  bool inEntryBlock =
      entryBlock && ldBlock == entryBlock && ldBlock->hasNoPredecessors();
  cir::StoreOp defStore;
  for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (u == ld.getOperation())
      continue;
    if (inEntryBlock) {
      mlir::Operation *anc = ldBlock->findAncestorOpInBlock(*u);
      if (anc && !anc->isBeforeInBlock(ld))
        continue;
    }
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
      continue;
    if (auto l = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (l.getAddr() != slot.getResult() || l.getIsVolatile() ||
          l.getMemOrder())
        return {};
      continue;
    }
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder())
        return {};
      if (inEntryBlock) {
        if (st->getBlock() != ldBlock || !st->isBeforeInBlock(ld))
          return {};
        if (!defStore || defStore->isBeforeInBlock(st))
          defStore = st;
      } else {
        if (defStore)
          return {};
        bool dominates = false;
        if (st->getBlock() == ldBlock) {
          dominates = st->isBeforeInBlock(ld);
        } else if (entryBlock && entryBlock->hasNoPredecessors() &&
                   st->getBlock() == entryBlock) {
          mlir::Operation *anc = entryBlock->findAncestorOpInBlock(*ld);
          dominates = !anc || st->isBeforeInBlock(anc);
        }
        if (!dominates)
          return {};
        defStore = st;
      }
      continue;
    }
    return {};
  }
  return defStore ? defStore.getValue() : mlir::Value();
}

bool isFuncParamValue(mlir::Value v, cir::FuncOp fn, unsigned idx) {
  if (fn.getBody().empty() || fn.getBody().front().getNumArguments() <= idx)
    return false;
  mlir::Value arg = fn.getBody().front().getArgument(idx);
  for (unsigned hop = 0; hop < 3; ++hop) {
    if (v == arg)
      return true;
    auto ld = v.getDefiningOp<cir::LoadOp>();
    mlir::Value stored = getLoadedLocalSlotValue(ld, fn);
    if (!stored)
      return false;
    v = stored;
  }
  return v == arg;
}

/// Verifies that a throw-only block/region contains strictly `throwCall` (with
/// no non-empty cleanup), `cir.unreachable` (or, for `std::expected::value()`
/// where libc++'s `__throw_bad_expected_access` omits `[[noreturn]]`, an empty
/// `cir.yield` with no side-effecting ops after `throwCall`), and
/// pure/read-only ops (including `size()` observers for
/// `__throw_out_of_range_fmt`, or `this->error()` / `std::as_const` /
/// `std::move` for `std::expected::value`).
bool isLibcxxExpectedBase(const clang::CXXRecordDecl *baseRD,
                          const clang::CXXRecordDecl *expectedRD) {
  return baseRD && expectedRD && isPrimaryStdExpected(expectedRD) &&
         isStdRecordNamed(baseRD,
                          {"__expected_base", "__expected_void_base"}) &&
         expectedRD->hasDefinition() && baseRD->hasDefinition() &&
         expectedRD->isDerivedFrom(baseRD);
}

bool isPureThrowBlock(mlir::Block &block, cir::CallOp throwCall,
                      mlir::SymbolTable &st, cir::FuncOp enclosingFn = {},
                      const clang::CXXRecordDecl *expectedRD = nullptr) {
  bool allowExpected = expectedRD != nullptr;
  bool isNonstdExp = allowExpected && isPrimaryNonstdExpected(expectedRD);
  mlir::Operation *term = block.getTerminator();
  if (!mlir::isa<cir::UnreachableOp>(term)) {
    auto y =
        allowExpected ? mlir::dyn_cast<cir::YieldOp>(term) : cir::YieldOp{};
    if (!y ||
        (y.getNumOperands() != 0 && !(isNonstdExp && y.getNumOperands() == 1)))
      return false;
  }
  unsigned throwCount = 0;
  bool seenThrow = false;
  bool ok = true;
  std::function<void(mlir::Block &)> verifyBlock = [&](mlir::Block &b) {
    for (mlir::Operation &op : b) {
      if (!ok)
        return;
      if (&op == throwCall.getOperation()) {
        if (throwCall->hasAttr("cir.share_synthetic_cleanup")) {
          ok = false;
          return;
        }
        if (!throwCall.getCleanup().empty()) {
          if (!llvm::hasSingleElement(throwCall.getCleanup()) ||
              !llvm::hasSingleElement(throwCall.getCleanup().front()) ||
              !mlir::isa<cir::YieldOp>(
                  throwCall.getCleanup().front().front())) {
            ok = false;
            return;
          }
        }
        ++throwCount;
        seenThrow = true;
        continue;
      }
      if (seenThrow) {
        if (mlir::isa<cir::LifetimeEndOp, cir::YieldOp, cir::UnreachableOp>(op))
          continue;
        if (isNonstdExp) {
          if (mlir::isa<cir::GetMemberOp, cir::BaseClassAddrOp>(op))
            continue;
          if (auto c = mlir::dyn_cast<cir::CallOp>(op);
              c && !c.isIndirect() && !c.getException() &&
              c.getCleanup().empty() && c.getArgOperands().size() == 1) {
            auto callee = st.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
            auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                callee ? getFunctionDecl(callee) : nullptr);
            if (md && !md->isStatic() && md->getNumParams() == 0 &&
                md->getIdentifier() && md->getName() == "value" &&
                md->getParent()->getIdentifier() &&
                md->getParent()->getName() == "storage_t_impl" &&
                isInNonstdExpectedLiteDetailNamespace(
                    md->getParent()->getDeclContext()))
              continue;
          }
        }
        ok = false;
        return;
      }
      if (auto tryOp = mlir::dyn_cast<cir::TryOp>(op)) {
        if (!isSyntheticTerminateTry(tryOp) ||
            !tryOp.getTryRegion().hasOneBlock()) {
          ok = false;
          return;
        }
        verifyBlock(tryOp.getTryRegion().front());
        continue;
      }
      if (mlir::isa<cir::ConstantOp, cir::CastOp, cir::GetMemberOp,
                    cir::BaseClassAddrOp, cir::YieldOp, cir::UnreachableOp,
                    cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        continue;
      if (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(&op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (ld.getIsVolatile() || ld.getMemOrder()) {
          ok = false;
          return;
        }
        continue;
      }
      if (auto c = mlir::dyn_cast<cir::CallOp>(op)) {
        if (c.isIndirect() || c.getException() || !c.getCleanup().empty() ||
            c.getArgOperands().size() != 1) {
          ok = false;
          return;
        }
        auto callee = st.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
        const clang::FunctionDecl *cfd =
            callee ? getFunctionDecl(callee) : nullptr;
        if (allowExpected && isIdentityStdRefCastDecl(cfd))
          continue;
        auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(cfd);
        if (isNonstdExp && md && !md->isStatic() && md->getNumParams() == 0 &&
            md->getIdentifier() && md->getName() == "error" &&
            md->getParent()->getIdentifier() &&
            md->getParent()->getName() == "storage_t_impl" &&
            isInNonstdExpectedLiteDetailNamespace(
                md->getParent()->getDeclContext()))
          continue;
        if (allowExpected && md && !md->isStatic() && md->getNumParams() == 0 &&
            md->getIdentifier()) {
          mlir::Value recv = c.getArgOperands()[0];
          if (md->getName() == "error" && md->getParent() == expectedRD &&
              isFuncParamValue(recv, enclosingFn, 0))
            continue;
          if (md->getName() == "__unex" &&
              isLibcxxExpectedBase(md->getParent(), expectedRD)) {
            if (auto bca = recv.getDefiningOp<cir::BaseClassAddrOp>();
                bca && isFuncParamValue(bca.getDerivedAddr(), enclosingFn, 0))
              continue;
          }
        }
        if (!md || !md->isConst() || !md->getIdentifier() ||
            md->getName() != "size" ||
            (!isStdRecordNamed(md->getParent(),
                               {"vector", "deque", "basic_string",
                                "basic_string_view", "array", "span",
                                "bitset"}) &&
             !isStdOrCudaStdRecordNamed(md->getParent(),
                                        {"basic_string_view", "array", "span",
                                         "bitset", "inplace_vector"}))) {
          ok = false;
          return;
        }
        continue;
      }
      ok = false;
      return;
    }
  };
  verifyBlock(block);
  return ok && throwCount == 1;
}

/// True when `cond` checks `arg1 >= size` (when `!allowEqual && throwOnTrue`),
/// `arg1 < size` (`!allowEqual && !throwOnTrue`), `arg1 > size`
/// (`allowEqual && throwOnTrue`), or `arg1 <= size` (`allowEqual &&
/// !throwOnTrue`) for `fn`'s container `at()` / `substr()` / `subpiece()` /
/// `_M_range_check()`.
bool isBoundsThrowCond(mlir::Value cond, bool throwOnTrue, cir::FuncOp fn,
                       const clang::CXXRecordDecl *rd, mlir::SymbolTable &st,
                       bool allowEqual = false, unsigned posArgIdx = 1,
                       unsigned objArgIdx = 0) {
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
    cond = ex.getVal();
  auto cmp = cond.getDefiningOp<cir::CmpOp>();
  if (!cmp)
    return false;
  cir::CmpOpKind expected =
      allowEqual ? (throwOnTrue ? cir::CmpOpKind::gt : cir::CmpOpKind::le)
                 : (throwOnTrue ? cir::CmpOpKind::ge : cir::CmpOpKind::lt);
  cir::CmpOpKind flippedExpected =
      allowEqual ? (throwOnTrue ? cir::CmpOpKind::lt : cir::CmpOpKind::ge)
                 : (throwOnTrue ? cir::CmpOpKind::le : cir::CmpOpKind::gt);
  mlir::Value rhs;
  if (cmp.getKind() == expected &&
      isFuncParamValue(cmp.getLhs(), fn, posArgIdx))
    rhs = cmp.getRhs();
  else if (cmp.getKind() == flippedExpected &&
           isFuncParamValue(cmp.getRhs(), fn, posArgIdx))
    rhs = cmp.getLhs();
  else
    return false;
  // Step through a local `alloca` holding `size()` (e.g.
  // `size_type __sz = size(); if (__pos1 > __sz) __throw_out_of_range();`).
  if (auto ld = rhs.getDefiningOp<cir::LoadOp>()) {
    if (mlir::Value stored = getLoadedLocalSlotValue(ld, fn))
      rhs = stored;
  }
  // 1. `obj->size()` call.
  if (auto call = rhs.getDefiningOp<cir::CallOp>()) {
    if (call.isIndirect() || call.getException() ||
        !call.getCleanup().empty() || call.getArgOperands().size() != 1 ||
        !isFuncParamValue(call.getArgOperands()[0], fn, objArgIdx))
      return false;
    auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    return md && md->isConst() && md->getIdentifier() &&
           md->getName() == "size" &&
           md->getParent()->getCanonicalDecl() == rd->getCanonicalDecl();
  }
  // 2. Direct load of `_M_len` / `__size_` field of `obj` (basic_string_view).
  if (auto ld = rhs.getDefiningOp<cir::LoadOp>()) {
    if (ld.getIsVolatile() || ld.getMemOrder())
      return false;
    if (auto gm = ld.getAddr().getDefiningOp<cir::GetMemberOp>()) {
      llvm::StringRef fname = gm.getName();
      return isFuncParamValue(gm.getAddr(), fn, objArgIdx) &&
             (fname == "_M_len" || fname == "__size_") &&
             isStdOrCudaStdRecordNamed(rd, {"basic_string_view"});
    }
    return false;
  }
  // 3. Compile-time constant `N` matching `std::array<T, N>` or
  // `std::bitset<N>`.
  if (auto c = rhs.getDefiningOp<cir::ConstantOp>()) {
    auto ia = mlir::dyn_cast<cir::IntAttr>(c.getValue());
    if (!ia)
      return false;
    if (std::optional<uint64_t> bs = stdBitsetExtent(rd))
      return ia.getUInt() == *bs;
    auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
    if (!spec || !isStdOrCudaStdRecordNamed(rd, {"array"}) ||
        spec->getTemplateArgs().size() != 2 ||
        spec->getTemplateArgs()[1].getKind() !=
            clang::TemplateArgument::Integral)
      return false;
    llvm::APSInt n = spec->getTemplateArgs()[1].getAsIntegral();
    return n.isUnsigned() && !n.isZero() && n.getBitWidth() <= 64 &&
           ia.getUInt() == n.getZExtValue();
  }
  return false;
}

/// True when `cond` checks `!engaged` (when `throwOnTrue`) or `engaged` (when
/// `!throwOnTrue`) on `std::optional`'s `this`.
bool isOptionalThrowCond(mlir::Value cond, bool throwOnTrue, cir::FuncOp fn,
                         mlir::SymbolTable &st) {
  mlir::Value engaged = cond;
  if (throwOnTrue) {
    auto un = cond.getDefiningOp<cir::UnaryOp>();
    if (!un || un.getKind() != cir::UnaryOpKind::Not)
      return false;
    engaged = un.getInput();
  }
  auto call = engaged.getDefiningOp<cir::CallOp>();
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call.getArgOperands().size() != 1)
    return false;
  mlir::Value obj = call.getArgOperands()[0];
  if (auto bca = obj.getDefiningOp<cir::BaseClassAddrOp>())
    obj = bca.getDerivedAddr();
  if (!isFuncParamValue(obj, fn, 0))
    return false;
  auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  if (!md || !md->isConst() || !md->getIdentifier())
    return false;
  return (md->getName() == "_M_is_engaged" &&
          isGlibcxxOptionalBaseImpl(md->getParent())) ||
         (md->getName() == "has_value" &&
          (isPrimaryStdOptional(md->getParent()) ||
           isLibcxxOptionalStorageBase(md->getParent())));
}

/// True when `cond` checks `!has_value` (when `throwOnTrue`) or `has_value`
/// (when `!throwOnTrue`) on `std::expected<T, E>` / `std::expected<void, E>`'s
/// `this` (either direct `__has_val_`/`_M_has_value` load or
/// `this->has_value()`).
bool isExpectedThrowCond(mlir::Value cond, bool throwOnTrue, cir::FuncOp fn,
                         const clang::CXXRecordDecl *rd,
                         mlir::SymbolTable &st) {
  bool isFollyTry = isPrimaryFollyTry(rd);
  if (!isPrimaryStdExpected(rd) && !isPrimaryNonstdExpected(rd) && !isFollyTry)
    return false;
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
    cond = ex.getVal();
  mlir::Value engaged = cond;
  if (throwOnTrue) {
    auto un = cond.getDefiningOp<cir::UnaryOp>();
    if (!un || un.getKind() != cir::UnaryOpKind::Not)
      return false;
    engaged = un.getInput();
  }
  if (!isFollyTry) {
    if (auto ld = engaged.getDefiningOp<cir::LoadOp>()) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return false;
      auto gm = ld.getAddr().getDefiningOp<cir::GetMemberOp>();
      return gm &&
             (gm.getName() == "__has_val_" || gm.getName() == "_M_has_value") &&
             isFuncParamValue(gm.getAddr(), fn, 0);
    }
  }
  auto call = engaged.getDefiningOp<cir::CallOp>();
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call.getArgOperands().size() != 1)
    return false;
  mlir::Value recv = call.getArgOperands()[0];
  bool viaBase = false;
  if (auto bca = recv.getDefiningOp<cir::BaseClassAddrOp>()) {
    recv = bca.getDerivedAddr();
    viaBase = true;
  }
  if (!isFuncParamValue(recv, fn, 0))
    return false;
  auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0 ||
      !md->getIdentifier())
    return false;
  if (!viaBase) {
    llvm::StringRef expectedName = isFollyTry ? "hasException" : "has_value";
    return (!isFollyTry || !md->getTemplateSpecializationArgs()) &&
           md->getName() == expectedName && md->getParent() == rd;
  }
  return !isFollyTry && md->getName() == "__has_val" &&
         isLibcxxExpectedBase(md->getParent(), rd);
}

struct RemovableThrowCheck {
  cir::IfOp ifOp;
  cir::TernaryOp ternaryOp;
  bool ternaryThrowsInTrue = false;
  bool earlyReturnIf = false;
  explicit operator bool() const { return bool(ifOp) || bool(ternaryOp); }
};

/// Recognizes GCC `libstdc++`'s inverted early-return check pattern:
///   `if (engaged) { ... return val; } <throw_tail>; unreachable;`
/// used by `std::optional<T>::value()` (`__throw_bad_optional_access()`) and
/// `std::expected<T/void, E>::value()` (`cir.scope { ... cir.throw ... }`).
RemovableThrowCheck
findEarlyReturnThrowCheck(mlir::Operation *throwOp, cir::FuncOp fn,
                          const clang::CXXRecordDecl *rd, bool isOptional,
                          bool isStdExpected, mlir::SymbolTable &st) {
  if ((!isOptional && !isStdExpected) || !throwOp ||
      !fn.getBody().hasOneBlock())
    return {};
  mlir::Block &entry = fn.getBody().front();
  mlir::Operation *tailOp = throwOp;
  while (tailOp && tailOp->getBlock() != &entry)
    tailOp = tailOp->getParentOp();
  if (!tailOp || tailOp->getBlock() != &entry)
    return {};
  if (tailOp != throwOp && !mlir::isa<cir::ScopeOp>(tailOp))
    return {};
  bool entryEndsUnreachable = mlir::isa<cir::UnreachableOp>(
      entry.getTerminator()); // debug-ops: terminator
  bool scopeEndsUnreachable = false;
  if (auto sc = mlir::dyn_cast<cir::ScopeOp>(tailOp);
      sc && sc.getScopeRegion().hasOneBlock()) {
    scopeEndsUnreachable = mlir::isa<cir::UnreachableOp>(
        sc.getScopeRegion().front().getTerminator()); // debug-ops: terminator
  }
  if (!entryEndsUnreachable &&
      !(scopeEndsUnreachable &&
        mlir::isa<cir::ReturnOp>(
            entry.getTerminator()) &&                  // debug-ops: terminator
        entry.getTerminator()->getNumOperands() == 0)) // debug-ops: terminator
    return {};
  auto ifOp = mlir::dyn_cast_or_null<cir::IfOp>(cir::prevNonDebugOp(tailOp));
  if (!ifOp || ifOp->getNumResults() != 0 || !ifOp.getElseRegion().empty() ||
      !ifOp.getThenRegion().hasOneBlock() ||
      !mlir::isa<cir::ReturnOp>(ifOp.getThenRegion()
                                    .front()
                                    .getTerminator())) // debug-ops: terminator
    return {};
  // Ensure every non-debug op after `ifOp` is strictly `tailOp`, lifetime end,
  // or the dead post-throw terminator (`cir.unreachable` or void `cir.return`).
  for (mlir::Operation *cur = cir::nextNonDebugOp(ifOp); cur;
       cur = cir::nextNonDebugOp(cur)) {
    if (cur == tailOp ||
        mlir::isa<cir::UnreachableOp, cir::LifetimeEndOp>(cur) ||
        (scopeEndsUnreachable && mlir::isa<cir::ReturnOp>(cur) &&
         cur->getNumOperands() == 0))
      continue;
    return {};
  }
  bool condOk = isStdExpected
                    ? isExpectedThrowCond(ifOp.getCondition(),
                                          /*throwOnTrue=*/false, fn, rd, st)
                    : isOptionalThrowCond(ifOp.getCondition(),
                                          /*throwOnTrue=*/false, fn, st);
  if (!condOk)
    return {};
  return {ifOp, {}, false, /*earlyReturnIf=*/true};
}

RemovableThrowCheck
findRemovableThrowCheck(cir::CallOp throwCall, cir::FuncOp fn,
                        const clang::CXXRecordDecl *rd, bool isOptional,
                        mlir::SymbolTable &st, bool allowEqual = false,
                        bool isStdExpected = false, unsigned posArgIdx = 1,
                        unsigned objArgIdx = 0) {
  const clang::CXXRecordDecl *expectedRD = isStdExpected ? rd : nullptr;
  if (auto ifOp = throwCall->getParentOfType<cir::IfOp>()) {
    bool elseOk = ifOp.getElseRegion().empty();
    if (!elseOk && ifOp.getElseRegion().hasOneBlock()) {
      auto y = mlir::dyn_cast<cir::YieldOp>(
          ifOp.getElseRegion().front().getTerminator());
      elseOk = y && y.getNumOperands() == 0;
    }
    bool thenOk = !ifOp.getThenRegion().empty() &&
                  throwCall->getBlock() == &ifOp.getThenRegion().front() &&
                  isPureThrowBlock(ifOp.getThenRegion().front(), throwCall, st,
                                   fn, expectedRD);
    if (thenOk && !ifOp.getThenRegion().hasOneBlock()) {
      for (mlir::Block &b : llvm::drop_begin(ifOp.getThenRegion().getBlocks()))
        if (!b.hasNoPredecessors())
          thenOk = false;
    }
    if (ifOp->getNumResults() == 0 && elseOk && thenOk) {
      bool condOk =
          isStdExpected
              ? isExpectedThrowCond(ifOp.getCondition(), true, fn, rd, st)
          : isOptional
              ? isOptionalThrowCond(ifOp.getCondition(), true, fn, st)
              : isBoundsThrowCond(ifOp.getCondition(), true, fn, rd, st,
                                  allowEqual, posArgIdx, objArgIdx);
      if (condOk)
        return {ifOp, {}, false};
    }
  }
  if (auto tern = throwCall->getParentOfType<cir::TernaryOp>()) {
    if (tern->getNumResults() == 1) {
      bool inTrue = !tern.getTrueRegion().empty() &&
                    throwCall->getBlock() == &tern.getTrueRegion().front();
      bool inFalse = !tern.getFalseRegion().empty() &&
                     throwCall->getBlock() == &tern.getFalseRegion().front();
      if (inTrue || inFalse) {
        mlir::Region &throwReg =
            inTrue ? tern.getTrueRegion() : tern.getFalseRegion();
        mlir::Region &keepReg =
            inTrue ? tern.getFalseRegion() : tern.getTrueRegion();
        if (keepReg.hasOneBlock() &&
            mlir::isa<cir::YieldOp>(keepReg.front().getTerminator()) &&
            keepReg.front().getTerminator()->getNumOperands() == 1 &&
            isPureThrowBlock(throwReg.front(), throwCall, st, fn, expectedRD)) {
          bool condOk =
              isStdExpected
                  ? isExpectedThrowCond(tern.getCond(), inTrue, fn, rd, st)
              : isOptional
                  ? isOptionalThrowCond(tern.getCond(), inTrue, fn, st)
                  : isBoundsThrowCond(tern.getCond(), inTrue, fn, rd, st,
                                      allowEqual, posArgIdx, objArgIdx);
          if (condOk)
            return {{}, tern, inTrue};
        }
      }
    }
  }
  if (isOptional || isStdExpected) {
    if (auto early = findEarlyReturnThrowCheck(throwCall, fn, rd, isOptional,
                                               isStdExpected, st))
      return early;
  }
  return {};
}

/// True when `cond` checks `!this->storage_.hasValue` inside
/// `folly::Optional<T>::require_value()`.
bool isFollyOptionalRequireCond(mlir::Value cond, cir::FuncOp fn) {
  auto un = cond.getDefiningOp<cir::UnaryOp>();
  if (!un || un.getKind() != cir::UnaryOpKind::Not)
    return false;
  auto ld = un.getInput().getDefiningOp<cir::LoadOp>();
  if (!ld || ld.getIsVolatile() || ld.getMemOrder())
    return false;
  auto gmHas = ld.getAddr().getDefiningOp<cir::GetMemberOp>();
  if (!gmHas || gmHas.getName() != "hasValue")
    return false;
  auto gmStorage = gmHas.getAddr().getDefiningOp<cir::GetMemberOp>();
  if (!gmStorage || gmStorage.getName() != "storage_")
    return false;
  mlir::Value obj = gmStorage.getAddr();
  if (auto bca = obj.getDefiningOp<cir::BaseClassAddrOp>())
    obj = bca.getDerivedAddr();
  return isFuncParamValue(obj, fn, 0);
}

/// True when `cond` checks `!this->bitref_` (via `BitRef::operator bool()`)
/// inside `apache::thrift::optional_field_ref<T>::throw_if_unset()`.
bool isThriftOptionalFieldRefRequireCond(mlir::Value cond, cir::FuncOp fn,
                                         mlir::SymbolTable &st) {
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
    cond = ex.getVal();
  auto un = cond.getDefiningOp<cir::UnaryOp>();
  if (!un || un.getKind() != cir::UnaryOpKind::Not)
    return false;
  auto call = un.getInput().getDefiningOp<cir::CallOp>();
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call.getArgOperands().size() != 1)
    return false;
  auto gm = call.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>();
  if (!gm || gm.getName() != "bitref_" ||
      !isFuncParamValue(gm.getAddr(), fn, 0))
    return false;
  auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *conv = llvm::dyn_cast_or_null<clang::CXXConversionDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  return conv && !conv->isStatic() && conv->isConst() &&
         conv->getConversionType()->isBooleanType() &&
         isPrimaryThriftBitRef(conv->getParent());
}

/// True when `cond` checks `!this->has_value()` inside
/// `apache::thrift::union_field_ref<T, Alloc>::throw_if_unset()`.
bool isThriftUnionFieldRefRequireCond(mlir::Value cond, cir::FuncOp fn,
                                      const clang::CXXRecordDecl *rd,
                                      mlir::SymbolTable &st) {
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
    cond = ex.getVal();
  auto un = cond.getDefiningOp<cir::UnaryOp>();
  if (!un || un.getKind() != cir::UnaryOpKind::Not)
    return false;
  auto call = un.getInput().getDefiningOp<cir::CallOp>();
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call.getArgOperands().size() != 1 ||
      !isFuncParamValue(call.getArgOperands()[0], fn, 0))
    return false;
  auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == "has_value" &&
         md->getParent() == rd;
}

/// True when `cond` checks `!arg0.hasValue()` (when `!wantError`) or
/// `!arg0.hasError()` (when `wantError`) inside
/// `folly::Expected<V, E>::requireValue{,Move}` / `requireError`.
bool isFollyExpectedRequireCond(mlir::Value cond, cir::FuncOp fn,
                                const clang::CXXRecordDecl *rd,
                                mlir::SymbolTable &st, bool wantError = false) {
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
    cond = ex.getVal();
  auto un = cond.getDefiningOp<cir::UnaryOp>();
  if (!un || un.getKind() != cir::UnaryOpKind::Not)
    return false;
  auto call = un.getInput().getDefiningOp<cir::CallOp>();
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call.getArgOperands().size() != 1 ||
      !isFuncParamValue(call.getArgOperands()[0], fn, 0))
    return false;
  auto callee = st.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  llvm::StringRef expectedName = wantError ? "hasError" : "hasValue";
  return md && !md->isStatic() && md->isConst() && md->getNumParams() == 0 &&
         md->getIdentifier() && md->getName() == expectedName &&
         md->getParent() == rd;
}

bool isStdSpanSubspan(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  return md && !md->isStatic() && md->isConst() &&
         isStdOrCudaStdRecordNamed(md->getParent(), {"span"}) &&
         md->getIdentifier() && md->getName() == "subspan" &&
         md->getNumParams() == 2 &&
         md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
         md->getParamDecl(1)->getType()->isUnsignedIntegerType();
}

/// Returns the compile-time required minimum `size()` for C++20 `std::span`
/// static-count / static-offset subview templates:
///   - `span::first<Count>()` -> `Count`
///   - `span::last<Count>()`  -> `Count`
///   - `span::subspan<Offset, Count = dynamic_extent>()` (when `Count ==
///     dynamic_extent`, which emits a single `_Offset <= size()` check in both
///     `libstdc++` and `libc++`) -> `Offset`.
bool isStandardStdSpanRecord(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->isExplicitSpecialization() ||
      !isStdOrCudaStdRecordNamed(rd, {"span"}) ||
      spec->getTemplateArgs().size() != 2)
    return false;
  auto from = spec->getSpecializedTemplateOrPartial();
  if (from.is<clang::ClassTemplateDecl *>())
    return true;
  auto *partial =
      from.dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>();
  if (!partial)
    return false;
  const auto &pArgs = partial->getTemplateArgs();
  if (pArgs.size() != 2 ||
      pArgs[0].getKind() != clang::TemplateArgument::Type ||
      pArgs[1].getKind() != clang::TemplateArgument::Integral)
    return false;
  clang::QualType t0 = pArgs[0].getAsType().getCanonicalType();
  if (t0.hasQualifiers() || !llvm::isa<clang::TemplateTypeParmType>(t0))
    return false;
  llvm::APSInt ext = pArgs[1].getAsIntegral();
  return ext.isUnsigned() && ext.isAllOnes();
}

std::optional<uint64_t>
stdSpanStaticSliceMinSize(const clang::FunctionDecl *fd,
                          bool *hasStaticCount = nullptr) {
  if (hasStaticCount)
    *hasStaticCount = false;
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0 ||
      !md->getIdentifier() || !isStandardStdSpanRecord(md->getParent()))
    return std::nullopt;
  const clang::TemplateArgumentList *targs =
      md->getTemplateSpecializationArgs();
  if (!targs)
    return std::nullopt;
  llvm::StringRef name = md->getName();
  if ((name == "first" || name == "last") && targs->size() == 1 &&
      (*targs)[0].getKind() == clang::TemplateArgument::Integral) {
    llvm::APSInt cnt = (*targs)[0].getAsIntegral();
    if (!cnt.isUnsigned() || cnt.getBitWidth() > 64)
      return std::nullopt;
    return cnt.getZExtValue();
  }
  if (name == "subspan" && targs->size() == 2 &&
      (*targs)[0].getKind() == clang::TemplateArgument::Integral &&
      (*targs)[1].getKind() == clang::TemplateArgument::Integral) {
    llvm::APSInt off = (*targs)[0].getAsIntegral();
    llvm::APSInt cnt = (*targs)[1].getAsIntegral();
    if (!off.isUnsigned() || off.getBitWidth() > 64 || !cnt.isUnsigned() ||
        cnt.getBitWidth() > 64 || off.getBitWidth() != cnt.getBitWidth())
      return std::nullopt;
    uint64_t o = off.getZExtValue();
    if (cnt.isAllOnes())
      return o;
    uint64_t c = cnt.getZExtValue();
    unsigned bits = off.getBitWidth();
    uint64_t maxVal = bits == 64 ? std::numeric_limits<uint64_t>::max()
                                 : ((1ULL << bits) - 1);
    if (o > maxVal - c)
      return std::nullopt;
    if (hasStaticCount)
      *hasStaticCount = true;
    return o + c;
  }
  return std::nullopt;
}

bool isStdSpanStaticSubspanWithCount(const clang::FunctionDecl *fd,
                                     bool *hasZeroBound = nullptr) {
  if (hasZeroBound)
    *hasZeroBound = false;
  bool hasCount = false;
  if (!stdSpanStaticSliceMinSize(fd, &hasCount) || !hasCount)
    return false;
  if (hasZeroBound) {
    const auto *targs =
        llvm::cast<clang::CXXMethodDecl>(fd)->getTemplateSpecializationArgs();
    *hasZeroBound = (*targs)[0].getAsIntegral().isZero() ||
                    (*targs)[1].getAsIntegral().isZero();
  }
  return true;
}

/// True when `fd` is `std::basic_string(const basic_string &src, size_type pos
/// [, size_type n][, const std::allocator<...> &])` on a primary-allocator
/// `std::basic_string`.
bool isStdStringSubstrCtor(const clang::FunctionDecl *fd) {
  auto *ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(fd);
  if (!ctor || !isStdRecordNamed(ctor->getParent(), {"basic_string"}) ||
      !isSupportedStdContainer(ctor->getParent()) ||
      !hasPrimaryStdAllocator(ctor->getParent()))
    return false;
  unsigned n = ctor->getNumParams();
  if (n < 2 || n > 4)
    return false;
  clang::QualType p0 = ctor->getParamDecl(0)->getType();
  const clang::CXXRecordDecl *p0RD =
      p0.getNonReferenceType()->getAsCXXRecordDecl();
  if (!p0->isLValueReferenceType() ||
      !p0.getNonReferenceType().isConstQualified() || !p0RD ||
      p0RD->getCanonicalDecl() != ctor->getParent()->getCanonicalDecl())
    return false;
  if (!ctor->getParamDecl(1)->getType()->isUnsignedIntegerType())
    return false;
  auto isConstStdAllocRef = [](clang::QualType ty) {
    if (!ty->isLValueReferenceType() ||
        !ty.getNonReferenceType().isConstQualified())
      return false;
    const clang::CXXRecordDecl *rd =
        ty.getNonReferenceType()->getAsCXXRecordDecl();
    return rd && isStdRecordNamed(rd, {"allocator"});
  };
  if (n == 2)
    return true;
  if (n == 3)
    return ctor->getParamDecl(2)->getType()->isUnsignedIntegerType() ||
           isConstStdAllocRef(ctor->getParamDecl(2)->getType());
  return ctor->getParamDecl(2)->getType()->isUnsignedIntegerType() &&
         isConstStdAllocRef(ctor->getParamDecl(3)->getType());
}

/// True when `fd` is a `folly::Range<T *>` sub-slice constructor
/// `Range(const Src &, pos[, len])` whose bounds check tests `pos <=
/// src.size()` against a supported container or `folly::Range<T *>` source.
/// Returns `Src`'s record decl.
const clang::CXXRecordDecl *
follyRangeSliceCtorSourceRD(const clang::FunctionDecl *fd) {
  auto *ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(fd);
  if (!ctor || !isFollyPtrRange(ctor->getParent()) ||
      !cir::stdlib::isVettedLibraryMember(ctor, ctor->getParent()) ||
      (ctor->getNumParams() != 2 && ctor->getNumParams() != 3))
    return nullptr;
  clang::QualType p0 = ctor->getParamDecl(0)->getType();
  if (!p0->isLValueReferenceType() ||
      !p0.getNonReferenceType().isConstQualified())
    return nullptr;
  if (!ctor->getParamDecl(1)->getType()->isUnsignedIntegerType())
    return nullptr;
  if (ctor->getNumParams() == 3 &&
      !ctor->getParamDecl(2)->getType()->isUnsignedIntegerType())
    return nullptr;
  const clang::CXXRecordDecl *srcRD =
      p0.getNonReferenceType()->getAsCXXRecordDecl();
  if (!srcRD)
    return nullptr;
  if (isFollyPtrRange(srcRD) && ctor->getNumParams() == 3 &&
      srcRD->getCanonicalDecl() == ctor->getParent()->getCanonicalDecl())
    return srcRD;
  if (isSupportedStdContainer(srcRD) || isPrimaryFollyFBString(srcRD) ||
      isSupportedFollyAtContainer(srcRD))
    return srcRD;
  return nullptr;
}

/// operator[](size_type), at(size_type), front() or back() of a vector,
/// basic_string, basic_string_view, array or span (or folly fbvector,
/// small_vector, Range at()), or operator*()/operator->()/value()/error() of
/// std::optional, folly::Optional, or folly::Expected.
Accessor accessorOf(const clang::FunctionDecl *fd) {
  if (isStdStringSubstrCtor(fd) || follyRangeSliceCtorSourceRD(fd))
    return Accessor::SlicePos;
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || md->isStatic())
    return Accessor::None;
  if (isInFollyNamespace(md->getParent()->getDeclContext()) &&
      !cir::stdlib::isVettedLibraryMember(fd, md->getParent()))
    return Accessor::None;
  if ((isPrimaryStdOptional(md->getParent()) ||
       isPrimaryFollyOptional(md->getParent()) ||
       isPrimaryFollyExpected(md->getParent()) ||
       isPrimaryThriftOptionalFieldRef(md->getParent()) ||
       isPrimaryThriftOptionalBoxedFieldRef(md->getParent()) ||
       isPrimaryThriftUnionFieldRef(md->getParent())) &&
      md->getNumParams() == 0 &&
      (md->getOverloadedOperator() == clang::OO_Star ||
       md->getOverloadedOperator() == clang::OO_Arrow ||
       (md->getIdentifier() && md->getName() == "value")))
    return Accessor::OptionalDeref;
  if (isPrimaryStdExpected(md->getParent()) && md->getNumParams() == 0) {
    if (md->getOverloadedOperator() == clang::OO_Star ||
        md->getOverloadedOperator() == clang::OO_Arrow ||
        (md->getIdentifier() && md->getName() == "value"))
      return Accessor::OptionalDeref;
    if (md->getIdentifier() && md->getName() == "error")
      return Accessor::ExpectedError;
  }
  if (isPrimaryNonstdExpected(md->getParent()) && md->getNumParams() == 0 &&
      md->getIdentifier() && md->getName() == "value")
    return Accessor::OptionalDeref;
  if (isPrimaryFollyExpected(md->getParent()) && md->getNumParams() == 0 &&
      md->getIdentifier() && md->getName() == "error")
    return Accessor::ExpectedError;
  if (isPrimaryFollyTry(md->getParent()) && md->getNumParams() == 0) {
    if (md->getOverloadedOperator() == clang::OO_Star ||
        md->getOverloadedOperator() == clang::OO_Arrow ||
        (md->getIdentifier() && md->getName() == "value"))
      return Accessor::OptionalDeref;
    if (md->getIdentifier() && md->getName() == "exception")
      return Accessor::ExpectedError;
  }
  if (isGlibcxxOptionalBaseImpl(md->getParent()) && md->getNumParams() == 0 &&
      md->getIdentifier() && md->getName() == "_M_get")
    return Accessor::OptionalDeref;
  if (isPrimaryStdUniquePtr(md->getParent()) && md->isConst()) {
    if (md->getNumParams() == 0 &&
        (md->getOverloadedOperator() == clang::OO_Star ||
         md->getOverloadedOperator() == clang::OO_Arrow))
      return Accessor::OptionalDeref;
    if (md->getNumParams() == 1 &&
        md->getOverloadedOperator() == clang::OO_Subscript &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType())
      return Accessor::OptionalDeref;
  }
  if (isGlibcxxSharedPtrAccessNonArray(md->getParent()) && md->isConst() &&
      md->getNumParams() == 0 &&
      (md->getOverloadedOperator() == clang::OO_Star ||
       md->getOverloadedOperator() == clang::OO_Arrow))
    return Accessor::OptionalDeref;
  if (isFollyPtrRange(md->getParent()) && md->getIdentifier()) {
    llvm::StringRef name = md->getName();
    if (md->isConst() && md->getNumParams() == 2 &&
        (name == "subpiece" || name == "substr") &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType())
      return Accessor::SlicePos;
    if (!md->isConst() && md->getNumParams() == 1 &&
        (name == "advance" || name == "subtract") &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType())
      return Accessor::SlicePos;
  }
  if (isSupportedFollyAtContainer(md->getParent()) && md->getNumParams() == 1 &&
      md->getIdentifier() && md->getName() == "at" &&
      md->getParamDecl(0)->getType()->isUnsignedIntegerType())
    return Accessor::Index;
  if (isPrimaryStdDeque(md->getParent())) {
    if ((md->getOverloadedOperator() == clang::OO_Subscript ||
         (md->getIdentifier() && md->getName() == "at")) &&
        md->getNumParams() == 1 &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType())
      return Accessor::Index;
    if (md->getIdentifier() && md->getNumParams() == 0) {
      llvm::StringRef name = md->getName();
      if (name == "front" || (!md->isConst() && name == "pop_front"))
        return Accessor::Front;
      if (name == "back" || (!md->isConst() && name == "pop_back"))
        return Accessor::Back;
    }
    return Accessor::None;
  }
  if (isPrimaryStdList(md->getParent())) {
    if (md->getIdentifier() && md->getNumParams() == 0) {
      llvm::StringRef name = md->getName();
      if (name == "front" || (!md->isConst() && name == "pop_front"))
        return Accessor::Front;
      if (name == "back" || (!md->isConst() && name == "pop_back"))
        return Accessor::Back;
    }
    return Accessor::None;
  }
  if (isPrimaryStdContainerAdaptor(md->getParent())) {
    if (md->getIdentifier() && md->getNumParams() == 0) {
      llvm::StringRef name = md->getName();
      if (isStdRecordNamed(md->getParent(), {"queue"})) {
        if (name == "front" || (!md->isConst() && name == "pop"))
          return Accessor::Front;
        if (name == "back")
          return Accessor::Back;
      } else if (isStdRecordNamed(md->getParent(), {"stack"})) {
        if (name == "top" || (!md->isConst() && name == "pop"))
          return Accessor::Back;
      } else if (isStdRecordNamed(md->getParent(), {"priority_queue"})) {
        if (md->isConst() && name == "top")
          return Accessor::Front;
        if (!md->isConst() && name == "pop")
          return Accessor::Back;
      }
    }
    return Accessor::None;
  }
  if (stdBitsetExtent(md->getParent()) && md->getIdentifier()) {
    llvm::StringRef name = md->getName();
    if (((name == "test" || name == "reset" || name == "flip") &&
         md->getNumParams() == 1 &&
         md->getParamDecl(0)->getType()->isUnsignedIntegerType()) ||
        (name == "set" && md->getNumParams() == 2 &&
         md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
         md->getParamDecl(1)->getType()->isBooleanType()))
      return Accessor::Index;
  }
  if (!isStdRecordNamed(
          md->getParent(),
          {"vector", "basic_string", "basic_string_view", "array", "span"}) &&
      !isStdOrCudaStdRecordNamed(md->getParent(), {"basic_string_view", "array",
                                                   "span", "inplace_vector"}))
    return Accessor::None;
  if (isStdOrCudaStdRecordNamed(md->getParent(), {"basic_string_view"}) &&
      md->getIdentifier()) {
    llvm::StringRef name = md->getName();
    if (md->isConst() && md->getNumParams() == 2 && name == "substr" &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType())
      return Accessor::SlicePos;
    if (md->isConst() && name == "compare" &&
        (md->getNumParams() == 3 || md->getNumParams() == 4) &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType()) {
      clang::QualType p2 = md->getParamDecl(2)->getType();
      bool p2IsSameView =
          p2.getNonReferenceType()->getAsCXXRecordDecl() &&
          p2.getNonReferenceType()->getAsCXXRecordDecl()->getCanonicalDecl() ==
              md->getParent()->getCanonicalDecl();
      bool p2IsConstPtr =
          p2->isPointerType() && p2->getPointeeType().isConstQualified();
      if ((md->getNumParams() == 3 && (p2IsSameView || p2IsConstPtr)) ||
          (md->getNumParams() == 4 && p2IsConstPtr &&
           md->getParamDecl(3)->getType()->isUnsignedIntegerType()))
        return Accessor::SlicePos;
    }
    if (md->isConst() && md->getNumParams() == 3 && name == "copy" &&
        md->getParamDecl(0)->getType()->isPointerType() &&
        !md->getParamDecl(0)->getType()->getPointeeType().isConstQualified() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(2)->getType()->isUnsignedIntegerType())
      return Accessor::SlicePos;
    if (!md->isConst() && md->getNumParams() == 1 &&
        (name == "remove_prefix" || name == "remove_suffix") &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType())
      return Accessor::SlicePos;
  }
  if (isStdRecordNamed(md->getParent(), {"basic_string"}) &&
      isSupportedStdContainer(md->getParent()) && md->getIdentifier()) {
    llvm::StringRef name = md->getName();
    if (md->isConst() && md->getNumParams() == 3 && name == "copy" &&
        md->getParamDecl(0)->getType()->isPointerType() &&
        !md->getParamDecl(0)->getType()->getPointeeType().isConstQualified() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(2)->getType()->isUnsignedIntegerType())
      return Accessor::SlicePos;
    if (md->getNumParams() == 2 &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
        ((!md->isConst() && name == "erase") ||
         (md->isConst() && name == "substr" &&
          hasPrimaryStdAllocator(md->getParent()))))
      return Accessor::SlicePos;
    if (!md->isConst() && name == "insert" &&
        (md->getNumParams() == 2 || md->getNumParams() == 3) &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType()) {
      clang::QualType p1 = md->getParamDecl(1)->getType();
      const clang::CXXRecordDecl *p1RD =
          p1.getNonReferenceType()->getAsCXXRecordDecl();
      bool p1IsSameStr = p1RD && p1RD->getCanonicalDecl() ==
                                     md->getParent()->getCanonicalDecl();
      bool p1IsConstPtr =
          p1->isPointerType() && p1->getPointeeType().isConstQualified();
      if ((md->getNumParams() == 2 && (p1IsConstPtr || p1IsSameStr)) ||
          (md->getNumParams() == 3 &&
           ((p1->isUnsignedIntegerType() &&
             md->getParamDecl(2)->getType()->isIntegerType()) ||
            (p1IsConstPtr &&
             md->getParamDecl(2)->getType()->isUnsignedIntegerType()))))
        return Accessor::SlicePos;
    }
    if (!md->isConst() && name == "replace" &&
        (md->getNumParams() == 3 || md->getNumParams() == 4) &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType()) {
      clang::QualType p2 = md->getParamDecl(2)->getType();
      const clang::CXXRecordDecl *p2RD =
          p2.getNonReferenceType()->getAsCXXRecordDecl();
      bool p2IsSameStr = p2RD && p2RD->getCanonicalDecl() ==
                                     md->getParent()->getCanonicalDecl();
      bool p2IsConstPtr =
          p2->isPointerType() && p2->getPointeeType().isConstQualified();
      if ((md->getNumParams() == 3 && (p2IsConstPtr || p2IsSameStr)) ||
          (md->getNumParams() == 4 &&
           ((p2->isUnsignedIntegerType() &&
             md->getParamDecl(3)->getType()->isIntegerType()) ||
            (p2IsConstPtr &&
             md->getParamDecl(3)->getType()->isUnsignedIntegerType()))))
        return Accessor::SlicePos;
    }
    if (!md->isConst() && (name == "assign" || name == "append") &&
        md->getNumParams() == 3 &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(2)->getType()->isUnsignedIntegerType()) {
      clang::QualType p0 = md->getParamDecl(0)->getType();
      const clang::CXXRecordDecl *p0RD =
          p0.getNonReferenceType()->getAsCXXRecordDecl();
      if (p0->isLValueReferenceType() &&
          p0.getNonReferenceType().isConstQualified() && p0RD &&
          p0RD->getCanonicalDecl() == md->getParent()->getCanonicalDecl())
        return Accessor::SlicePos;
    }
    if (md->isConst() && name == "compare" &&
        (md->getNumParams() == 3 || md->getNumParams() == 4) &&
        md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
        md->getParamDecl(1)->getType()->isUnsignedIntegerType()) {
      clang::QualType p2 = md->getParamDecl(2)->getType();
      const clang::CXXRecordDecl *p2RD =
          p2.getNonReferenceType()->getAsCXXRecordDecl();
      bool p2IsSameStr = p2RD && p2RD->getCanonicalDecl() ==
                                     md->getParent()->getCanonicalDecl();
      bool p2IsStdView = p2RD &&
                         isStdRecordNamed(p2RD, {"basic_string_view"}) &&
                         isSupportedStdContainer(p2RD);
      bool p2IsConstPtr =
          p2->isPointerType() && p2->getPointeeType().isConstQualified();
      if ((md->getNumParams() == 3 &&
           (p2IsSameStr || p2IsStdView || p2IsConstPtr)) ||
          (md->getNumParams() == 4 && p2IsConstPtr &&
           md->getParamDecl(3)->getType()->isUnsignedIntegerType()))
        return Accessor::SlicePos;
    }
  }
  if (isStdSpanSubspan(fd) || stdSpanStaticSliceMinSize(fd))
    return Accessor::SlicePos;
  if (isStdOrCudaStdRecordNamed(md->getParent(), {"span"}) &&
      md->getIdentifier() && md->isConst() && md->getNumParams() == 1 &&
      (md->getName() == "first" || md->getName() == "last") &&
      md->getParamDecl(0)->getType()->isUnsignedIntegerType())
    return Accessor::SlicePos;
  if ((isStdRecordNamed(md->getParent(), {"vector", "basic_string"}) ||
       isStdOrCudaStdRecordNamed(md->getParent(), {"inplace_vector"})) &&
      md->getIdentifier() && !md->isConst() && md->getNumParams() == 0 &&
      md->getName() == "pop_back")
    return Accessor::Back;
  if ((md->getOverloadedOperator() == clang::OO_Subscript ||
       (md->getIdentifier() && md->getName() == "at")) &&
      md->getNumParams() == 1 &&
      md->getParamDecl(0)->getType()->isUnsignedIntegerType())
    return Accessor::Index;
  if (md->getIdentifier() && md->getNumParams() == 0) {
    if (md->getName() == "front")
      return Accessor::Front;
    if (md->getName() == "back")
      return Accessor::Back;
  }
  return Accessor::None;
}

/// CIR argument index (0 = `this`) of the checked container object.
unsigned accessorObjectArg(const clang::FunctionDecl *fd) {
  if (isStdStringSubstrCtor(fd) || follyRangeSliceCtorSourceRD(fd))
    return 1;
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (md && !md->isConst() && md->getIdentifier() &&
      (md->getName() == "assign" || md->getName() == "append") &&
      md->getNumParams() == 3 &&
      isStdRecordNamed(md->getParent(), {"basic_string"}))
    return 1;
  return 0;
}

/// CIR argument index (0 = `this`) of the checked position/index parameter.
unsigned accessorIndexArg(const clang::FunctionDecl *fd) {
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (md && md->isConst() && md->getIdentifier() && md->getName() == "copy" &&
      md->getNumParams() == 3 &&
      (isStdRecordNamed(md->getParent(), {"basic_string"}) ||
       isStdOrCudaStdRecordNamed(md->getParent(), {"basic_string_view"})))
    return 3;
  if (accessorObjectArg(fd) == 1)
    return 2;
  return 1;
}

/// The messages of libc++'s std::optional operator* / operator-> checks.
bool isOptionalCheckMessage(llvm::StringRef m) {
  return m.contains("optional operator* called on a disengaged value") ||
         m.contains("optional operator-> called on a disengaged value") ||
         m.contains(
             "expected::operator* requires the expected to contain a value") ||
         m.contains(
             "expected::operator-> requires the expected to contain a value");
}

bool isExpectedErrorCheckMessage(llvm::StringRef m) {
  return m.contains(
      "expected::error requires the expected to contain an error");
}

/// The messages of libc++'s operator[] checks: vector, basic_string and
/// basic_string_view, array, span.
bool isIndexCheckMessage(llvm::StringRef m) {
  return m.contains("vector[] index out of bounds") ||
         m.contains("string index out of bounds") ||
         m.contains("string_view[] index out of bounds") ||
         m.contains("out-of-bounds access in std::array") ||
         m.contains("operator[](index): index out of range");
}

/// The messages of libc++'s front() and back() checks: vector, basic_string
/// and basic_string_view, span. Those of array<T, 0> are not among them.
bool isNonEmptyCheckMessage(llvm::StringRef m) {
  return m.contains("front() called on an empty vector") ||
         m.contains("back() called on an empty vector") ||
         m.contains("vector::pop_back called on an empty vector") ||
         m.contains("::front(): string is empty") ||
         m.contains("::back(): string is empty") ||
         m.contains("string::pop_back(): string is already empty") ||
         m.contains("::front() on empty span") ||
         m.contains("::back() on empty span") ||
         m.contains("deque::front called on an empty deque") ||
         m.contains("deque::back called on an empty deque") ||
         m.contains("deque::pop_front called on an empty deque") ||
         m.contains("deque::pop_back called on an empty deque") ||
         m.contains("list::front called on empty list") ||
         m.contains("list::back called on empty list") ||
         m.contains("list::pop_front() called with empty list") ||
         m.contains("list::pop_back() called on an empty list");
}

/// Collects, in source order, the trap calls of one function body. Bodies of
/// lambdas, blocks and local classes are their own CIR functions and are not
/// visited.
class TrapCollector : public clang::RecursiveASTVisitor<TrapCollector> {
public:
  TrapCollector(const clang::ASTContext &ctx, const clang::FunctionDecl *fd,
                llvm::SmallVectorImpl<CheckKind> &out)
      : ctx(ctx), fd(fd), out(out) {}

  bool shouldVisitLambdaBody() const { return false; }

  bool TraverseDecl(clang::Decl *d) {
    if (llvm::isa_and_nonnull<clang::FunctionDecl, clang::TagDecl,
                              clang::BlockDecl, clang::CapturedDecl>(d))
      return true;
    return RecursiveASTVisitor::TraverseDecl(d);
  }

  bool TraverseBlockExpr(clang::BlockExpr *) { return true; }

  bool VisitCallExpr(clang::CallExpr *ce) {
    unsigned id = ce->getBuiltinCallee();
    if (id == clang::Builtin::BI__builtin_verbose_trap)
      out.push_back(classify(ce));
    else if (id == clang::Builtin::BI__builtin_trap)
      out.push_back(CheckKind::Unknown);
    else if (const clang::FunctionDecl *callee = ce->getDirectCallee();
             callee && callee->isInStdNamespace() && callee->getIdentifier() &&
             (callee->getName() == "__replacement_assert" ||
              callee->getName() == "__glibcxx_assert_fail"))
      out.push_back(classifyGlibcxxAssert(ce));
    else if (const clang::FunctionDecl *callee = ce->getDirectCallee();
             callee && callee->isInStdNamespace() && callee->getIdentifier() &&
             callee->getName() == "__libcpp_verbose_abort") {
      // LLVM 22 libc++ `_LIBCPP_ASSERTION_SEMANTIC_ENFORCE` expands to
      // `__libcpp_verbose_abort("%s", message)` (2 args), while older libc++
      // releases pass 5 args (`fmt, file, line, expr, message`).
      if (ce->getNumArgs() == 2) {
        std::optional<std::string> fmt = ce->getArg(0)->tryEvaluateString(
            const_cast<clang::ASTContext &>(ctx));
        if (fmt && *fmt == "%s")
          out.push_back(classify(ce, /*msgArgIdx=*/1));
        else
          out.push_back(CheckKind::Unknown);
      } else {
        out.push_back(classify(ce, /*msgArgIdx=*/4));
      }
    }
    return true;
  }

private:
  CheckKind classifyGlibcxxAssert(const clang::CallExpr *ce) const {
    if (ce->getNumArgs() != 4)
      return CheckKind::Unknown;
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
    if (!md || (!isSupportedGlibcxxContainer(md->getParent()) &&
                !isPrimaryStdUniquePtr(md->getParent()) &&
                !isGlibcxxSharedPtrAccessNonArray(md->getParent()) &&
                !isPrimaryStdExpected(md->getParent())))
      return CheckKind::Unknown;
    Accessor acc = accessorOf(fd);
    if (acc == Accessor::None)
      return CheckKind::Unknown;
    std::optional<std::string> cond =
        ce->getArg(3)->tryEvaluateString(const_cast<clang::ASTContext &>(ctx));
    if (!cond)
      return CheckKind::Unknown;
    llvm::StringRef macro = glibcxxAssertMacro(
        ce->getBeginLoc(), ctx.getSourceManager(), ctx.getLangOpts());
    if (acc == Accessor::Index) {
      if (macro == "__glibcxx_requires_subscript")
        return CheckKind::IndexAccess;
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          (*cond == "__n < this->size()" || *cond == "__pos <= size()" ||
           *cond == "__pos <= this->size()" ||
           *cond == "__pos < this->_M_len" || *cond == "__idx < size()" ||
           *cond == "__idx < this->size()"))
        return CheckKind::IndexAccess;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::SlicePos) {
      if (isStdSpanSubspan(fd)) {
        if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
            (*cond == "__offset <= size()" ||
             *cond == "__offset <= this->size()"))
          return CheckKind::IndexAccess;
        return CheckKind::Unknown;
      }
      if (stdSpanStaticSliceMinSize(fd)) {
        if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
            (*cond == "_Count <= size()" || *cond == "_Count <= this->size()" ||
             *cond == "_Offset <= size()" ||
             *cond == "_Offset <= this->size()" ||
             (isStdSpanStaticSubspanWithCount(fd) &&
              (*cond == "_Count <= (size() - _Offset)" ||
               *cond == "_Count <= size() - _Offset" ||
               *cond == "_Count <= (this->size() - _Offset)" ||
               *cond == "_Count <= this->size() - _Offset"))))
          return CheckKind::IndexAccess;
        return CheckKind::Unknown;
      }
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          (*cond == "this->_M_len >= __n" || *cond == "__n <= this->_M_len" ||
           *cond == "__n <= size()" || *cond == "__n <= this->size()" ||
           *cond == "__count <= size()" || *cond == "__count <= this->size()"))
        return CheckKind::IndexAccess;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::Front || acc == Accessor::Back) {
      if (macro == "__glibcxx_requires_nonempty")
        return CheckKind::NonEmptyAccess;
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          (*cond == "!this->empty()" || *cond == "!empty()" ||
           *cond == "this->_M_len > 0"))
        return CheckKind::NonEmptyAccess;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::OptionalDeref &&
        isGlibcxxOptionalBaseImpl(md->getParent())) {
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          *cond == "this->_M_is_engaged()")
        return CheckKind::OptionalEngaged;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::OptionalDeref &&
        isPrimaryStdUniquePtr(md->getParent())) {
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          *cond == "get() != pointer()")
        return CheckKind::OptionalEngaged;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::OptionalDeref &&
        isGlibcxxSharedPtrAccessNonArray(md->getParent())) {
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          *cond == "_M_get() != nullptr")
        return CheckKind::OptionalEngaged;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::OptionalDeref &&
        isPrimaryStdExpected(md->getParent())) {
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          *cond == "_M_has_value")
        return CheckKind::OptionalEngaged;
      return CheckKind::Unknown;
    }
    if (acc == Accessor::ExpectedError &&
        isPrimaryStdExpected(md->getParent())) {
      if ((macro == "__glibcxx_assert" || macro == "__glibcxx_assert_impl") &&
          *cond == "!_M_has_value")
        return CheckKind::OptionalEngaged;
      return CheckKind::Unknown;
    }
    return CheckKind::Unknown;
  }

  CheckKind classify(const clang::CallExpr *ce, unsigned msgArgIdx = 1) const {
    unsigned expectedArgs = msgArgIdx == 1 ? 2 : 5;
    if (ce->getNumArgs() != expectedArgs)
      return CheckKind::Unknown;
    std::optional<std::string> message =
        ce->getArg(msgArgIdx)->tryEvaluateString(
            const_cast<clang::ASTContext &>(ctx));
    if (!message)
      return CheckKind::Unknown;
    llvm::StringRef macro = libcxxAssertMacro(
        ce->getBeginLoc(), ctx.getSourceManager(), ctx.getLangOpts());
    if (macro == kSortGuardMacro &&
        llvm::StringRef(*message).contains(kSortGuardMessage) &&
        fd->isInStdNamespace())
      return CheckKind::SortGuard;
    if (macro == kStringViewLengthMacro &&
        llvm::StringRef(*message).contains(kStringViewLengthMessage) &&
        isStringViewPtrLenCtor(fd))
      return CheckKind::StringViewLength;
    if (macro == kElementAccessMacro) {
      Accessor acc = accessorOf(fd);
      if (acc == Accessor::Index && isIndexCheckMessage(*message))
        return CheckKind::IndexAccess;
      if (acc == Accessor::SlicePos &&
          (llvm::StringRef(*message).contains(
               "can't remove more than size()") ||
           llvm::StringRef(*message).contains(
               "first(count): count out of range") ||
           llvm::StringRef(*message).contains(
               "last(count): count out of range") ||
           llvm::StringRef(*message).contains(
               "subspan(offset, count): offset out of range") ||
           (stdSpanStaticSliceMinSize(fd) &&
            (llvm::StringRef(*message).contains(
                 "first<Count>(): Count out of range") ||
             llvm::StringRef(*message).contains(
                 "last<Count>(): Count out of range") ||
             llvm::StringRef(*message).contains(
                 "subspan<Offset, Count>(): Offset out of range") ||
             (isStdSpanStaticSubspanWithCount(fd) &&
              llvm::StringRef(*message).contains(
                  "subspan<Offset, Count>(): Offset + Count out of range"))))))
        return CheckKind::IndexAccess;
      if ((acc == Accessor::Front || acc == Accessor::Back) &&
          isNonEmptyCheckMessage(*message))
        return CheckKind::NonEmptyAccess;
      if (acc == Accessor::OptionalDeref && isOptionalCheckMessage(*message))
        return CheckKind::OptionalEngaged;
      if (acc == Accessor::ExpectedError &&
          isExpectedErrorCheckMessage(*message))
        return CheckKind::OptionalEngaged;
    }
    return CheckKind::Unknown;
  }

  const clang::ASTContext &ctx;
  const clang::FunctionDecl *fd;
  llvm::SmallVectorImpl<CheckKind> &out;
};

/// The hardening traps of one CIR function, when its CIR and AST bodies agree
/// and every trap is of the same removable kind.
struct FunctionChecks {
  CheckKind kind = CheckKind::Unknown;
  llvm::SmallVector<mlir::Operation *, 8> traps;
  bool firstTrapOnly = false;
};

/// Strips the implicit conversions, parentheses and std::forward/std::move
/// calls that leave a value unchanged.
const clang::Expr *stripValuePreserving(const clang::Expr *e) {
  while (true) {
    e = e->IgnoreParens();
    if (auto *ewc = llvm::dyn_cast<clang::ExprWithCleanups>(e)) {
      e = ewc->getSubExpr();
      continue;
    }
    if (auto *ice = llvm::dyn_cast<clang::ImplicitCastExpr>(e)) {
      switch (ice->getCastKind()) {
      case clang::CK_LValueToRValue:
      case clang::CK_NoOp:
      case clang::CK_IntegralCast:
        e = ice->getSubExpr();
        continue;
      default:
        return e;
      }
    }
    if (auto *cce = llvm::dyn_cast<clang::CXXConstructExpr>(e)) {
      if (cce->getNumArgs() == 1 && cce->getConstructor() &&
          cce->getConstructor()->isCopyOrMoveConstructor() &&
          cce->getConstructor()->isTrivial()) {
        e = cce->getArg(0);
        continue;
      }
    }
    if (auto *call = llvm::dyn_cast<clang::CallExpr>(e)) {
      const clang::FunctionDecl *callee = call->getDirectCallee();
      if (callee && call->getNumArgs() == 1 &&
          isInStdOrCudaStdNamespace(callee) && callee->getIdentifier() &&
          (callee->getName() == "forward" || callee->getName() == "move")) {
        e = call->getArg(0);
        continue;
      }
    }
    return e;
  }
}

/// A record whose copies and moves copy every member: no user-provided copy
/// or move constructor or assignment. std::pair and std::tuple assign member
/// by member by specification.
bool copiesMembersByValue(const clang::CXXRecordDecl *rd) {
  if (!rd || rd->isUnion() || !rd->hasDefinition())
    return false;
  rd = rd->getDefinition();
  if (isStdOrCudaStdRecordNamed(rd, {"pair", "tuple"}))
    return true;
  for (const clang::CXXConstructorDecl *ctor : rd->ctors())
    if ((ctor->isCopyConstructor() || ctor->isMoveConstructor()) &&
        ctor->isUserProvided())
      return false;
  for (const clang::CXXMethodDecl *md : rd->methods())
    if ((md->isCopyAssignmentOperator() || md->isMoveAssignmentOperator()) &&
        md->isUserProvided())
      return false;
  return true;
}

/// A key projection of a comparator parameter: the parameter itself, or a
/// chain of non-volatile field reads from it, where a call of a const,
/// non-virtual getter whose body returns such a chain from `this` counts as
/// its fields. Records the fields, outermost first, and whether each read is
/// through a pointer.
struct Projection {
  const clang::ParmVarDecl *param = nullptr;
  llvm::SmallVector<const clang::FieldDecl *, 4> fields;
  llvm::SmallVector<bool, 4> arrows;
};

bool matchProjection(const clang::Expr *e, Projection &p, unsigned depth = 0);

/// `md` is `T get() const { return <field reads from this>; }`; appends its
/// fields, the read of the first one through `arrow`.
bool matchGetter(const clang::CXXMethodDecl *md, bool arrow, Projection &p,
                 unsigned depth) {
  const clang::FunctionDecl *def = nullptr;
  if (!md || !md->isConst() || md->isVirtual() || md->getNumParams() != 0 ||
      !md->hasBody(def))
    return false;
  auto *body = llvm::dyn_cast_or_null<clang::CompoundStmt>(def->getBody());
  if (!body || body->size() != 1)
    return false;
  auto *ret = llvm::dyn_cast<clang::ReturnStmt>(body->body_front());
  if (!ret || !ret->getRetValue())
    return false;
  Projection inner;
  if (!matchProjection(ret->getRetValue(), inner, depth + 1) || inner.param ||
      inner.fields.empty())
    return false;
  inner.arrows.back() = arrow;
  p.fields.append(inner.fields.begin(), inner.fields.end());
  p.arrows.append(inner.arrows.begin(), inner.arrows.end());
  return true;
}

/// Matches `e` as a projection; a chain that ends at `this` leaves
/// `p.param` null.
bool matchProjection(const clang::Expr *e, Projection &p, unsigned depth) {
  for (; depth < 16; ++depth) {
    e = stripValuePreserving(e);
    if (auto *dre = llvm::dyn_cast<clang::DeclRefExpr>(e)) {
      p.param = llvm::dyn_cast<clang::ParmVarDecl>(dre->getDecl());
      return p.param != nullptr;
    }
    if (llvm::isa<clang::CXXThisExpr>(e))
      return !p.fields.empty();
    if (auto *call = llvm::dyn_cast<clang::CXXMemberCallExpr>(e)) {
      auto *callee =
          llvm::dyn_cast<clang::MemberExpr>(call->getCallee()->IgnoreParens());
      if (!callee || call->getNumArgs() != 0 ||
          !matchGetter(call->getMethodDecl(), callee->isArrow(), p, depth))
        return false;
      e = callee->getBase();
      continue;
    }
    auto *me = llvm::dyn_cast<clang::MemberExpr>(e);
    if (!me)
      return false;
    auto *field = llvm::dyn_cast<clang::FieldDecl>(me->getMemberDecl());
    if (!field || field->getType().isVolatileQualified())
      return false;
    p.fields.push_back(field);
    p.arrows.push_back(me->isArrow());
    e = me->getBase();
  }
  return false;
}

/// The type of a key that std's comparison operators order totally or
/// weakly: an integer or pointer; a std::basic_string or basic_string_view
/// of an integer character type with std::char_traits; or a std::pair or
/// std::tuple of such keys, which compare lexicographically. Not an
/// enumeration: std's pair and tuple compare their members with whatever
/// `<` or `<=>` finds, which for an enumeration may be the user's own.
bool isStandardCharType(clang::QualType t) {
  t = t.getCanonicalType();
  return t->isCharType() || t->isWideCharType() || t->isChar8Type() ||
         t->isChar16Type() || t->isChar32Type();
}

/// True when `rd` is a folly record (`folly::basic_fbstring` with standard
/// `char_traits` over a standard character type and primary
/// `folly::fbstring_core<E>` storage, or `folly::Range` over a pointer to a
/// non-enum integer type) whose `operator<`/`operator<=>` in `namespace folly`
/// is a total strict weak order.
bool isFollyOrderedKeyRecord(const clang::ClassTemplateSpecializationDecl *rd) {
  if (!rd || rd->isExplicitSpecialization() ||
      !rd->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>() ||
      !isInFollyNamespace(rd->getDeclContext()) || !rd->getIdentifier())
    return false;
  const clang::TemplateArgumentList &args = rd->getTemplateArgs();
  llvm::StringRef name = rd->getName();
  if (name == "Range") {
    if (args.size() != 1 || args[0].getKind() != clang::TemplateArgument::Type)
      return false;
    clang::QualType iterTy = args[0].getAsType().getCanonicalType();
    if (!iterTy->isPointerType())
      return false;
    clang::QualType elemTy = iterTy->getPointeeType().getCanonicalType();
    return elemTy->isIntegerType() && !elemTy->isEnumeralType();
  }
  if (name == "basic_fbstring") {
    if (args.size() != 4 ||
        args[0].getKind() != clang::TemplateArgument::Type ||
        !isStandardCharType(args[0].getAsType()) ||
        args[1].getKind() != clang::TemplateArgument::Type ||
        args[3].getKind() != clang::TemplateArgument::Type)
      return false;
    clang::QualType charTy =
        args[0].getAsType().getCanonicalType().getUnqualifiedType();
    auto *traits =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
            args[1].getAsType()->getAsCXXRecordDecl());
    if (!traits || !isStdRecordNamed(traits, {"char_traits"}) ||
        traits->getTemplateArgs().size() != 1 ||
        traits->getTemplateArgs()[0].getKind() !=
            clang::TemplateArgument::Type ||
        traits->getTemplateArgs()[0]
                .getAsType()
                .getCanonicalType()
                .getUnqualifiedType() != charTy)
      return false;
    auto *storage =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
            args[3].getAsType()->getAsCXXRecordDecl());
    return storage && !storage->isExplicitSpecialization() &&
           storage->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>() &&
           isInFollyNamespace(storage->getDeclContext()) &&
           storage->getIdentifier() && storage->getName() == "fbstring_core" &&
           storage->getTemplateArgs().size() == 1 &&
           storage->getTemplateArgs()[0].getKind() ==
               clang::TemplateArgument::Type &&
           storage->getTemplateArgs()[0]
                   .getAsType()
                   .getCanonicalType()
                   .getUnqualifiedType() == charTy;
  }
  return false;
}

bool isOrderedKeyType(clang::QualType t, unsigned depth = 0) {
  t = t.getNonReferenceType().getCanonicalType();
  if (t.isVolatileQualified() || depth > 8)
    return false;
  if (t->isEnumeralType())
    return false;
  if (t->isIntegerType() || t->isPointerType())
    return true;
  auto *rd = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
      t->getAsCXXRecordDecl());
  if (!rd)
    return false;
  if (isFollyOrderedKeyRecord(rd))
    return true;
  const clang::TemplateArgumentList &args = rd->getTemplateArgs();
  if (isStdOrCudaStdRecordNamed(rd, {"basic_string", "basic_string_view"})) {
    // Only the 5 standard character types have guaranteed standard
    // `char_traits` specializations (which are explicit specializations).
    if (args.size() < 2 || args[0].getKind() != clang::TemplateArgument::Type ||
        !isStandardCharType(args[0].getAsType()) ||
        args[1].getKind() != clang::TemplateArgument::Type)
      return false;
    auto *traits =
        llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
            args[1].getAsType()->getAsCXXRecordDecl());
    return traits && isStdOrCudaStdRecordNamed(traits, {"char_traits"}) &&
           traits->getTemplateArgs().size() == 1 &&
           traits->getTemplateArgs()[0].getKind() ==
               clang::TemplateArgument::Type &&
           traits->getTemplateArgs()[0]
                   .getAsType()
                   .getCanonicalType()
                   .getUnqualifiedType() ==
               args[0].getAsType().getCanonicalType().getUnqualifiedType();
  }
  if (!isStdOrCudaStdRecordNamed(rd, {"pair", "tuple"}))
    return false;
  for (const clang::TemplateArgument &arg : args.asArray()) {
    if (arg.getKind() == clang::TemplateArgument::Type) {
      if (!isOrderedKeyType(arg.getAsType(), depth + 1))
        return false;
      continue;
    }
    if (arg.getKind() != clang::TemplateArgument::Pack)
      return false;
    for (const clang::TemplateArgument &packed : arg.pack_elements())
      if (packed.getKind() != clang::TemplateArgument::Type ||
          !isOrderedKeyType(packed.getAsType(), depth + 1))
        return false;
  }
  return true;
}

/// A call of a function in namespace `std` or `cuda::std` whose name is one of
/// `names`.
bool isStdCall(const clang::Expr *e,
               std::initializer_list<llvm::StringRef> names) {
  auto *call = llvm::dyn_cast<clang::CallExpr>(e);
  const clang::FunctionDecl *callee = call ? call->getDirectCallee() : nullptr;
  return callee && isInStdOrCudaStdNamespace(callee) &&
         callee->getIdentifier() &&
         llvm::is_contained(names, callee->getName());
}

/// `lhs` and `rhs` are the same projection of the two different parameters
/// `first` and `second`, in that order.
bool matchKeyPair(const clang::Expr *lhs, const clang::Expr *rhs,
                  const clang::ParmVarDecl *first,
                  const clang::ParmVarDecl *second,
                  llvm::SmallVectorImpl<Projection> &keys) {
  Projection l, r;
  if (!matchProjection(lhs, l) || !matchProjection(rhs, r) ||
      l.param != first || r.param != second || l.fields != r.fields ||
      l.arrows != r.arrows)
    return false;
  keys.push_back(std::move(l));
  return true;
}

/// The comparator call operator `md` is `return key(a) < key(b);` or
/// `return key(a) > key(b);`, with the parameters in either order. `key` is
/// the same projection on both sides. The key is compared with the built-in
/// operator on an integer, enumeration or pointer, or with std's operator on
/// an ordered std key type; `std::tie` of several such keys on each side
/// compares them lexicographically. The preimage of a strict weak order under
/// any function is a strict weak order, and so is a lexicographic order of
/// strict weak orders.
bool isKeyComparison(const clang::CXXMethodDecl *md) {
  if (md->getNumParams() != 2)
    return false;
  auto *body = llvm::dyn_cast_or_null<clang::CompoundStmt>(md->getBody());
  if (!body || body->size() != 1)
    return false;
  auto *ret = llvm::dyn_cast<clang::ReturnStmt>(body->body_front());
  if (!ret || !ret->getRetValue())
    return false;
  const clang::Expr *e = ret->getRetValue()->IgnoreParens();
  if (auto *ewc = llvm::dyn_cast<clang::ExprWithCleanups>(e))
    e = ewc->getSubExpr()->IgnoreParens();
  while (auto *ice = llvm::dyn_cast<clang::ImplicitCastExpr>(e)) {
    if (ice->getCastKind() != clang::CK_NoOp)
      break;
    e = ice->getSubExpr()->IgnoreParens();
  }

  const clang::Expr *lhs = nullptr, *rhs = nullptr;
  const clang::FunctionDecl *cmpCallee = nullptr;
  bool builtin = false;
  if (auto *bo = llvm::dyn_cast<clang::BinaryOperator>(e)) {
    if (bo->getOpcode() != clang::BO_LT && bo->getOpcode() != clang::BO_GT)
      return false;
    lhs = bo->getLHS();
    rhs = bo->getRHS();
    builtin = true;
  } else if (auto *op = llvm::dyn_cast<clang::CXXOperatorCallExpr>(e)) {
    if ((op->getOperator() != clang::OO_Less &&
         op->getOperator() != clang::OO_Greater) ||
        op->getNumArgs() != 2 || !op->getDirectCallee())
      return false;
    cmpCallee = op->getDirectCallee();
    lhs = op->getArg(0);
    rhs = op->getArg(1);
  } else if (auto *rw = llvm::dyn_cast<clang::CXXRewrittenBinaryOperator>(e)) {
    clang::CXXRewrittenBinaryOperator::DecomposedForm form =
        rw->getDecomposedForm();
    auto *inner = llvm::dyn_cast<clang::CXXOperatorCallExpr>(
        form.InnerBinOp->IgnoreImplicit());
    if ((form.Opcode != clang::BO_LT && form.Opcode != clang::BO_GT) ||
        !inner || !inner->getDirectCallee())
      return false;
    cmpCallee = inner->getDirectCallee();
    lhs = form.LHS;
    rhs = form.RHS;
  } else {
    return false;
  }

  const clang::ParmVarDecl *p0 = md->getParamDecl(0);
  const clang::ParmVarDecl *p1 = md->getParamDecl(1);
  clang::QualType t0 = p0->getType()
                           .getNonReferenceType()
                           .getCanonicalType()
                           .getUnqualifiedType();
  clang::QualType t1 = p1->getType()
                           .getNonReferenceType()
                           .getCanonicalType()
                           .getUnqualifiedType();
  if (t0 != t1)
    return false;

  // The keys, each a pair of the same projection of the two parameters.
  llvm::SmallVector<Projection, 4> keys;
  auto matchSides = [&](const clang::Expr *l, const clang::Expr *r) {
    return matchKeyPair(l, r, p0, p1, keys) || matchKeyPair(l, r, p1, p0, keys);
  };
  const clang::Expr *ls = stripValuePreserving(lhs);
  const clang::Expr *rs = stripValuePreserving(rhs);
  if (auto *ltmp = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(ls))
    ls = stripValuePreserving(ltmp->getSubExpr());
  if (auto *rtmp = llvm::dyn_cast<clang::MaterializeTemporaryExpr>(rs))
    rs = stripValuePreserving(rtmp->getSubExpr());
  if (!builtin && isStdCall(ls, {"tie"}) && isStdCall(rs, {"tie"})) {
    if (!isInStdOrCudaStdNamespace(cmpCallee))
      return false;
    auto *lc = llvm::cast<clang::CallExpr>(ls);
    auto *rc = llvm::cast<clang::CallExpr>(rs);
    if (lc->getNumArgs() != rc->getNumArgs() || lc->getNumArgs() == 0)
      return false;
    const clang::ParmVarDecl *first = nullptr;
    for (unsigned i = 0; i < lc->getNumArgs(); ++i) {
      if (!isOrderedKeyType(lc->getArg(i)->getType()) ||
          !matchSides(lc->getArg(i), rc->getArg(i)))
        return false;
      if (i == 0)
        first = keys.back().param;
      else if (keys.back().param != first)
        return false;
    }
  } else {
    clang::QualType keyTy = builtin ? lhs->getType() : ls->getType();
    if (builtin) {
      keyTy = keyTy.getCanonicalType();
      if (keyTy.isVolatileQualified() ||
          !(keyTy->isIntegralOrEnumerationType() || keyTy->isPointerType()))
        return false;
    } else {
      if (!isOrderedKeyType(keyTy))
        return false;
      auto *krd =
          llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
              keyTy.getNonReferenceType()
                  .getCanonicalType()
                  ->getAsCXXRecordDecl());
      bool isFollyKey = isFollyOrderedKeyRecord(krd);
      bool calleeOk =
          isFollyKey
              ? isInFollyNamespace(cmpCallee->getEnclosingNamespaceContext())
              : isInStdOrCudaStdNamespace(cmpCallee);
      if (!calleeOk)
        return false;
    }
    if (!matchSides(lhs, rhs))
      return false;
  }

  // The sort moves and swaps elements; a key read from inside an element must
  // survive that. Walk each key from the parameter inwards until the first
  // read through a pointer, which leaves the element.
  for (const Projection &key : keys) {
    for (size_t i = key.fields.size(); i-- > 0;) {
      if (key.arrows[i])
        break;
      if (!copiesMembersByValue(
              llvm::dyn_cast<clang::CXXRecordDecl>(key.fields[i]->getParent())))
        return false;
    }
  }
  return true;
}

namespace lo = cir::loopopt;

/// A non-negative integer constant.
std::optional<int64_t> constNonNegative(mlir::Value v) {
  auto c = v.getDefiningOp<cir::ConstantOp>();
  if (!c)
    return std::nullopt;
  auto attr = mlir::dyn_cast<cir::IntAttr>(c.getValue());
  auto ty = mlir::dyn_cast<cir::IntType>(c.getType());
  if (!attr || !ty)
    return std::nullopt;
  llvm::APInt val = attr.getValue();
  if ((ty.isSigned() && val.isNegative()) || !val.isIntN(63))
    return std::nullopt;
  return int64_t(val.getZExtValue());
}

bool sameAffine(const lo::Affine &a, const lo::Affine &b) {
  if (!a.valid || !b.valid || a.constant != b.constant || !a.sameSymbolic(b))
    return false;
  llvm::SmallDenseMap<mlir::Operation *, int64_t, 4> terms;
  for (const auto &[loop, c] : a.terms)
    terms[loop] += c;
  for (const auto &[loop, c] : b.terms)
    terms[loop] -= c;
  return llvm::all_of(terms, [](const auto &t) { return t.second == 0; });
}

/// Two decomposed addresses name the same object.
bool sameObject(const lo::Address &a, const lo::Address &b) {
  if (a.kind == lo::BaseKind::Unknown || !a.sameBase(b) ||
      !sameAffine(a.offset, b.offset) || a.memberOf != b.memberOf ||
      a.subscripts.size() != b.subscripts.size())
    return false;
  if (a.kind == lo::BaseKind::ContainerBuffer && a.family != b.family)
    return false;
  for (size_t i = 0; i < a.subscripts.size(); ++i)
    if (a.subscripts[i].extent != b.subscripts[i].extent ||
        !sameAffine(a.subscripts[i].index, b.subscripts[i].index))
      return false;
  return true;
}

/// `v` is the induction variable of `s` as its condition compares it: a load
/// of the counter inside the loop, widened as the condition widens it.
bool isIVValue(mlir::Value v, const lo::LoopShape &s) {
  if (v.getType() != s.upperBound.getType())
    return false;
  if (s.narrowBound) {
    auto cast = v.getDefiningOp<cir::CastOp>();
    if (!cast || cast.getKind() != cir::CastKind::integral)
      return false;
    v = cast.getSrc();
  }
  auto load = v.getDefiningOp<cir::LoadOp>();
  return load && load.getType() == s.ivType &&
         load.getAddr() == cir::AllocaOp(s.ivAlloca).getResult() &&
         s.loop->isAncestor(load) && !lo::isVolatileOrAtomic(load);
}

/// `idx`, used in the body of `s`, is at most its induction variable as a
/// value of the bound's type: the induction variable, a constant no larger
/// than the start value, or the induction variable minus such a constant.
/// The induction variable is at least the start value there, so neither
/// form wraps.
bool atMostIV(mlir::Value idx, const lo::LoopShape &s) {
  if (idx.getType() != s.upperBound.getType())
    return false;
  if (isIVValue(idx, s))
    return true;
  std::optional<int64_t> lb = constNonNegative(s.lowerBound);
  if (std::optional<int64_t> k = constNonNegative(idx))
    return lb && *k <= *lb;
  mlir::Value inner = idx;
  if (s.narrowBound) {
    auto cast = idx.getDefiningOp<cir::CastOp>();
    if (!cast || cast.getKind() != cir::CastKind::integral)
      return false;
    inner = cast.getSrc();
  }
  auto sub = inner.getDefiningOp<cir::BinOp>();
  if (!sub || sub.getKind() != cir::BinOpKind::Sub || !lb)
    return false;
  std::optional<int64_t> k = constNonNegative(sub.getRhs());
  if (!k || *k > *lb)
    return false;
  auto load = sub.getLhs().getDefiningOp<cir::LoadOp>();
  return load && load.getType() == s.ivType &&
         load.getAddr() == cir::AllocaOp(s.ivAlloca).getResult() &&
         s.loop->isAncestor(load) && !lo::isVolatileOrAtomic(load);
}

class LibcxxRedundantChecksPass
    : public impl::LibcxxRedundantChecksBase<LibcxxRedundantChecksPass> {
public:
  LibcxxRedundantChecksPass() = default;
  explicit LibcxxRedundantChecksPass(clang::ASTContext *astCtx)
      : astCtx(astCtx) {}

  void runOnOperation() override;

private:
  std::optional<FunctionChecks> analyzeFunction(cir::FuncOp fn,
                                                const clang::FunctionDecl *fd);
  bool comparatorIsStrictWeakOrder(cir::FuncOp fn,
                                   const clang::FunctionDecl *fd);
  bool isBoundedLength(mlir::Value v, mlir::Value boundedArg,
                       unsigned depth = 0);
  cir::FuncOp stringViewCtorCallee(cir::CallOp call);
  bool needsUncheckedCopy(cir::FuncOp fn, unsigned depth = 0);
  void redirectBoundedCalls(cir::FuncOp fn, mlir::Value boundedArg);
  cir::FuncOp getUncheckedCopy(cir::FuncOp fn);
  cir::FuncOp cloneUnchecked(cir::FuncOp fn);

  /// The accessor a call reaches, through an alias, when it has a removable
  /// check.
  cir::FuncOp accessorCallee(cir::CallOp call);
  bool provenByLoop(cir::CallOp call, Accessor acc, const lo::LoopShape &s,
                    lo::LoopAnalysis &la, unsigned indexArg = 1,
                    unsigned objectArg = 0);
  bool provenBySizeBoundedForLoop(cir::CallOp call, Accessor acc,
                                  lo::LoopAnalysis &la, unsigned indexArg = 1,
                                  unsigned objectArg = 0);
  bool provenByArrayExtent(cir::CallOp call, Accessor acc,
                           unsigned indexArg = 1);
  bool provenByBranchGuard(cir::CallOp call, Accessor acc, uint64_t variantIdx,
                           lo::LoopAnalysis &la, unsigned indexArg = 1,
                           unsigned objectArg = 0);
  bool provenBySizeFacts(cir::CallOp call, Accessor acc,
                         cir::stdlib::ContainerStateAnalysis &csa,
                         unsigned indexArg = 1, unsigned objectArg = 0);
  void proveElementAccesses(cir::FuncOp fn, const mlir::DataLayout &dl,
                            mlir::SymbolTableCollection &symbols);
  cir::FuncOp getAccessorCopy(cir::FuncOp fn);

  struct AccessorInfo {
    Accessor accessor = Accessor::None;
    size_t numTraps = 0;
    cir::FuncOp delegateTarget;
    cir::FuncOp eraseHelper;
    bool isThrowCheck = false;
    uint64_t variantIndex = 0;
    bool firstTrapOnly = false;
    unsigned indexArg = 1;
    unsigned objectArg = 0;
  };

  /// Analyzes `at()`, `_M_range_check()`, or `std::optional::value()` for a
  /// single verified bounds/engaged throw check (`cir.if` or `cir.ternary`),
  /// confirming AST/CIR throw-call count lockstep and no other check ops.
  std::optional<CheckKind>
  analyzeThrowCheckFunction(cir::FuncOp fn, const clang::FunctionDecl *fd);

  clang::ASTContext *astCtx = nullptr;
  mlir::SymbolTable *symbolTable = nullptr;
  // basic_string_view(const C *, size_t) constructors and their length
  // checks. A variant without traps (the complete-object constructor, which
  // forwards to the base-object one) maps to an empty list.
  llvm::DenseMap<mlir::Operation *, FunctionChecks> stringViewCtors;
  llvm::DenseMap<mlir::Operation *, bool> needsCopy;
  llvm::DenseMap<mlir::Operation *, cir::FuncOp> uncheckedCopies;
  // operator[], at(), front(), back(), and optional operator*/operator->/value
  // whose every check is their element-access or engaged check.
  llvm::DenseMap<mlir::Operation *, AccessorInfo> accessors;
  // libstdc++ _Optional_base_impl::_M_get() helpers carrying the engaged check
  // delegated to by std::optional::operator*()/operator->()/value().
  llvm::DenseMap<mlir::Operation *, size_t> optionalBaseGetters;
  // libstdc++ vector::_M_range_check() helpers whose sole observable effect is
  // the verified `n >= size()` out_of_range throw check.
  llvm::DenseSet<mlir::Operation *> rangeCheckHelpers;
  // folly::Optional::require_value() / folly::Expected::requireValue{,Move}().
  llvm::DenseSet<mlir::Operation *> follyOptionalRequireHelpers;
  // folly::Expected::requireError() helpers verified to throw only when
  // `!hasError()`. Kept strictly separate from `follyOptionalRequireHelpers`.
  llvm::DenseSet<mlir::Operation *> follyExpectedRequireErrorHelpers;
  // libstdc++ `basic_string(const basic_string &, pos, n)` substring
  // constructors whose sole bounds check is `__str._M_check(__pos, msg)`,
  // plus complete-object `C1` wrappers forwarding directly to a `C2` entry.
  llvm::DenseMap<mlir::Operation *, cir::FuncOp> strSubstrCtorHelpers;
  llvm::DenseMap<mlir::Operation *, cir::FuncOp> strSubstrCtorDelegates;
};

std::optional<FunctionChecks>
LibcxxRedundantChecksPass::analyzeFunction(cir::FuncOp fn,
                                           const clang::FunctionDecl *fd) {
  FunctionChecks checks;
  fn.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (isCheckOp(op))
      checks.traps.push_back(op);
  });
  if (checks.traps.empty())
    return std::nullopt;
  for (mlir::Operation *op : checks.traps) {
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      if (isGlibcxxAssertCall(call)) {
        if (!findRemovableGlibcxxAssertIf(call))
          return std::nullopt;
      } else if (isLibcxxVerboseAbortCall(call)) {
        if (!findRemovableLibcxxVerboseAbortTernary(call) &&
            !findRemovableGlibcxxAssertIf(call))
          return std::nullopt;
      } else {
        return std::nullopt;
      }
    }
  }

  const clang::FunctionDecl *def = nullptr;
  if (!fd || !fd->hasBody(def) || !def->getBody())
    return std::nullopt;
  llvm::SmallVector<CheckKind, 8> astTraps;
  TrapCollector collector(*astCtx, def, astTraps);
  if (auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(def))
    for (clang::CXXCtorInitializer *init : ctor->inits())
      if (init->getInit())
        collector.TraverseStmt(init->getInit());
  collector.TraverseStmt(def->getBody());

  // In libc++ `span<T, dynamic_extent>::subspan<Offset, dynamic_extent>()`,
  // the AST contains both `_Offset <= size()` (IndexAccess) and the
  // constant-true `_Count == dynamic_extent || ...` assertion (Unknown), which
  // CIRGen folds away so only the single `_Offset <= size()` trap remains in
  // CIR. Match that exact 2-AST / 1-CIR shape cleanly.
  if (stdSpanStaticSliceMinSize(fd) && astTraps.size() == 2 &&
      checks.traps.size() == 1 && astTraps[0] == CheckKind::IndexAccess &&
      astTraps[1] == CheckKind::Unknown)
    astTraps.pop_back();
  // In `std::span<T, dynamic_extent>::subspan<Offset, Count>()` with static
  // `Count != dynamic_extent`, when `Offset == 0` or `Count == 0`, CIRGen
  // folds constant-true `0 <= unsigned` assertions away so fewer CIR traps
  // remain than AST assertions. When every AST assertion was verified to be
  // `IndexAccess`, every remaining CIR trap belongs to that exact set.
  if (bool hasZeroBound = false;
      isStdSpanStaticSubspanWithCount(fd, &hasZeroBound) && hasZeroBound &&
      !checks.traps.empty() && checks.traps.size() < astTraps.size() &&
      llvm::all_of(astTraps,
                   [](CheckKind k) { return k == CheckKind::IndexAccess; }))
    astTraps.resize(checks.traps.size());
  if (astTraps.size() != checks.traps.size())
    return std::nullopt;
  // `std::span::subspan(offset, count)` checks `offset <= size()` first and
  // then checks `count` in the `count != dynamic_extent` branch. When trap 0
  // is the sole `offset <= size()` check (and sits directly under the function
  // body, never nested inside another conditional), erase only trap 0 so all
  // `count` bounds checks stay intact.
  bool firstOnlySubspan =
      (isStdSpanSubspan(fd) || stdSpanStaticSliceMinSize(fd)) &&
      astTraps.size() >= 2 && astTraps.front() == CheckKind::IndexAccess &&
      llvm::all_of(llvm::drop_begin(astTraps),
                   [](CheckKind k) { return k == CheckKind::Unknown; });
  // Real libc++ `basic_string_view(const _CharT *, size_type)` has two
  // hardening asserts: `_LIBCPP_ASSERT_VALID_INPUT_RANGE` (len <= PTRDIFF_MAX)
  // followed by `_LIBCPP_ASSERT_NON_NULL` (len == 0 || s != nullptr). When
  // trap 0 is unconditionally at entry and is the sole `StringViewLength`
  // check, erase only trap 0 in `.nochk` so the nullptr check stays intact.
  bool firstOnlySvLen =
      isStringViewPtrLenCtor(fd) && astTraps.size() >= 2 &&
      astTraps.front() == CheckKind::StringViewLength &&
      llvm::all_of(llvm::drop_begin(astTraps),
                   [](CheckKind k) { return k == CheckKind::Unknown; });
  if (firstOnlySubspan || firstOnlySvLen) {
    mlir::Operation *check0 = checks.traps.front();
    mlir::Operation *enclosing = check0;
    if (auto call = mlir::dyn_cast<cir::CallOp>(check0)) {
      if (isGlibcxxAssertCall(call))
        enclosing = findRemovableGlibcxxAssertIf(call);
      else if (auto t = findRemovableLibcxxVerboseAbortTernary(call))
        enclosing = t;
      else
        enclosing = findRemovableGlibcxxAssertIf(call);
    } else if (auto ternOp = check0->getParentOfType<cir::TernaryOp>()) {
      enclosing = ternOp;
    } else if (auto ifOp = check0->getParentOfType<cir::IfOp>()) {
      enclosing = ifOp;
    }
    if (!enclosing)
      return std::nullopt;
    // Walk up only through trivial `cir.scope` wrappers and
    // `__glibcxx_assert`'s `do { if (...) ... } while (false)` to confirm check
    // 0 sits unconditionally at entry (never nested inside another `cir.if`).
    mlir::Operation *parent = enclosing->getParentOp();
    while (parent && (mlir::isa<cir::ScopeOp>(parent) ||
                      mlir::isa<cir::DoWhileOp>(parent)))
      parent = parent->getParentOp();
    if (parent != fn.getOperation())
      return std::nullopt;
    checks.kind = astTraps.front();
    checks.firstTrapOnly = true;
    return checks;
  }
  checks.kind = astTraps.front();
  if (checks.kind == CheckKind::Unknown ||
      llvm::any_of(astTraps, [&](CheckKind k) { return k != checks.kind; }))
    return std::nullopt;
  return checks;
}

std::optional<CheckKind> LibcxxRedundantChecksPass::analyzeThrowCheckFunction(
    cir::FuncOp fn, const clang::FunctionDecl *fd) {
  if (!fd)
    return std::nullopt;
  const clang::FunctionDecl *def = nullptr;
  if (!fd->hasBody(def) || !def->getBody())
    return std::nullopt;

  // GCC libstdc++ `std::__sv_check(size_t __size, size_t __pos, const char *)`:
  // free function checking `if (__pos > __size) __throw_out_of_range_fmt(...);`
  // and returning `__pos`.
  if (isGlibcxxSvCheck(fd)) {
    if (!fn.getBody().hasOneBlock() ||
        fn.getBody().front().getNumArguments() != 3)
      return std::nullopt;
    bool hasCheckOp = false;
    llvm::SmallVector<cir::CallOp, 2> throwCalls;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasCheckOp = true;
      if (auto call = mlir::dyn_cast<cir::CallOp>(op);
          call && isStdOutOfRangeThrowCall(call, *symbolTable))
        throwCalls.push_back(call);
    });
    if (hasCheckOp || throwCalls.size() != 1)
      return std::nullopt;
    auto ifOp = throwCalls.front()->getParentOfType<cir::IfOp>();
    if (!ifOp || ifOp->getNumResults() != 0 || !ifOp.getElseRegion().empty() ||
        !ifOp.getThenRegion().hasOneBlock() ||
        throwCalls.front()->getParentRegion() != &ifOp.getThenRegion() ||
        !isPureThrowBlock(ifOp.getThenRegion().front(), throwCalls.front(),
                          *symbolTable))
      return std::nullopt;
    mlir::Value cond = ifOp.getCondition();
    if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
      cond = ex.getVal();
    auto cmp = cond.getDefiningOp<cir::CmpOp>();
    if (!cmp)
      return std::nullopt;
    bool condOk = (cmp.getKind() == cir::CmpOpKind::gt &&
                   isFuncParamValue(cmp.getLhs(), fn, 1) &&
                   isFuncParamValue(cmp.getRhs(), fn, 0)) ||
                  (cmp.getKind() == cir::CmpOpKind::lt &&
                   isFuncParamValue(cmp.getLhs(), fn, 0) &&
                   isFuncParamValue(cmp.getRhs(), fn, 1));
    if (!condOk)
      return std::nullopt;
    auto ret =
        mlir::dyn_cast<cir::ReturnOp>(fn.getBody().front().getTerminator());
    if (!ret || ret.getNumOperands() != 1)
      return std::nullopt;
    mlir::Value retVal = ret.getOperand(0);
    if (!isFuncParamValue(retVal, fn, 1)) {
      auto rld = retVal.getDefiningOp<cir::LoadOp>();
      auto rslot =
          rld ? rld.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp{};
      mlir::Value stored;
      if (!rld || !rslot || rld.getIsVolatile() || rld.getMemOrder())
        return std::nullopt;
      for (mlir::Operation *u : rslot.getResult().getUsers()) {
        if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
          if (st.getAddr() != rslot.getResult() || st.getIsVolatile() ||
              st.getMemOrder() || stored)
            return std::nullopt;
          stored = st.getValue();
        } else if (u != rld.getOperation() &&
                   !mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
          return std::nullopt;
        }
      }
      if (!stored || !isFuncParamValue(stored, fn, 1))
        return std::nullopt;
    }
    for (mlir::Operation &op : fn.getBody().front()) {
      if (&op == ifOp.getOperation())
        continue;
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::CmpOp,
                    cir::ExpectOp, cir::ReturnOp, cir::LifetimeStartOp,
                    cir::LifetimeEndOp>(op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
          ld && !ld.getIsVolatile() && !ld.getMemOrder())
        continue;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
          st && !st.getIsVolatile() && !st.getMemOrder() &&
          st.getAddr().getDefiningOp<cir::AllocaOp>())
        continue;
      return std::nullopt;
    }
    struct SvThrowCounter : clang::RecursiveASTVisitor<SvThrowCounter> {
      unsigned matches = 0;
      bool VisitCallExpr(const clang::CallExpr *ce) {
        if (isStdOutOfRangeThrowDecl(ce->getDirectCallee()))
          ++matches;
        return true;
      }
    } svCounter;
    svCounter.TraverseStmt(const_cast<clang::Stmt *>(def->getBody()));
    return svCounter.matches == 1 ? std::optional(CheckKind::IndexAccess)
                                  : std::nullopt;
  }

  // GCC libstdc++ `basic_string::_M_check(size_t __pos, const char *) const`:
  // member checking `if (__pos > this->size()) __throw_out_of_range_fmt(...);`
  // and returning `__pos`.
  if (isGlibcxxBasicStringCheck(fd)) {
    auto *cmd = llvm::cast<clang::CXXMethodDecl>(fd);
    if (!fn.getBody().hasOneBlock() ||
        fn.getBody().front().getNumArguments() != 3)
      return std::nullopt;
    bool hasCheckOp = false;
    llvm::SmallVector<cir::CallOp, 2> throwCalls;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasCheckOp = true;
      if (auto call = mlir::dyn_cast<cir::CallOp>(op);
          call && isStdOutOfRangeThrowCall(call, *symbolTable))
        throwCalls.push_back(call);
    });
    if (hasCheckOp || throwCalls.size() != 1)
      return std::nullopt;
    RemovableThrowCheck removable = findRemovableThrowCheck(
        throwCalls.front(), fn, cmd->getParent(), /*isOptional=*/false,
        *symbolTable, /*allowEqual=*/true);
    if (!removable.ifOp || !removable.ifOp.getElseRegion().empty())
      return std::nullopt;
    auto ret = mlir::dyn_cast<cir::ReturnOp>(
        fn.getBody().front().getTerminator()); // debug-ops: terminator
    if (!ret || ret.getNumOperands() != 1)
      return std::nullopt;
    mlir::Value retVal = ret.getOperand(0);
    if (!isFuncParamValue(retVal, fn, 1)) {
      auto rld = retVal.getDefiningOp<cir::LoadOp>();
      auto rslot =
          rld ? rld.getAddr().getDefiningOp<cir::AllocaOp>() : cir::AllocaOp{};
      mlir::Value stored;
      if (!rld || !rslot || rld.getIsVolatile() || rld.getMemOrder())
        return std::nullopt;
      bool slotOk = true;
      for (mlir::Operation *u : cir::nonDebugUsers(rslot.getResult())) {
        if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
          if (st.getAddr() != rslot.getResult() || st.getIsVolatile() ||
              st.getMemOrder() || stored) {
            slotOk = false;
            break;
          }
          stored = st.getValue();
        } else if (u != rld.getOperation() &&
                   !mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
          slotOk = false;
          break;
        }
      }
      if (!slotOk || !stored || !isFuncParamValue(stored, fn, 1))
        return std::nullopt;
    }
    for (mlir::Operation &op : fn.getBody().front()) {
      if (&op == removable.ifOp.getOperation() || cir::isDebugOp(&op))
        continue;
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::CmpOp,
                    cir::ExpectOp, cir::ReturnOp, cir::LifetimeStartOp,
                    cir::LifetimeEndOp>(op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
          ld && !ld.getIsVolatile() && !ld.getMemOrder())
        continue;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
          st && !st.getIsVolatile() && !st.getMemOrder() &&
          st.getAddr().getDefiningOp<cir::AllocaOp>())
        continue;
      if (auto c = mlir::dyn_cast<cir::CallOp>(op);
          c && !c.isIndirect() && !c.getException() && c.getCleanup().empty() &&
          c.getArgOperands().size() == 1 &&
          isFuncParamValue(c.getArgOperands()[0], fn, 0)) {
        auto cal =
            symbolTable->lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
        auto *szMd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            cal ? getFunctionDecl(cal) : nullptr);
        if (szMd && szMd->isConst() && szMd->getIdentifier() &&
            szMd->getName() == "size" && szMd->getParent() == cmd->getParent())
          continue;
      }
      return std::nullopt;
    }
    struct StrCheckCounter : clang::RecursiveASTVisitor<StrCheckCounter> {
      unsigned matches = 0;
      bool VisitCallExpr(const clang::CallExpr *ce) {
        if (isStdOutOfRangeThrowDecl(ce->getDirectCallee()))
          ++matches;
        return true;
      }
    } strCounter;
    strCounter.TraverseStmt(const_cast<clang::Stmt *>(def->getBody()));
    return strCounter.matches == 1 ? std::optional(CheckKind::IndexAccess)
                                   : std::nullopt;
  }

  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || (md->isStatic() && !isFollyExpectedRequireValue(fd)))
    return std::nullopt;

  // `folly::Try<T>::throwUnlessValue() const`: `switch (this->contains_)`
  // where `Contains::VALUE` (0) returns immediately with no side effects and
  // every other case throws.
  if (isFollyTryThrowUnlessValue(fd)) {
    if (!fn.getBody().hasOneBlock() ||
        fn.getBody().front().getNumArguments() != 1 ||
        !mlir::isa<cir::VoidType>(fn.getFunctionType().getReturnType()))
      return std::nullopt;
    // Verify `Contains::VALUE` is enumerator 0 on `TryBase<T>` / `Try<T>`.
    std::optional<int64_t> valueEnumVal;
    auto findValueEnum = [&](const clang::CXXRecordDecl *r) {
      if (!r || !r->hasDefinition())
        return;
      for (const clang::Decl *d : r->decls()) {
        if (auto *ed = llvm::dyn_cast<clang::EnumDecl>(d)) {
          if (ed->getIdentifier() && ed->getName() == "Contains") {
            for (const clang::EnumConstantDecl *ec : ed->enumerators())
              if (ec->getIdentifier() && ec->getName() == "VALUE")
                valueEnumVal = ec->getInitVal().getSExtValue();
          }
        }
      }
    };
    findValueEnum(md->getParent());
    if (!valueEnumVal && md->getParent()->hasDefinition()) {
      for (const clang::CXXBaseSpecifier &bs : md->getParent()->bases())
        findValueEnum(bs.getType()->getAsCXXRecordDecl());
    }
    if (!valueEnumVal)
      return std::nullopt;

    cir::SwitchOp swOp;
    bool ok = true;
    fn.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
      if (isCheckOp(op)) {
        ok = false;
        return;
      }
      if (auto sw = mlir::dyn_cast<cir::SwitchOp>(op)) {
        if (swOp)
          ok = false;
        swOp = sw;
        return;
      }
      if (swOp && swOp->isProperAncestor(op))
        return;
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp,
                    cir::GetMemberOp, cir::BaseClassAddrOp, cir::ScopeOp,
                    cir::ReturnOp, cir::YieldOp, cir::LifetimeStartOp,
                    cir::LifetimeEndOp>(op))
        return;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
          ld && !ld.getIsVolatile() && !ld.getMemOrder())
        return;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
          st && !st.getIsVolatile() && !st.getMemOrder() &&
          st.getAddr().getDefiningOp<cir::AllocaOp>())
        return;
      ok = false;
    });
    if (!ok || !swOp)
      return std::nullopt;
    // Switch condition must load `this->contains_` (through base_class_addr).
    auto condLd = swOp.getCondition().getDefiningOp<cir::LoadOp>();
    if (!condLd || condLd.getIsVolatile() || condLd.getMemOrder())
      return std::nullopt;
    auto gm = condLd.getAddr().getDefiningOp<cir::GetMemberOp>();
    if (!gm || gm.getName() != "contains_")
      return std::nullopt;
    mlir::Value obj = gm.getAddr();
    if (auto bca = obj.getDefiningOp<cir::BaseClassAddrOp>())
      obj = bca.getDerivedAddr();
    if (!isFuncParamValue(obj, fn, 0))
      return std::nullopt;
    // Verify the `Contains::VALUE` case executes ONLY `cir.return` (no side
    // effects when `hasValue()` holds).
    bool sawValueCase = false;
    for (mlir::Operation &caseOp : swOp.getBody().front()) {
      auto c = mlir::dyn_cast<cir::CaseOp>(caseOp);
      if (!c)
        continue;
      if (c.getKind() != cir::CaseOpKind::Equal)
        continue;
      for (mlir::Attribute a : c.getValue()) {
        if (auto ia = mlir::dyn_cast<cir::IntAttr>(a);
            ia && ia.getValue().getSExtValue() == *valueEnumVal) {
          if (c.getValue().size() != 1 || !c.getCaseRegion().hasOneBlock())
            return std::nullopt;
          for (mlir::Operation &inner : c.getCaseRegion().front()) {
            if (!mlir::isa<cir::ReturnOp>(inner) && !cir::isDebugOp(&inner))
              return std::nullopt;
          }
          if (!mlir::isa<cir::ReturnOp>(
                  c.getCaseRegion().front().getTerminator()))
            return std::nullopt;
          sawValueCase = true;
        }
      }
    }
    return sawValueCase ? std::optional(CheckKind::OptionalEngaged)
                        : std::nullopt;
  }

  bool isOptional = false;
  bool isStdExpected = false;
  bool isNonstdExpected = false;
  bool isFollyTryException = false;
  bool isSlicePos = false;
  bool isRangeHelper = false;
  bool isFollyRequireHelper = false;
  bool isFollyExpectedHelper = false;
  bool isFollyExpectedErrorHelper = false;
  bool isThriftOptFieldHelper = false;
  bool isThriftOptBoxedHelper = false;
  bool isThriftUnionFieldHelper = false;
  const clang::CXXRecordDecl *checkedRD = md->getParent();
  if (isPrimaryStdOptional(md->getParent()) && md->getNumParams() == 0 &&
      md->getIdentifier() && md->getName() == "value") {
    isOptional = true;
  } else if (isPrimaryStdExpected(md->getParent()) && md->getNumParams() == 0 &&
             md->getIdentifier() && md->getName() == "value") {
    isStdExpected = true;
  } else if (isPrimaryNonstdExpected(md->getParent()) &&
             md->getNumParams() == 0 && md->getIdentifier() &&
             md->getName() == "value") {
    isNonstdExpected = true;
  } else if (isPrimaryFollyTry(md->getParent()) && md->getNumParams() == 0 &&
             md->getIdentifier() && md->getName() == "exception") {
    isFollyTryException = true;
  } else if (isFollyOptionalRequireValue(fd)) {
    isFollyRequireHelper = true;
  } else if (isFollyExpectedRequireValue(fd)) {
    isFollyExpectedHelper = true;
  } else if (isFollyExpectedRequireError(fd)) {
    isFollyExpectedErrorHelper = true;
  } else if (isThriftOptionalFieldRefThrowIfUnset(fd)) {
    isThriftOptFieldHelper = true;
  } else if (isThriftOptionalBoxedFieldRefThrowIfUnset(fd)) {
    isThriftOptBoxedHelper = true;
  } else if (isThriftUnionFieldRefThrowIfUnset(fd)) {
    isThriftUnionFieldHelper = true;
  } else if (isGlibcxxVectorRangeCheck(fd)) {
    isRangeHelper = true;
  } else if (md->isConst() && md->getIdentifier() && md->getNumParams() == 2 &&
             md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
             md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
             ((md->getName() == "substr" &&
               isStdOrCudaStdRecordNamed(md->getParent(),
                                         {"basic_string_view"}) &&
               isSupportedStdContainer(md->getParent())) ||
              (md->getName() == "subpiece" &&
               isFollyPtrRange(md->getParent())))) {
    isSlicePos = true;
  } else if (isStdStringSubstrCtor(fd)) {
    isSlicePos = true;
  } else if (const clang::CXXRecordDecl *srcRD =
                 follyRangeSliceCtorSourceRD(fd)) {
    if (srcRD->getCanonicalDecl() == md->getParent()->getCanonicalDecl())
      return std::nullopt;
    isSlicePos = true;
    checkedRD = srcRD;
  } else if (!md->isConst() && md->getIdentifier() &&
             (md->getName() == "erase" || md->getName() == "insert" ||
              md->getName() == "replace" || md->getName() == "assign" ||
              md->getName() == "append") &&
             isStdRecordNamed(md->getParent(), {"basic_string"}) &&
             isSupportedStdContainer(md->getParent()) &&
             accessorOf(fd) == Accessor::SlicePos) {
    isSlicePos = true;
  } else if (md->isConst() && md->getIdentifier() &&
             (md->getName() == "compare" || md->getName() == "copy") &&
             (isStdRecordNamed(md->getParent(), {"basic_string"}) ||
              isStdOrCudaStdRecordNamed(md->getParent(),
                                        {"basic_string_view"})) &&
             isSupportedStdContainer(md->getParent()) &&
             accessorOf(fd) == Accessor::SlicePos) {
    isSlicePos = true;
  } else if (!md->isConst() && md->getIdentifier() && md->getNumParams() == 1 &&
             md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
             (md->getName() == "advance" || md->getName() == "subtract") &&
             isFollyPtrRange(md->getParent())) {
    isSlicePos = true;
  } else if (md->getIdentifier() && md->getName() == "at" &&
             md->getNumParams() == 1 &&
             md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
             (((isStdRecordNamed(md->getParent(),
                                 {"vector", "basic_string", "basic_string_view",
                                  "array", "span"}) ||
                isStdOrCudaStdRecordNamed(md->getParent(),
                                          {"basic_string_view", "array", "span",
                                           "inplace_vector"})) &&
               isSupportedStdContainer(md->getParent())) ||
              isPrimaryStdDeque(md->getParent()) ||
              isSupportedFollyAtContainer(md->getParent()))) {
    // Container `at(size_type)`.
  } else if (md->getIdentifier() && stdBitsetExtent(md->getParent()) &&
             (((md->getName() == "test" || md->getName() == "reset" ||
                md->getName() == "flip") &&
               md->getNumParams() == 1 &&
               md->getParamDecl(0)->getType()->isUnsignedIntegerType()) ||
              (md->getName() == "set" && md->getNumParams() == 2 &&
               md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
               md->getParamDecl(1)->getType()->isBooleanType()))) {
    // `std::bitset<N>::{test, set, reset, flip}()`.
  } else {
    return std::nullopt;
  }

  // Must not mix direct trap/assert check ops with a throw check.
  bool hasCheckOp = false;
  llvm::SmallVector<cir::CallOp, 2> throwCalls;
  llvm::SmallVector<cir::ThrowOp, 2> directThrows;
  fn.getBody().walk([&](mlir::Operation *op) {
    if (isCheckOp(op))
      hasCheckOp = true;
    if (isStdExpected) {
      if (auto th = mlir::dyn_cast<cir::ThrowOp>(op);
          th && isStdBadExpectedDirectThrow(th))
        directThrows.push_back(th);
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
      bool match =
          isThriftUnionFieldHelper
              ? isThriftBadUnionFieldThrowCall(call, *symbolTable)
          : (isThriftOptFieldHelper || isThriftOptBoxedHelper)
              ? isThriftBadOptionalFieldThrowCall(call, *symbolTable)
          : (isFollyExpectedHelper || isFollyExpectedErrorHelper)
              ? isFollyBadExpectedThrowCall(call, *symbolTable)
          : isFollyRequireHelper
              ? isFollyOptionalEmptyThrowCall(call, *symbolTable)
          : isFollyTryException
              ? isFollyTryExceptionThrowCall(call, *symbolTable)
          : isNonstdExpected ? isNonstdExpectedRethrowCall(call, *symbolTable)
          : isStdExpected    ? (isStdBadExpectedThrowCall(call, *symbolTable) ||
                             isStdBadExpectedCxaThrowCall(call))
          : isOptional       ? isStdBadOptionalThrowCall(call, *symbolTable)
                             : isStdOutOfRangeThrowCall(call, *symbolTable);
      if (match)
        throwCalls.push_back(call);
    }
  });
  bool isDirectExpectedThrow =
      isStdExpected && throwCalls.empty() && directThrows.size() == 1;
  if (hasCheckOp || (!isDirectExpectedThrow &&
                     ((isFollyExpectedHelper || isFollyExpectedErrorHelper ||
                       isThriftUnionFieldHelper)
                          ? throwCalls.empty()
                          : throwCalls.size() != 1)))
    return std::nullopt;

  RemovableThrowCheck removable;
  if (isFollyExpectedHelper || isFollyExpectedErrorHelper ||
      isThriftUnionFieldHelper) {
    if (!fn.getBody().hasOneBlock() ||
        fn.getBody().front().getNumArguments() != 1)
      return std::nullopt;
    cir::IfOp topIf;
    for (mlir::Operation &op : fn.getBody().front()) {
      if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
        if (topIf)
          return std::nullopt;
        topIf = ifOp;
      }
    }
    auto thenAlwaysUnreachable = [&](mlir::Region &r) -> bool {
      mlir::Region *cur = &r;
      for (unsigned depth = 0; depth < 4; ++depth) {
        if (!cur->hasOneBlock())
          return false;
        mlir::Block &b = cur->front();
        mlir::Operation *term = b.getTerminator(); // debug-ops: terminator
        if (mlir::isa<cir::UnreachableOp>(term))
          return true;
        if (!mlir::isa<cir::YieldOp>(term))
          return false;
        mlir::Operation *prev = cir::prevNonDebugOp(term);
        auto scope = mlir::dyn_cast_or_null<cir::ScopeOp>(prev);
        if (!scope)
          return false;
        cur = &scope.getScopeRegion();
      }
      return false;
    };
    if (!topIf || topIf->getNumResults() != 0 ||
        !topIf.getElseRegion().empty() ||
        !thenAlwaysUnreachable(topIf.getThenRegion()))
      return std::nullopt;
    bool condOk =
        isThriftUnionFieldHelper
            ? isThriftUnionFieldRefRequireCond(topIf.getCondition(), fn,
                                               md->getParent(), *symbolTable)
            : isFollyExpectedRequireCond(
                  topIf.getCondition(), fn, md->getParent(), *symbolTable,
                  /*wantError=*/isFollyExpectedErrorHelper);
    if (!condOk)
      return std::nullopt;
    for (cir::CallOp tc : throwCalls)
      if (!topIf->isProperAncestor(tc))
        return std::nullopt;
    removable = {topIf, {}, false};
  } else if (isFollyRequireHelper || isThriftOptFieldHelper ||
             isThriftOptBoxedHelper) {
    if (auto ifOp = throwCalls.front()->getParentOfType<cir::IfOp>()) {
      bool condOk =
          isThriftOptBoxedHelper
              ? isThriftUnionFieldRefRequireCond(ifOp.getCondition(), fn,
                                                 md->getParent(), *symbolTable)
          : isThriftOptFieldHelper
              ? isThriftOptionalFieldRefRequireCond(ifOp.getCondition(), fn,
                                                    *symbolTable)
              : isFollyOptionalRequireCond(ifOp.getCondition(), fn);
      if (ifOp->getNumResults() == 0 && ifOp.getElseRegion().empty() &&
          ifOp.getThenRegion().hasOneBlock() &&
          throwCalls.front()->getParentRegion() == &ifOp.getThenRegion() &&
          isPureThrowBlock(ifOp.getThenRegion().front(), throwCalls.front(),
                           *symbolTable) &&
          condOk)
        removable = {ifOp, {}, false};
    }
  } else if (isDirectExpectedThrow) {
    removable = findEarlyReturnThrowCheck(directThrows.front(), fn, checkedRD,
                                          /*isOptional=*/false,
                                          /*isStdExpected=*/true, *symbolTable);
  } else {
    removable = findRemovableThrowCheck(
        throwCalls.front(), fn, checkedRD, isOptional, *symbolTable,
        /*allowEqual=*/isSlicePos,
        /*isStdExpected=*/isStdExpected || isNonstdExpected ||
            isFollyTryException,
        /*posArgIdx=*/accessorIndexArg(fd),
        /*objArgIdx=*/accessorObjectArg(fd));
  }
  if (!removable)
    return std::nullopt;

  // For `_M_range_check`, `folly::Optional::require_value`, and
  // `folly::Expected::requireValue{,Move}` / `requireError`, verify the helper
  // performs no other side effects outside the removable `cir.if`, so erasing
  // the helper call in `.nochk` is observationally identical.
  if (isRangeHelper || isFollyRequireHelper || isFollyExpectedHelper ||
      isFollyExpectedErrorHelper || isThriftOptFieldHelper ||
      isThriftOptBoxedHelper || isThriftUnionFieldHelper) {
    if (!removable.ifOp || !fn.getBody().hasOneBlock())
      return std::nullopt;
    for (mlir::Operation &op : fn.getBody().front()) {
      if (&op == removable.ifOp.getOperation())
        continue;
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::CmpOp,
                    cir::UnaryOp, cir::ExpectOp, cir::GetMemberOp,
                    cir::BaseClassAddrOp, cir::ReturnOp, cir::LifetimeStartOp,
                    cir::LifetimeEndOp>(op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
          ld && !ld.getIsVolatile() && !ld.getMemOrder())
        continue;
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
          st && !st.getIsVolatile() && !st.getMemOrder() &&
          st.getAddr().getDefiningOp<cir::AllocaOp>())
        continue;
      if (isThriftOptFieldHelper) {
        if (auto c = mlir::dyn_cast<cir::CallOp>(op);
            c && !c.isIndirect() && !c.getException() &&
            c.getCleanup().empty() && c.getArgOperands().size() == 1) {
          auto gm = c.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>();
          auto callee =
              symbolTable->lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
          auto *conv = llvm::dyn_cast_or_null<clang::CXXConversionDecl>(
              callee ? getFunctionDecl(callee) : nullptr);
          if (gm && gm.getName() == "bitref_" &&
              isFuncParamValue(gm.getAddr(), fn, 0) && conv &&
              !conv->isStatic() && conv->isConst() &&
              conv->getConversionType()->isBooleanType() &&
              isPrimaryThriftBitRef(conv->getParent()))
            continue;
        }
      }
      if (isRangeHelper || isFollyExpectedHelper ||
          isFollyExpectedErrorHelper || isThriftOptBoxedHelper ||
          isThriftUnionFieldHelper) {
        if (auto c = mlir::dyn_cast<cir::CallOp>(op);
            c && !c.isIndirect() && !c.getException() &&
            c.getCleanup().empty() && c.getArgOperands().size() == 1 &&
            isFuncParamValue(c.getArgOperands()[0], fn, 0)) {
          auto callee =
              symbolTable->lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              callee ? getFunctionDecl(callee) : nullptr);
          llvm::StringRef want =
              (isThriftUnionFieldHelper || isThriftOptBoxedHelper) ? "has_value"
              : isFollyExpectedErrorHelper
                  ? "hasError"
                  : (isFollyExpectedHelper ? "hasValue" : "size");
          if (cmd && cmd->isConst() && cmd->getIdentifier() &&
              cmd->getName() == want && cmd->getParent() == md->getParent())
            continue;
        }
      }
      return std::nullopt;
    }
  }

  // Confirm AST lockstep: matching throw call(s) in the AST body.
  struct ThrowCounter : clang::RecursiveASTVisitor<ThrowCounter> {
    bool isOptional;
    bool isStdExpected;
    bool isNonstdExpected;
    bool isFollyTryException;
    bool isFollyRequire;
    bool isFollyExpected;
    bool isThriftOptField;
    bool isThriftUnionField;
    unsigned matches = 0;
    bool VisitCallExpr(const clang::CallExpr *ce) {
      const clang::FunctionDecl *callee = ce->getDirectCallee();
      bool match = isThriftUnionField ? isThriftBadUnionFieldThrowDecl(callee)
                   : isThriftOptField
                       ? isThriftBadOptionalFieldThrowDecl(callee)
                   : isFollyExpected     ? isFollyBadExpectedThrowDecl(callee)
                   : isFollyRequire      ? isFollyOptionalEmptyThrowDecl(callee)
                   : isFollyTryException ? isFollyTryExceptionThrowDecl(callee)
                   : isNonstdExpected    ? isNonstdExpectedRethrowDecl(callee)
                   : isStdExpected       ? isStdBadExpectedThrowDecl(callee)
                   : isOptional          ? isStdBadOptionalThrowDecl(callee)
                                         : isStdOutOfRangeThrowDecl(callee);
      if (match)
        ++matches;
      return true;
    }
    bool VisitCXXThrowExpr(const clang::CXXThrowExpr *te) {
      if (isStdExpected && te->getSubExpr() &&
          isStdBadExpectedAccessType(te->getSubExpr()->getType()))
        ++matches;
      return true;
    }
  } counter;
  counter.isOptional = isOptional;
  counter.isStdExpected = isStdExpected;
  counter.isNonstdExpected = isNonstdExpected;
  counter.isFollyTryException = isFollyTryException;
  counter.isFollyRequire = isFollyRequireHelper;
  counter.isFollyExpected = isFollyExpectedHelper || isFollyExpectedErrorHelper;
  counter.isThriftOptField = isThriftOptFieldHelper || isThriftOptBoxedHelper;
  counter.isThriftUnionField = isThriftUnionFieldHelper;
  counter.TraverseStmt(const_cast<clang::Stmt *>(def->getBody()));
  if ((isFollyExpectedHelper || isFollyExpectedErrorHelper ||
       isThriftUnionFieldHelper)
          ? counter.matches == 0
          : counter.matches != 1)
    return std::nullopt;
  return (isOptional || isStdExpected || isNonstdExpected ||
          isFollyTryException || isFollyRequireHelper ||
          isFollyExpectedHelper || isFollyExpectedErrorHelper ||
          isThriftOptFieldHelper || isThriftOptBoxedHelper ||
          isThriftUnionFieldHelper)
             ? CheckKind::OptionalEngaged
             : CheckKind::IndexAccess;
}

bool LibcxxRedundantChecksPass::comparatorIsStrictWeakOrder(
    cir::FuncOp fn, const clang::FunctionDecl *fd) {
  const clang::ParmVarDecl *comp = nullptr;
  for (const clang::ParmVarDecl *p : fd->parameters())
    if (p->getIdentifier() && p->getName() == "__comp")
      comp = p;
  if (!comp)
    return false;
  const clang::CXXRecordDecl *rd =
      comp->getType().getNonReferenceType()->getAsCXXRecordDecl();
  if (!rd || !rd->hasDefinition())
    return false;
  rd = rd->getDefinition();

  // One call operator, so every call in the sort reaches the same body or the
  // same template.
  clang::DeclarationName callName =
      astCtx->DeclarationNames.getCXXOperatorName(clang::OO_Call);
  if (!rd->lookup(callName).isSingleResult())
    return false;

  bool sawCall = false;
  bool allProven = true;
  fn.getBody().walk([&](mlir::Operation *op) {
    auto call = mlir::dyn_cast<cir::CIRCallOpInterface>(op);
    if (!call || !allProven)
      return;
    auto callee = op->getAttrOfType<mlir::FlatSymbolRefAttr>("callee");
    if (!callee)
      return;
    auto calleeFn = symbolTable->lookup<cir::FuncOp>(callee.getValue());
    if (!calleeFn)
      return;
    auto *md =
        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(calleeFn));
    if (!md || md->getParent()->getCanonicalDecl() != rd->getCanonicalDecl() ||
        md->getOverloadedOperator() != clang::OO_Call)
      return;
    sawCall = true;
    if (!isKeyComparison(md))
      allProven = false;
  });
  return sawCall && allProven;
}

/// `v` is at most PTRDIFF_MAX. `boundedArg`, when set, is a function argument
/// already known to be.
bool LibcxxRedundantChecksPass::isBoundedLength(mlir::Value v,
                                                mlir::Value boundedArg,
                                                unsigned depth) {
  if (depth > 8)
    return false;
  if (boundedArg && v == boundedArg)
    return true;
  mlir::Operation *def = v.getDefiningOp();
  if (!def)
    return false;

  // At most PTRDIFF_MAX of the length's own width: size_t and ptrdiff_t
  // have the same width.
  if (auto c = mlir::dyn_cast<cir::ConstantOp>(def)) {
    auto intAttr = mlir::dyn_cast<cir::IntAttr>(c.getValue());
    auto ty = mlir::dyn_cast<cir::IntType>(c.getType());
    return intAttr && ty && ty.getWidth() > 1 &&
           intAttr.getValue().isIntN(ty.getWidth() - 1);
  }

  if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
    if (cast.getKind() == cir::CastKind::bool_to_int)
      return true;
    if (cast.getKind() != cir::CastKind::integral)
      return false;
    auto src = mlir::dyn_cast<cir::IntType>(cast.getSrc().getType());
    auto dst = mlir::dyn_cast<cir::IntType>(cast.getType());
    return src && dst && src.isUnsigned() && src.getWidth() < dst.getWidth() &&
           src.getWidth() < 64;
  }

  // size() and length() of a libc++ container whose elements live in one
  // allocated object: LLVM's memory model caps every allocated object at
  // PTRDIFF_MAX bytes, and libc++'s vector and string never hold more
  // elements than their storage.
  if (auto call = mlir::dyn_cast<cir::CallOp>(def)) {
    auto callee = call.getCalleeAttr();
    if (!callee)
      return false;
    auto calleeFn = symbolTable->lookup<cir::FuncOp>(callee.getValue());
    if (!calleeFn)
      return false;
    auto *md =
        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(calleeFn));
    if (!md || !md->isConst() || md->getNumParams() != 0 ||
        !md->getIdentifier() ||
        !(md->getName() == "size" || md->getName() == "length"))
      return false;
    llvm::StringRef nm = md->getName();
    const auto *parent = md->getParent();
    if (nm == "size" || nm == "length") {
      if (isStdRecordNamed(parent, {"basic_string", "basic_string_view"}) ||
          isStdOrCudaStdRecordNamed(parent, {"basic_string_view"}) ||
          isPrimaryFollyFBString(parent))
        return true;
    }
    if (nm == "size") {
      if (isStdRecordNamed(parent, {"vector", "array"}) ||
          isStdOrCudaStdRecordNamed(parent, {"array", "inplace_vector"}))
        return true;
      if (isSupportedFollyAtContainer(parent) && parent->getName() != "Range")
        return true;
    }
    return false;
  }

  // A local written once, whose address goes nowhere else.
  if (auto load = mlir::dyn_cast<cir::LoadOp>(def)) {
    if (load.getIsVolatile())
      return false;
    auto alloca = load.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!alloca)
      return false;
    cir::StoreOp onlyStore;
    for (mlir::OpOperand &use : alloca->getUses()) {
      mlir::Operation *user = use.getOwner();
      if (auto l = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (l.getIsVolatile())
          return false;
        continue;
      }
      auto store = mlir::dyn_cast<cir::StoreOp>(user);
      if (!store || store.getAddr() != alloca.getResult() || onlyStore ||
          store.getIsVolatile())
        return false;
      onlyStore = store;
    }
    return onlyStore &&
           isBoundedLength(onlyStore.getValue(), boundedArg, depth + 1);
  }
  return false;
}

/// The string_view constructor a call reaches, through an alias.
cir::FuncOp LibcxxRedundantChecksPass::stringViewCtorCallee(cir::CallOp call) {
  auto callee = call.getCalleeAttr();
  if (!callee || call.getArgOperands().size() != 3)
    return {};
  auto fn = symbolTable->lookup<cir::FuncOp>(callee.getValue());
  for (unsigned i = 0; fn && fn.getAliasee() && i < 4; ++i)
    fn = symbolTable->lookup<cir::FuncOp>(*fn.getAliasee());
  if (!fn || !stringViewCtors.count(fn))
    return {};
  return fn;
}

/// A copy of `fn` without checks differs from `fn`: it has length checks, or
/// it passes its own length on to a constructor that has them.
bool LibcxxRedundantChecksPass::needsUncheckedCopy(cir::FuncOp fn,
                                                   unsigned depth) {
  auto it = needsCopy.find(fn);
  if (it != needsCopy.end())
    return it->second;
  if (depth > 4)
    return false;
  bool result = !stringViewCtors.lookup(fn).traps.empty();
  if (!result) {
    mlir::Value lenArg = fn.getBody().front().getArgument(2);
    fn.getBody().walk([&](cir::CallOp call) {
      cir::FuncOp callee = stringViewCtorCallee(call);
      if (callee && callee != fn &&
          isBoundedLength(call.getArgOperands()[2], lenArg) &&
          needsUncheckedCopy(callee, depth + 1))
        result = true;
    });
  }
  needsCopy[fn] = result;
  return result;
}

/// Sends every string_view constructor call in `fn` whose length is bounded
/// to a copy of the constructor without the check.
void LibcxxRedundantChecksPass::redirectBoundedCalls(cir::FuncOp fn,
                                                     mlir::Value boundedArg) {
  fn.getBody().walk([&](cir::CallOp call) {
    cir::FuncOp callee = stringViewCtorCallee(call);
    if (!callee || !isBoundedLength(call.getArgOperands()[2], boundedArg) ||
        !needsUncheckedCopy(callee))
      return;
    cir::FuncOp copy = getUncheckedCopy(callee);
    call.setCalleeAttr(mlir::FlatSymbolRefAttr::get(copy.getSymNameAttr()));
    ++numStringViewLengthCalls;
  });
}

cir::FuncOp LibcxxRedundantChecksPass::cloneUnchecked(cir::FuncOp fn) {
  cir::FuncOp copy = fn.clone();
  copy.setSymName((fn.getSymName() + ".nochk").str());
  copy.setSymVisibility("private");
  copy.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
  copy.setComdat(false);
  copy->removeAttr("comdat_name");
  copy.setGlobalVisibilityAttr(cir::VisibilityAttr::get(&getContext()));
  copy.removeAstAttr();
  fn->getBlock()->getOperations().insertAfter(fn->getIterator(), copy);
  symbolTable->insert(copy);
  uncheckedCopies[fn] = copy;
  return copy;
}

cir::FuncOp LibcxxRedundantChecksPass::getUncheckedCopy(cir::FuncOp fn) {
  auto it = uncheckedCopies.find(fn);
  if (it != uncheckedCopies.end())
    return it->second;

  cir::FuncOp copy = cloneUnchecked(fn);
  const FunctionChecks &fc = stringViewCtors.lookup(fn);
  llvm::SmallVector<mlir::Operation *, 8> traps;
  copy.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (isCheckOp(op))
      traps.push_back(op);
  });
  assert(traps.size() == fc.traps.size() &&
         "a copy has the traps of its original");
  if (fc.firstTrapOnly) {
    eraseRemovableCheckOp(traps.front(), *symbolTable);
    ++numStringViewLengthChecks;
  } else {
    for (mlir::Operation *trap : traps)
      eraseRemovableCheckOp(trap, *symbolTable);
    numStringViewLengthChecks += traps.size();
  }

  // The copy is called only with a bounded length.
  redirectBoundedCalls(copy, copy.getBody().front().getArgument(2));
  return copy;
}

cir::FuncOp LibcxxRedundantChecksPass::accessorCallee(cir::CallOp call) {
  auto callee = call.getCalleeAttr();
  if (!callee || call.getArgOperands().empty())
    return {};
  auto fn = symbolTable->lookup<cir::FuncOp>(callee.getValue());
  for (unsigned i = 0; fn && fn.getAliasee() && i < 4; ++i)
    fn = symbolTable->lookup<cir::FuncOp>(*fn.getAliasee());
  if (!fn || !accessors.count(fn))
    return {};
  return fn;
}

/// The counted loop `s` proves `call`'s check: the call is in its body, on
/// the container whose size() bounds the loop, which keeps its size while
/// the loop runs, and the index is at most the induction variable. There
/// 0 <= i < c.size() holds, so c holds an element and `c[index]` is in
/// bounds.
std::optional<lo::ContainerCall>
classifyGuardContainerCall(cir::CallOp call, mlir::SymbolTable &symTable) {
  if (std::optional<lo::ContainerCall> cc = lo::classifyContainerCall(call))
    return cc;
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 1)
    return std::nullopt;
  auto callee = symTable.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0 ||
      !md->getIdentifier())
    return std::nullopt;
  if (isInFollyNamespace(md->getParent()->getDeclContext()) &&
      !cir::stdlib::isVettedLibraryMember(md, md->getParent()))
    return std::nullopt;
  llvm::StringRef name = md->getName();
  if (isPrimaryFollyFBString(md->getParent())) {
    if (name == "size" || name == "length")
      return lo::ContainerCall{lo::ContainerFamily::BasicString,
                               lo::ContainerMember::Size,
                               call.getArgOperands()[0]};
    if (name == "empty")
      return lo::ContainerCall{lo::ContainerFamily::BasicString,
                               lo::ContainerMember::Empty,
                               call.getArgOperands()[0]};
  }
  if (isPrimaryStdDeque(md->getParent()) || isPrimaryStdList(md->getParent()) ||
      isPrimaryStdContainerAdaptor(md->getParent()) ||
      (isSupportedFollyAtContainer(md->getParent()) &&
       md->getParent()->getName() != "Range")) {
    if (name == "size")
      return lo::ContainerCall{lo::ContainerFamily::Vector,
                               lo::ContainerMember::Size,
                               call.getArgOperands()[0]};
    if (name == "empty")
      return lo::ContainerCall{lo::ContainerFamily::Vector,
                               lo::ContainerMember::Empty,
                               call.getArgOperands()[0]};
  }
  if ((isStdOrCudaStdRecordNamed(md->getParent(),
                                 {"basic_string_view", "span", "array"}) &&
       isSupportedStdContainer(md->getParent())) ||
      isFollyPtrRange(md->getParent())) {
    if (name == "size" ||
        (name == "length" &&
         isStdOrCudaStdRecordNamed(md->getParent(), {"basic_string_view"})))
      return lo::ContainerCall{lo::ContainerFamily::Span,
                               lo::ContainerMember::Size,
                               call.getArgOperands()[0]};
    if (name == "empty")
      return lo::ContainerCall{lo::ContainerFamily::Span,
                               lo::ContainerMember::Empty,
                               call.getArgOperands()[0]};
  }
  if ((isStdRecordNamed(md->getParent(), {"vector", "basic_string"}) ||
       isStdOrCudaStdRecordNamed(md->getParent(), {"inplace_vector"})) &&
      isSupportedStdContainer(md->getParent())) {
    bool isStr = isStdRecordNamed(md->getParent(), {"basic_string"});
    lo::ContainerFamily fam =
        isStr ? lo::ContainerFamily::BasicString : lo::ContainerFamily::Vector;
    if (name == "size" || (isStr && name == "length"))
      return lo::ContainerCall{fam, lo::ContainerMember::Size,
                               call.getArgOperands()[0]};
    if (name == "empty")
      return lo::ContainerCall{fam, lo::ContainerMember::Empty,
                               call.getArgOperands()[0]};
  }
  if (stdBitsetExtent(md->getParent()) && name == "size")
    return lo::ContainerCall{lo::ContainerFamily::Array,
                             lo::ContainerMember::Size,
                             call.getArgOperands()[0]};
  return std::nullopt;
}

/// Proves `call` is in bounds when enclosed in a `cir.for` whose pure `cond`
/// region tests unsigned `iv < obj.size()` (via `classifyGuardContainerCall`),
/// `iv` lives in an unescaped local slot with zero stores inside `body`, and
/// `body` contains no operation that can mutate `obj`'s size. Because `cond`
/// runs before every iteration with unsigned `iv`, `0 <= iv < obj.size()` holds
/// throughout `body` regardless of initial value or step.
bool LibcxxRedundantChecksPass::provenBySizeBoundedForLoop(cir::CallOp call,
                                                           Accessor acc,
                                                           lo::LoopAnalysis &la,
                                                           unsigned indexArg,
                                                           unsigned objectArg) {
  if (acc == Accessor::OptionalDeref || acc == Accessor::ExpectedError ||
      acc == Accessor::VariantGet ||
      cir::stdlib::ContainerStateAnalysis::isInExceptionRegion(call) ||
      objectArg >= call.getArgOperands().size())
    return false;
  if (acc == Accessor::SlicePos || acc == Accessor::Front ||
      acc == Accessor::Back) {
    cir::FuncOp callee = accessorCallee(call);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!md || !md->isConst())
      return false;
  }

  auto isUnescapedScalarSlot = [](cir::AllocaOp slot) -> bool {
    mlir::Type ty = slot.getAllocaType();
    if (!mlir::isa<cir::IntType, cir::BoolType, cir::SingleType,
                   cir::DoubleType>(ty))
      return false;
    for (mlir::Operation *u : cir::nonDebugUsers(slot.getResult())) {
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
        continue;
      if (auto l = mlir::dyn_cast<cir::LoadOp>(u)) {
        if (l.getAddr() != slot.getResult() || l.getIsVolatile() ||
            l.getMemOrder())
          return false;
        continue;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
        if (st.getAddr() != slot.getResult() ||
            st.getValue() == slot.getResult() || st.getIsVolatile() ||
            st.getMemOrder())
          return false;
        continue;
      }
      return false;
    }
    return true;
  };

  // Fail-closed address-slot collector: returns false (refusing the proof) if
  // the derivation chain exceeds 32 steps or hits an unhandled defining op, so
  // a deep or integer-mediated (`uintptr_t`) slot can never be silently missed.
  auto collectAddressSlots =
      [](mlir::Value v, llvm::SmallPtrSetImpl<mlir::Operation *> &out) -> bool {
    llvm::SmallVector<mlir::Value, 8> wl{v};
    llvm::SmallPtrSet<mlir::Operation *, 16> seen;
    unsigned steps = 0;
    while (!wl.empty()) {
      if (steps++ >= 32)
        return false;
      mlir::Value cur = wl.pop_back_val();
      if (!cur)
        return false;
      mlir::Operation *def = cur.getDefiningOp();
      if (!def)
        continue; // BlockArgument: base parameter, no local slot.
      if (!seen.insert(def).second)
        continue;
      if (auto a = mlir::dyn_cast<cir::AllocaOp>(def)) {
        out.insert(a.getOperation());
        continue;
      }
      if (mlir::isa<cir::GetGlobalOp, cir::ConstantOp>(def))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(def)) {
        wl.push_back(ld.getAddr());
        continue;
      }
      if (auto c = mlir::dyn_cast<cir::CastOp>(def)) {
        wl.push_back(c.getSrc());
        continue;
      }
      if (auto gm = mlir::dyn_cast<cir::GetMemberOp>(def)) {
        wl.push_back(gm.getAddr());
        continue;
      }
      if (auto ge = mlir::dyn_cast<cir::GetElementOp>(def)) {
        wl.push_back(ge.getBase());
        continue;
      }
      if (auto bca = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
        wl.push_back(bca.getDerivedAddr());
        continue;
      }
      if (auto dca = mlir::dyn_cast<cir::DerivedClassAddrOp>(def)) {
        wl.push_back(dca.getBaseAddr());
        continue;
      }
      if (auto ps = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
        wl.push_back(ps.getBase());
        continue;
      }
      if (auto sel = mlir::dyn_cast<cir::SelectOp>(def)) {
        wl.push_back(sel.getTrueValue());
        wl.push_back(sel.getFalseValue());
        continue;
      }
      if (auto bin = mlir::dyn_cast<cir::BinOp>(def)) {
        wl.push_back(bin.getLhs());
        wl.push_back(bin.getRhs());
        continue;
      }
      return false;
    }
    return true;
  };

  mlir::Value callObj = call.getArgOperands()[objectArg];
  lo::Address objCall = la.decompose(callObj);
  if (objCall.kind == lo::BaseKind::Unknown)
    return false;
  llvm::SmallPtrSet<mlir::Operation *, 8> objAddrSlots;
  if (!collectAddressSlots(callObj, objAddrSlots))
    return false;

  for (mlir::Operation *anc = call->getParentOp();
       anc && !mlir::isa<cir::FuncOp>(anc); anc = anc->getParentOp()) {
    auto forOp = mlir::dyn_cast<cir::ForOp>(anc);
    if (!forOp || !forOp.getBody().isAncestor(call->getParentRegion()) ||
        !forOp.getCond().hasOneBlock())
      continue;
    mlir::Block &condBlk = forOp.getCond().front();
    auto condOp = mlir::dyn_cast<cir::ConditionOp>(
        condBlk.getTerminator()); // debug-ops: terminator
    if (!condOp)
      continue;
    auto cmp = condOp.getCondition().getDefiningOp<cir::CmpOp>();
    if (!cmp)
      continue;
    mlir::Value ivVal, szVal;
    if (cmp.getKind() == cir::CmpOpKind::lt) {
      ivVal = cmp.getLhs();
      szVal = cmp.getRhs();
    } else if (cmp.getKind() == cir::CmpOpKind::gt) {
      szVal = cmp.getLhs();
      ivVal = cmp.getRhs();
    } else {
      continue;
    }
    auto ivTy = mlir::dyn_cast<cir::IntType>(ivVal.getType());
    if (!ivTy || !ivTy.isUnsigned() || szVal.getType() != ivTy)
      continue;
    auto ivLd = ivVal.getDefiningOp<cir::LoadOp>();
    if (!ivLd || ivLd.getIsVolatile() || ivLd.getMemOrder())
      continue;
    auto ivSlot = ivLd.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!ivSlot || !isUnescapedScalarSlot(ivSlot))
      continue;
    auto szCall = szVal.getDefiningOp<cir::CallOp>();
    if (!szCall || szCall->getBlock() != &condBlk)
      continue;
    auto ubCC = classifyGuardContainerCall(szCall, *symbolTable);
    if (!ubCC || ubCC->member != lo::ContainerMember::Size ||
        ubCC->object.getType() != callObj.getType())
      continue;
    lo::Address objBound = la.decompose(ubCC->object);
    if (!sameObject(objCall, objBound))
      continue;
    llvm::SmallPtrSet<mlir::Operation *, 8> boundAddrSlots = objAddrSlots;
    if (!collectAddressSlots(ubCC->object, boundAddrSlots))
      continue;

    // Cond block must contain no calls or stores other than `szCall`.
    bool condPure = true;
    for (mlir::Operation &op : condBlk) {
      if (cir::isDebugOp(&op) || &op == szCall.getOperation() ||
          &op == condOp.getOperation())
        continue;
      if (mlir::isa<cir::ConstantOp, cir::CastOp, cir::CmpOp, cir::UnaryOp,
                    cir::ExpectOp, cir::GetMemberOp, cir::BaseClassAddrOp,
                    cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        continue;
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
          ld && !ld.getIsVolatile() && !ld.getMemOrder())
        continue;
      condPure = false;
      break;
    }
    if (!condPure)
      continue;

    // Body must never store to `ivSlot` and must preserve `obj`'s size.
    bool bodySafe = true;
    forOp.getBody().walk([&](mlir::Operation *op) {
      if (!bodySafe || cir::isDebugOp(op))
        return;
      if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
                    cir::BinOp, cir::ShiftOp, cir::CmpOp, cir::SelectOp,
                    cir::ExpectOp, cir::GetMemberOp, cir::GetElementOp,
                    cir::BaseClassAddrOp, cir::DerivedClassAddrOp,
                    cir::PtrStrideOp, cir::ScopeOp, cir::IfOp, cir::TernaryOp,
                    cir::YieldOp, cir::BreakOp, cir::ContinueOp, cir::ReturnOp,
                    cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        return;
      if (auto gg = mlir::dyn_cast<cir::GetGlobalOp>(op)) {
        if (!gg.getTls())
          return;
        bodySafe = false;
        return;
      }
      if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
        if (!ld.getIsVolatile() && !ld.getMemOrder())
          return;
        bodySafe = false;
        return;
      }
      if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
        auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!st.getIsVolatile() && !st.getMemOrder() && slot &&
            slot != ivSlot && !boundAddrSlots.contains(slot.getOperation()) &&
            isUnescapedScalarSlot(slot))
          return;
        bodySafe = false;
        return;
      }
      if (auto c = mlir::dyn_cast<cir::CallOp>(op)) {
        if (!c.isIndirect() && !c.getException() && c.getCleanup().empty()) {
          if (classifyGuardContainerCall(c, *symbolTable))
            return;
          if (c == call && acc == Accessor::Index)
            return;
          if (cir::FuncOp accFn = accessorCallee(c)) {
            auto *amd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                getFunctionDecl(accFn));
            if (amd && amd->isConst())
              return;
          }
        }
        bodySafe = false;
        return;
      }
      bodySafe = false;
    });
    if (!bodySafe)
      continue;

    if (acc != Accessor::Index && acc != Accessor::SlicePos)
      return true;
    if (indexArg >= call.getArgOperands().size())
      continue;
    if (auto idxLd =
            call.getArgOperands()[indexArg].getDefiningOp<cir::LoadOp>();
        idxLd && !idxLd.getIsVolatile() && !idxLd.getMemOrder() &&
        idxLd.getAddr() == ivSlot.getResult())
      return true;
  }
  return false;
}

bool LibcxxRedundantChecksPass::provenByLoop(cir::CallOp call, Accessor acc,
                                             const lo::LoopShape &s,
                                             lo::LoopAnalysis &la,
                                             unsigned indexArg,
                                             unsigned objectArg) {
  if (acc == Accessor::OptionalDeref || acc == Accessor::ExpectedError ||
      acc == Accessor::VariantGet || s.kind != lo::LoopKind::Counted ||
      s.step < 1 || objectArg >= call.getArgOperands().size() ||
      !cir::ForOp(s.loop).getBody().isAncestor(call->getParentRegion()))
    return false;
  if (acc == Accessor::SlicePos || acc == Accessor::Front ||
      acc == Accessor::Back) {
    cir::FuncOp callee = accessorCallee(call);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!md)
      return false;
    if (acc == Accessor::SlicePos && !md->isConst())
      return false;
    if ((acc == Accessor::Front || acc == Accessor::Back) && !md->isConst() &&
        md->getIdentifier() &&
        (md->getName() == "pop_back" || md->getName() == "pop_front" ||
         md->getName() == "pop"))
      return false;
  }
  // Constant-bound counted loop over a compile-time fixed-extent container
  // (`std::array<T, N>`, fixed-extent `std::span<T, N>`, or `std::bitset<N>`
  // with `N > 0`): `N` can never change during the loop (even under mutating
  // calls like `bitset::set(i)`), so `0 <= lb <= iv < N` proves `Index`.
  if (acc == Accessor::Index) {
    if (std::optional<uint64_t> extent = getFixedContainerExtent(
            call.getArgOperands()[0].getType(), getOperation())) {
      std::optional<int64_t> lb = constNonNegative(s.lowerBound);
      std::optional<uint64_t> ub;
      if (std::optional<int64_t> cUb = constNonNegative(s.upperBound)) {
        ub = uint64_t(*cUb);
      } else if (auto ubCall = s.upperBound.getDefiningOp<cir::CallOp>();
                 ubCall && !ubCall.isIndirect() &&
                 ubCall.getArgOperands().size() == 1) {
        if (auto callee = symbolTable->lookup<cir::FuncOp>(
                ubCall.getCalleeAttr().getValue())) {
          if (auto ast = mlir::dyn_cast_or_null<cir::ASTCXXMethodDeclAttr>(
                  callee.getAstAttr())) {
            const clang::CXXMethodDecl *md = ast.getAst();
            if (md && md->getIdentifier() && md->getName() == "size" &&
                md->getNumParams() == 0)
              ub = getFixedContainerExtent(ubCall.getArgOperands()[0].getType(),
                                           getOperation());
          }
        }
      }
      if (lb && ub) {
        bool boundOk = s.inclusive ? (*ub < *extent) : (*ub <= *extent);
        bool neOk = !s.notEqual ||
                    (!s.inclusive && s.step == 1 && uint64_t(*lb) <= *ub);
        bool noWrap = false;
        unsigned w = s.ivType.getWidth();
        if (w >= 2 && w <= 64) {
          uint64_t maxV = s.ivType.isUnsigned()
                              ? (w == 64 ? std::numeric_limits<uint64_t>::max()
                                         : (uint64_t(1) << w) - 1)
                              : (uint64_t(1) << (w - 1)) - 1;
          noWrap = *ub <= maxV && uint64_t(s.step) <= maxV - *ub;
        }
        if (boundOk && neOk && noWrap &&
            indexArg < call.getArgOperands().size()) {
          mlir::Value idx = call.getArgOperands()[indexArg];
          bool idxOk = atMostIV(idx, s);
          if (!idxOk) {
            if (auto cast = idx.getDefiningOp<cir::CastOp>();
                cast && cast.getKind() == cir::CastKind::integral) {
              auto dstTy = mlir::dyn_cast<cir::IntType>(idx.getType());
              auto srcTy =
                  mlir::dyn_cast<cir::IntType>(cast.getSrc().getType());
              if (dstTy && srcTy && dstTy.isUnsigned() &&
                  dstTy.getWidth() >= srcTy.getWidth() &&
                  atMostIV(cast.getSrc(), s))
                idxOk = true;
            }
          }
          if (idxOk)
            return true;
        }
      }
    }
  }
  if (s.inclusive || !s.container || !s.boundCall ||
      s.boundCall->member != lo::ContainerMember::Size)
    return false;
  // The same address may hold objects of several types, as an array and its
  // first element: the object has the bounding container's type too.
  if (call.getArgOperands()[objectArg].getType() !=
      s.boundCall->object.getType())
    return false;
  lo::Address object = la.decompose(call.getArgOperands()[objectArg]);
  if (!sameObject(object, *s.container))
    return false;
  lo::LoopEffects eff = la.effectsOf(s.loop);
  // An array's size is its extent; any other container keeps its header,
  // and so its size, while the loop runs.
  if (s.boundCall->family != lo::ContainerFamily::Array &&
      !la.containerHeaderInvariant(object, eff, s.loop))
    return false;
  // An element of another container stays where it is: that container keeps
  // its buffer.
  for (const lo::Address *outer = object.object.get();
       object.kind == lo::BaseKind::ContainerBuffer && outer;
       outer = outer->kind == lo::BaseKind::ContainerBuffer
                   ? outer->object.get()
                   : nullptr)
    if (!la.containerHeaderInvariant(*outer, eff, s.loop))
      return false;
  if (acc != Accessor::Index && acc != Accessor::SlicePos)
    return true;
  if (indexArg >= call.getArgOperands().size())
    return false;
  return atMostIV(call.getArgOperands()[indexArg], s);
}

/// `std::array<T, N>` or fixed-extent `std::span<T, N>` with `N > 0` (and
/// `N != std::dynamic_extent`) has a compile-time extent independent of
/// tracking or mutating calls: `front()`/`back()` and constant `k < N` are
/// always in bounds.
bool LibcxxRedundantChecksPass::provenByArrayExtent(cir::CallOp call,
                                                    Accessor acc,
                                                    unsigned indexArg) {
  if (acc == Accessor::OptionalDeref || acc == Accessor::ExpectedError ||
      acc == Accessor::VariantGet)
    return false;
  std::optional<uint64_t> extent = getFixedContainerExtent(
      call.getArgOperands()[0].getType(), getOperation());
  if (!extent || *extent == 0)
    return false;
  if (acc == Accessor::SlicePos) {
    cir::FuncOp callee = accessorCallee(call);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!md || !md->isConst() || indexArg >= call.getArgOperands().size())
      return false;
    std::optional<int64_t> k =
        constNonNegative(call.getArgOperands()[indexArg]);
    return k && uint64_t(*k) <= *extent;
  }
  if (acc != Accessor::Index)
    return true;
  if (indexArg >= call.getArgOperands().size())
    return false;
  std::optional<int64_t> k = constNonNegative(call.getArgOperands()[indexArg]);
  return k && uint64_t(*k) < *extent;
}

namespace {

bool isSingleStoreUnescapedSlot(cir::AllocaOp slot) {
  if (!slot)
    return false;
  unsigned stores = 0;
  for (mlir::Operation *u : slot.getResult().getUsers()) {
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || lo::isVolatileOrAtomic(st))
        return false;
      if (++stores > 1)
        return false;
    } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (ld.getAddr() != slot.getResult() || lo::isVolatileOrAtomic(ld))
        return false;
    } else if (!mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return false;
    }
  }
  return true;
}

bool isUnescapedScalarSlot(cir::AllocaOp slot) {
  if (!slot)
    return false;
  for (mlir::Operation *u : slot.getResult().getUsers()) {
    if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || lo::isVolatileOrAtomic(st))
        return false;
    } else if (auto ld = mlir::dyn_cast<cir::LoadOp>(u)) {
      if (ld.getAddr() != slot.getResult() || lo::isVolatileOrAtomic(ld))
        return false;
    } else if (!mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return false;
    }
  }
  return true;
}

/// True when `r` is a single-block region that exits the function or throws
/// without any `cir.yield`, `cir.goto`, `cir.break`, `cir.continue`, or
/// `cir.label`.
bool regionAlwaysExits(mlir::Region &r) {
  if (!r.hasOneBlock())
    return false;
  mlir::Block &b = r.front();
  if (!mlir::isa<cir::ReturnOp, cir::UnreachableOp, cir::ThrowOp>(
          b.getTerminator()))
    return false;
  bool ok = true;
  r.walk([&](mlir::Operation *op) {
    if ((mlir::isa<cir::YieldOp>(op) && op->getParentRegion() == &r) ||
        mlir::isa<cir::GotoOp, cir::BreakOp, cir::ContinueOp, cir::LabelOp>(
            op)) {
      ok = false;
      return mlir::WalkResult::interrupt();
    }
    return mlir::WalkResult::advance();
  });
  return ok;
}

std::optional<cir::CmpOpKind> negateCmpKind(cir::CmpOpKind k) {
  switch (k) {
  case cir::CmpOpKind::eq:
    return cir::CmpOpKind::ne;
  case cir::CmpOpKind::ne:
    return cir::CmpOpKind::eq;
  case cir::CmpOpKind::lt:
    return cir::CmpOpKind::ge;
  case cir::CmpOpKind::le:
    return cir::CmpOpKind::gt;
  case cir::CmpOpKind::gt:
    return cir::CmpOpKind::le;
  case cir::CmpOpKind::ge:
    return cir::CmpOpKind::lt;
  default:
    return std::nullopt;
  }
}

std::optional<cir::CmpOpKind> flipCmpKind(cir::CmpOpKind k) {
  switch (k) {
  case cir::CmpOpKind::lt:
    return cir::CmpOpKind::gt;
  case cir::CmpOpKind::le:
    return cir::CmpOpKind::ge;
  case cir::CmpOpKind::gt:
    return cir::CmpOpKind::lt;
  case cir::CmpOpKind::ge:
    return cir::CmpOpKind::le;
  case cir::CmpOpKind::eq:
  case cir::CmpOpKind::ne:
    return k;
  default:
    return std::nullopt;
  }
}

/// True when `call` is `std::optional<T>::operator bool() const` or
/// `has_value() const` (either directly on `std::optional<T>` or on libc++'s
/// `__optional_storage_base<T, ...>` via `cir.base_class_addr`). On success,
/// sets `optObj` to the `!cir.ptr<!rec_std::optional<T>>` operand.
bool isOptionalHasValueCall(cir::CallOp call, mlir::SymbolTable &symTable,
                            mlir::Value &optObj,
                            bool *isExpectedType = nullptr) {
  if (isExpectedType)
    *isExpectedType = false;
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 1 || call.getNumResults() != 1 ||
      !mlir::isa<cir::BoolType>(call.getResult().getType()))
    return false;
  auto calleeAttr = call.getCalleeAttr();
  if (!calleeAttr)
    return false;
  auto fn = symTable.lookup<cir::FuncOp>(calleeAttr.getValue());
  for (unsigned i = 0; fn && fn.getAliasee() && i < 4; ++i)
    fn = symTable.lookup<cir::FuncOp>(*fn.getAliasee());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      fn ? getFunctionDecl(fn) : nullptr);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0)
    return false;
  if (isInFollyNamespace(md->getParent()->getDeclContext()) &&
      !cir::stdlib::isVettedLibraryMember(md, md->getParent()))
    return false;
  if (isPrimaryStdOptional(md->getParent()) ||
      isPrimaryStdExpected(md->getParent()) ||
      isPrimaryNonstdExpected(md->getParent()) ||
      isPrimaryFollyOptional(md->getParent()) ||
      isPrimaryFollyExpected(md->getParent()) ||
      isPrimaryFollyTry(md->getParent()) ||
      isPrimaryThriftOptionalFieldRef(md->getParent()) ||
      isPrimaryThriftOptionalBoxedFieldRef(md->getParent()) ||
      isPrimaryThriftUnionFieldRef(md->getParent())) {
    bool isBoolConv = false;
    if (auto *conv = llvm::dyn_cast<clang::CXXConversionDecl>(md))
      isBoolConv = !isPrimaryFollyTry(md->getParent()) &&
                   conv->getConversionType()->isBooleanType();
    bool isHasVal =
        md->getIdentifier() && ((!isPrimaryFollyExpected(md->getParent()) &&
                                 !isPrimaryFollyTry(md->getParent()) &&
                                 md->getName() == "has_value") ||
                                ((isPrimaryFollyOptional(md->getParent()) ||
                                  isPrimaryFollyExpected(md->getParent()) ||
                                  isPrimaryFollyTry(md->getParent())) &&
                                 md->getName() == "hasValue"));
    if (!isBoolConv && !isHasVal)
      return false;
    if (isExpectedType)
      *isExpectedType = isPrimaryStdExpected(md->getParent());
    optObj = call.getArgOperands()[0];
    return true;
  }
  if (isLibcxxOptionalStorageBase(md->getParent()) && md->getIdentifier() &&
      md->getName() == "has_value") {
    auto bca = call.getArgOperands()[0].getDefiningOp<cir::BaseClassAddrOp>();
    if (!bca)
      return false;
    auto ptrTy =
        mlir::dyn_cast<cir::PointerType>(bca.getDerivedAddr().getType());
    auto rec = ptrTy ? mlir::dyn_cast<cir::RecordType>(ptrTy.getPointee())
                     : cir::RecordType();
    auto ast = rec ? rec.getAst() : cir::ASTRecordDeclInterface();
    if (!ast ||
        !isPrimaryStdOptional(
            llvm::dyn_cast_or_null<clang::CXXRecordDecl>(ast.getRawDecl())))
      return false;
    optObj = bca.getDerivedAddr();
    return true;
  }
  if (isPrimaryStdUniquePtr(md->getParent())) {
    if (auto *conv = llvm::dyn_cast<clang::CXXConversionDecl>(md);
        conv && conv->getConversionType()->isBooleanType()) {
      optObj = call.getArgOperands()[0];
      return true;
    }
    return false;
  }
  if (isGlibcxxSharedPtrBase(md->getParent())) {
    if (auto *conv = llvm::dyn_cast<clang::CXXConversionDecl>(md);
        conv && conv->getConversionType()->isBooleanType()) {
      optObj = stripSharedPtrBaseAddr(call.getArgOperands()[0]);
      return true;
    }
    return false;
  }
  return false;
}

/// True when `call` is `std::unique_ptr<T, D>::get() const` or
/// `std::__shared_ptr<T, _Lp>::get() const` returning a raw pointer.
bool isSmartPtrGetCall(cir::CallOp call, mlir::SymbolTable &symTable,
                       mlir::Value &ptrObj) {
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 1 || call.getNumResults() != 1 ||
      !mlir::isa<cir::PointerType>(call.getResult().getType()))
    return false;
  auto calleeAttr = call.getCalleeAttr();
  if (!calleeAttr)
    return false;
  auto fn = symTable.lookup<cir::FuncOp>(calleeAttr.getValue());
  for (unsigned i = 0; fn && fn.getAliasee() && i < 4; ++i)
    fn = symTable.lookup<cir::FuncOp>(*fn.getAliasee());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      fn ? getFunctionDecl(fn) : nullptr);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0 ||
      !md->getIdentifier() || md->getName() != "get")
    return false;
  if (isPrimaryStdUniquePtr(md->getParent())) {
    ptrObj = call.getArgOperands()[0];
    return true;
  }
  if (isGlibcxxSharedPtrBase(md->getParent())) {
    ptrObj = stripSharedPtrBaseAddr(call.getArgOperands()[0]);
    return true;
  }
  return false;
}

/// True when `call` is `std::operator==(p, nullptr)` or `operator!=(p,
/// nullptr)` (either operand order) for primary `std::unique_ptr` or
/// `std::shared_ptr`.
bool isSmartPtrNullCmpCall(cir::CallOp call, mlir::SymbolTable &symTable,
                           mlir::Value &ptrObj, bool &isNe) {
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 2 || call.getNumResults() != 1 ||
      !mlir::isa<cir::BoolType>(call.getResult().getType()))
    return false;
  auto calleeAttr = call.getCalleeAttr();
  if (!calleeAttr)
    return false;
  auto fn = symTable.lookup<cir::FuncOp>(calleeAttr.getValue());
  for (unsigned i = 0; fn && fn.getAliasee() && i < 4; ++i)
    fn = symTable.lookup<cir::FuncOp>(*fn.getAliasee());
  const clang::FunctionDecl *fd = fn ? getFunctionDecl(fn) : nullptr;
  if (!fd || !fd->isInStdNamespace() || fd->getNumParams() != 2)
    return false;
  auto op = fd->getOverloadedOperator();
  if (op != clang::OO_EqualEqual && op != clang::OO_ExclaimEqual)
    return false;
  auto isSmartPtrParam = [](clang::QualType t) {
    clang::QualType nr = t.getNonReferenceType().getCanonicalType();
    auto *rd = nr->getAsCXXRecordDecl();
    return isPrimaryStdUniquePtr(rd) || isPrimaryStdSharedPtr(rd) ||
           isGlibcxxSharedPtrBase(rd);
  };
  auto isNullPtrParam = [](clang::QualType t) {
    return t.getNonReferenceType().getCanonicalType()->isNullPtrType();
  };
  clang::QualType p0 = fd->getParamDecl(0)->getType();
  clang::QualType p1 = fd->getParamDecl(1)->getType();
  unsigned smartIdx = 2;
  if (isSmartPtrParam(p0) && isNullPtrParam(p1))
    smartIdx = 0;
  else if (isNullPtrParam(p0) && isSmartPtrParam(p1))
    smartIdx = 1;
  else
    return false;
  if (!mlir::isa<cir::PointerType>(call.getArgOperands()[smartIdx].getType()))
    return false;
  ptrObj = stripSharedPtrBaseAddr(call.getArgOperands()[smartIdx]);
  isNe = (op == clang::OO_ExclaimEqual);
  return true;
}

bool isFollyExpectedHasErrorCall(cir::CallOp call, mlir::SymbolTable &symTable,
                                 mlir::Value &expObj,
                                 bool *isTwoState = nullptr) {
  if (isTwoState)
    *isTwoState = false;
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 1)
    return false;
  auto callee = symTable.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0 ||
      !cir::stdlib::isVettedLibraryMember(md, md->getParent()) ||
      !md->getIdentifier())
    return false;
  bool isExpErr =
      md->getName() == "hasError" && (isPrimaryFollyExpected(md->getParent()) ||
                                      isPrimaryNonstdExpected(md->getParent()));
  bool isTryEx = md->getName() == "hasException" &&
                 !md->getTemplateSpecializationArgs() &&
                 isPrimaryFollyTry(md->getParent());
  if (!isExpErr && !isTryEx)
    return false;
  if (isTwoState)
    *isTwoState = isPrimaryNonstdExpected(md->getParent());
  expObj = call.getArgOperands()[0];
  return true;
}

/// True when `fn` is `folly::basic_fbstring::enforce<std::out_of_range>(bool,
/// ...)` whose body has a single `cir.if (!arg0)` throwing `std::out_of_range`
/// and no other checks or side effects.
bool isVerifiedFollyFBStringEnforce(cir::FuncOp fn,
                                    mlir::SymbolTable &symTable) {
  if (fn.getBody().empty() || fn.getBody().front().getNumArguments() < 1)
    return false;
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
  if (!md || !md->isStatic() || !md->getIdentifier() ||
      md->getName() != "enforce" || !isPrimaryFollyFBString(md->getParent()) ||
      md->getNumParams() < 1 ||
      !md->getParamDecl(0)->getType()->isBooleanType())
    return false;
  const clang::TemplateArgumentList *targs =
      md->getTemplateSpecializationArgs();
  if (!targs || targs->size() < 1 ||
      (*targs)[0].getKind() != clang::TemplateArgument::Type)
    return false;
  const clang::CXXRecordDecl *exRD =
      (*targs)[0].getAsType()->getAsCXXRecordDecl();
  if (!isStdRecordNamed(exRD, {"out_of_range"}))
    return false;
  bool hasBadOp = false;
  cir::IfOp checkIf;
  fn.getBody().walk([&](mlir::Operation *op) {
    if (isCheckOp(op)) {
      hasBadOp = true;
      return;
    }
    if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
      if (checkIf)
        hasBadOp = true;
      checkIf = ifOp;
    }
  });
  if (hasBadOp || !checkIf || checkIf->getNumResults() != 0 ||
      !checkIf.getElseRegion().empty() ||
      !checkIf.getThenRegion().hasOneBlock())
    return false;
  // Top-level ops outside `checkIf` must only copy parameters and evaluate
  // `!arg0`.
  for (mlir::Operation &op : fn.getBody().front()) {
    if (&op == checkIf.getOperation())
      continue;
    if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
                  cir::ExpectOp, cir::ReturnOp, cir::LifetimeStartOp,
                  cir::LifetimeEndOp>(op))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
        ld && !lo::isVolatileOrAtomic(ld))
      continue;
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
        st && !lo::isVolatileOrAtomic(st) &&
        st.getAddr().getDefiningOp<cir::AllocaOp>())
      continue;
    return false;
  }
  // Condition must be `!arg0` (stripping optional `cir.expect` / bool casts).
  mlir::Value cond = checkIf.getCondition();
  bool inverted = false;
  for (unsigned i = 0; i < 8; ++i) {
    if (auto u = cond.getDefiningOp<cir::UnaryOp>();
        u && u.getKind() == cir::UnaryOpKind::Not) {
      inverted = !inverted;
      cond = u.getInput();
      continue;
    }
    if (auto c = cond.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::int_to_bool) {
      mlir::Value inner = c.getSrc();
      if (auto ex = inner.getDefiningOp<cir::ExpectOp>())
        inner = ex.getVal();
      if (auto c2 = inner.getDefiningOp<cir::CastOp>();
          c2 && c2.getKind() == cir::CastKind::bool_to_int) {
        cond = c2.getSrc();
        continue;
      }
    }
    break;
  }
  if (!inverted || !isFuncParamValue(cond, fn, 0))
    return false;
  // `then` block must ONLY prepare arguments and call
  // `throw_exception<out_of_range>`.
  unsigned throws = 0;
  for (mlir::Operation &op : checkIf.getThenRegion().front()) {
    if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp,
                  cir::UnreachableOp, cir::YieldOp, cir::LifetimeStartOp,
                  cir::LifetimeEndOp>(op))
      continue;
    if (mlir::isa<cir::GetGlobalOp>(op) && mlir::isMemoryEffectFree(&op))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
        ld && !lo::isVolatileOrAtomic(ld))
      continue;
    if (auto c = mlir::dyn_cast<cir::CallOp>(op);
        c && isStdOutOfRangeThrowCall(c, symTable)) {
      ++throws;
      continue;
    }
    return false;
  }
  return throws == 1;
}

bool isStdVariantIndexCall(cir::CallOp call, mlir::SymbolTable &symTable,
                           mlir::Value &varObj) {
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 1)
    return false;
  auto callee = symTable.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      callee ? getFunctionDecl(callee) : nullptr);
  if (!md || md->isStatic() || !md->isConst() || md->getNumParams() != 0 ||
      !md->getIdentifier() || md->getName() != "index" ||
      !isPrimaryStdVariant(md->getParent()))
    return false;
  varObj = stripIdentityStdRefCasts(call.getArgOperands()[0], symTable);
  return true;
}

bool isStdVariantHoldsAlternativeCall(cir::CallOp call,
                                      mlir::SymbolTable &symTable,
                                      mlir::Value &varObj, uint64_t &idx) {
  if (call.isIndirect() || call.getException() || !call.getCleanup().empty() ||
      call.getArgOperands().size() != 1)
    return false;
  auto callee = symTable.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
  const clang::FunctionDecl *fd = callee ? getFunctionDecl(callee) : nullptr;
  if (!fd || !isInStdOrCudaStdNamespace(fd) || !fd->getIdentifier())
    return false;
  llvm::StringRef name = fd->getName();
  if (name != "holds_alternative" && name != "__holds_alternative")
    return false;
  std::optional<uint64_t> target = stdVariantTargetIndex(fd);
  if (!target)
    return false;
  varObj = stripIdentityStdRefCasts(call.getArgOperands()[0], symTable);
  idx = *target;
  return true;
}

/// True when `caseOp` unconditionally leaves the enclosing `cir.switch` or
/// function (never falling through via `cir.yield` to the next `cir.case`).
bool caseNeverFallsThrough(cir::CaseOp caseOp) {
  mlir::Region &r = caseOp.getCaseRegion();
  if (!r.hasOneBlock())
    return false;
  mlir::Operation *term = r.front().getTerminator();
  if (!mlir::isa<cir::BreakOp, cir::ReturnOp, cir::UnreachableOp, cir::ThrowOp>(
          term))
    return false;
  bool ok = true;
  r.walk([&](mlir::Operation *op) {
    if ((mlir::isa<cir::YieldOp>(op) && op->getParentRegion() == &r) ||
        mlir::isa<cir::GotoOp, cir::LabelOp>(op)) {
      ok = false;
      return mlir::WalkResult::interrupt();
    }
    return mlir::WalkResult::advance();
  });
  return ok;
}

/// Locates and verifies the single removable `cir.if` inside `std::get<I>` /
/// `std::__generic_get<I>` that checks `arg0`'s active index against
/// `targetIdx` and throws `std::bad_variant_access`.
cir::IfOp findRemovableVariantThrowIf(cir::FuncOp fn, uint64_t targetIdx,
                                      mlir::SymbolTable &symTable) {
  if (fn.getBody().empty() || fn.getBody().front().getNumArguments() != 1)
    return {};
  bool hasOtherCheck = false;
  cir::CallOp throwCall;
  unsigned throwCount = 0;
  fn.getBody().walk([&](mlir::Operation *op) {
    if (isCheckOp(op)) {
      hasOtherCheck = true;
      return;
    }
    if (auto c = mlir::dyn_cast<cir::CallOp>(op);
        c && isStdBadVariantThrowCall(c, symTable)) {
      throwCall = c;
      ++throwCount;
    }
  });
  if (hasOtherCheck || throwCount != 1 || !throwCall)
    return {};
  auto ifOp = throwCall->getParentOfType<cir::IfOp>();
  if (!ifOp || ifOp->getNumResults() != 0 || !ifOp.getElseRegion().empty() ||
      !ifOp.getThenRegion().hasOneBlock())
    return {};
  mlir::Operation *ifParent = ifOp->getParentOp();
  if (ifParent != fn.getOperation() && !mlir::isa<cir::ScopeOp>(ifParent))
    return {};

  bool thenOk = true;
  for (mlir::Operation &op : ifOp.getThenRegion().front()) {
    if (&op == throwCall.getOperation())
      continue;
    if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::ExpectOp,
                  cir::UnreachableOp, cir::YieldOp, cir::LifetimeStartOp,
                  cir::LifetimeEndOp>(op))
      continue;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op)) {
      if (!lo::isVolatileOrAtomic(ld))
        continue;
    } else if (auto c = mlir::dyn_cast<cir::CallOp>(op)) {
      if (!c.isIndirect() && !c.getException() && c.getCleanup().empty() &&
          c.getArgOperands().size() == 1 &&
          isFuncParamValue(
              stripIdentityStdRefCasts(c.getArgOperands()[0], symTable), fn,
              0)) {
        auto callee =
            symTable.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            callee ? getFunctionDecl(callee) : nullptr);
        if (cmd && !cmd->isStatic() && cmd->isConst() &&
            cmd->getNumParams() == 0 && cmd->getIdentifier() &&
            cmd->getName() == "valueless_by_exception" &&
            isPrimaryStdVariant(cmd->getParent()))
          continue;
      }
    }
    thenOk = false;
    break;
  }
  if (!thenOk)
    return {};

  mlir::Value cond = ifOp.getCondition();
  bool throwWhenTrue = true;
  for (unsigned i = 0; i < 8; ++i) {
    if (auto u = cond.getDefiningOp<cir::UnaryOp>();
        u && u.getKind() == cir::UnaryOpKind::Not) {
      throwWhenTrue = !throwWhenTrue;
      cond = u.getInput();
      continue;
    }
    if (auto c = cond.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::int_to_bool) {
      mlir::Value inner = c.getSrc();
      if (auto ex = inner.getDefiningOp<cir::ExpectOp>())
        inner = ex.getVal();
      if (auto c2 = inner.getDefiningOp<cir::CastOp>();
          c2 && c2.getKind() == cir::CastKind::bool_to_int) {
        cond = c2.getSrc();
        continue;
      }
    }
    break;
  }

  if (!throwWhenTrue) {
    if (auto c = cond.getDefiningOp<cir::CallOp>()) {
      mlir::Value obj;
      uint64_t idx = 0;
      if (isStdVariantHoldsAlternativeCall(c, symTable, obj, idx) &&
          idx == targetIdx && isFuncParamValue(obj, fn, 0))
        return ifOp;
    }
  }
  auto cmp = cond.getDefiningOp<cir::CmpOp>();
  if (!cmp)
    return {};
  cir::CmpOpKind wantKind =
      throwWhenTrue ? cir::CmpOpKind::ne : cir::CmpOpKind::eq;
  if (cmp.getKind() != wantKind)
    return {};
  auto matchesIdxAndConst = [&](mlir::Value idxSide, mlir::Value constSide) {
    auto c = idxSide.getDefiningOp<cir::CallOp>();
    mlir::Value obj;
    if (!c || !isStdVariantIndexCall(c, symTable, obj) ||
        !isFuncParamValue(obj, fn, 0))
      return false;
    std::optional<int64_t> k = constNonNegative(constSide);
    return k && uint64_t(*k) == targetIdx;
  };
  if (matchesIdxAndConst(cmp.getLhs(), cmp.getRhs()) ||
      matchesIdxAndConst(cmp.getRhs(), cmp.getLhs()))
    return ifOp;
  return {};
}

struct BranchGuardFact {
  cir::CallOp guardCall;
  std::optional<lo::ContainerCall> cc;
  mlir::Value
      optionalObj;      // non-null when `has_value()`/`hasValue()`/`hasError()`
  mlir::Value guardIdx; // non-null when `guardIdx < c.size()` (unsigned)
  uint64_t minSize = 0; // guaranteed lower bound on c.size()
  bool expectedIsError = false; // true ONLY for `folly::Expected::hasError()`
  mlir::Value variantObj; // non-null for `holds_alternative<T>`/`index() == I`
  uint64_t variantIndex = 0;
  // Non-zero when unsigned `guardIdx < constUpperBound` holds (proves fixed-
  // extent containers such as `std::array<T, N>`, `std::span<T, N>`, and
  // `std::bitset<N>` when `constUpperBound <= N`).
  uint64_t constUpperBound = 0;
  // True when `guardIdx <= c.size()` (inclusive) rather than `< c.size()`;
  // proves `Accessor::SlicePos` (`substr`/`subpiece`) ONLY, never `Index`.
  bool indexInclusive = false;
};

std::optional<bool> yieldedPureConstBool(mlir::Region &r) {
  if (!r.hasOneBlock())
    return std::nullopt;
  mlir::Block &b = r.front();
  auto y = mlir::dyn_cast<cir::YieldOp>(b.getTerminator());
  if (!y || y.getNumOperands() != 1)
    return std::nullopt;
  for (mlir::Operation &op : b.without_terminator())
    if (!mlir::isa<cir::ConstantOp>(op))
      return std::nullopt;
  auto c = y.getOperand(0).getDefiningOp<cir::ConstantOp>();
  auto attr = c ? mlir::dyn_cast<cir::BoolAttr>(c.getValue()) : cir::BoolAttr();
  if (!attr)
    return std::nullopt;
  return attr.getValue();
}

mlir::Value yieldedSingleValue(mlir::Region &r) {
  if (!r.hasOneBlock())
    return {};
  auto y = mlir::dyn_cast<cir::YieldOp>(r.front().getTerminator());
  if (!y || y.getNumOperands() != 1)
    return {};
  return y.getOperand(0);
}

void extractGuardFacts(mlir::Value cond, bool truth,
                       mlir::SymbolTable &symTable,
                       llvm::SmallVectorImpl<BranchGuardFact> &out,
                       unsigned depth = 0) {
  if (depth >= 8)
    return;
  for (unsigned i = 0; i < 8; ++i) {
    if (auto u = cond.getDefiningOp<cir::UnaryOp>();
        u && u.getKind() == cir::UnaryOpKind::Not) {
      truth = !truth;
      cond = u.getInput();
      continue;
    }
    if (auto c = cond.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::int_to_bool) {
      mlir::Value inner = c.getSrc();
      if (auto ex = inner.getDefiningOp<cir::ExpectOp>())
        inner = ex.getVal();
      if (auto c2 = inner.getDefiningOp<cir::CastOp>();
          c2 && c2.getKind() == cir::CastKind::bool_to_int) {
        cond = c2.getSrc();
        continue;
      }
    }
    break;
  }

  // Short-circuit logical conjunction (`a && b` -> `cir.ternary(a, b, false)`)
  // when `truth == true`, or disjunction (`a || b` -> `cir.ternary(a, true,
  // b)`) when `truth == false` (De Morgan: `!(a || b)` implies `!a` and `!b`).
  if (auto tern = cond.getDefiningOp<cir::TernaryOp>()) {
    if (truth && yieldedPureConstBool(tern.getFalseRegion()) == false) {
      extractGuardFacts(tern.getCond(), /*truth=*/true, symTable, out,
                        depth + 1);
      if (mlir::Value rhs = yieldedSingleValue(tern.getTrueRegion()))
        extractGuardFacts(rhs, /*truth=*/true, symTable, out, depth + 1);
    } else if (!truth && yieldedPureConstBool(tern.getTrueRegion()) == true) {
      extractGuardFacts(tern.getCond(), /*truth=*/false, symTable, out,
                        depth + 1);
      if (mlir::Value rhs = yieldedSingleValue(tern.getFalseRegion()))
        extractGuardFacts(rhs, /*truth=*/false, symTable, out, depth + 1);
    }
    return;
  }

  // Case 1: `!c.empty()` (truth == false on `c.empty()`), `bool(o)` /
  // `o.has_value()` (truth == true), or `p != nullptr` / `!(p == nullptr)` on
  // `std::unique_ptr` / `std::shared_ptr`.
  if (auto call = cond.getDefiningOp<cir::CallOp>()) {
    if (!call.getException() && call.getCleanup().empty()) {
      mlir::Value optObj;
      bool isNe = false;
      if (isSmartPtrNullCmpCall(call, symTable, optObj, isNe)) {
        if (isNe == truth)
          out.push_back(
              BranchGuardFact{call, std::nullopt, optObj, {}, 0, false});
        return;
      }
      if (!truth) {
        if (std::optional<lo::ContainerCall> cc =
                classifyGuardContainerCall(call, symTable);
            cc && cc->member == lo::ContainerMember::Empty)
          out.push_back(BranchGuardFact{call, *cc, {}, {}, 1});
        else {
          bool isExpected = false;
          bool isTwoState = false;
          if (isOptionalHasValueCall(call, symTable, optObj, &isExpected) &&
              isExpected)
            out.push_back(
                BranchGuardFact{call, std::nullopt, optObj, {}, 0, true});
          else if (isFollyExpectedHasErrorCall(call, symTable, optObj,
                                               &isTwoState) &&
                   isTwoState)
            // `nonstd::expected_lite::expected` is strictly 2-state (value or
            // error; `hasError() == !has_value()`), unlike `folly::Expected`
            // which also has an empty state.
            out.push_back(
                BranchGuardFact{call, std::nullopt, optObj, {}, 0, false});
        }
      } else {
        uint64_t varIdx = 0;
        if (isOptionalHasValueCall(call, symTable, optObj))
          out.push_back(
              BranchGuardFact{call, std::nullopt, optObj, {}, 0, false});
        else if (isFollyExpectedHasErrorCall(call, symTable, optObj))
          out.push_back(
              BranchGuardFact{call, std::nullopt, optObj, {}, 0, true});
        else if (isStdVariantHoldsAlternativeCall(call, symTable, optObj,
                                                  varIdx))
          out.push_back(BranchGuardFact{
              call, std::nullopt, {}, {}, 0, false, optObj, varIdx});
      }
    }
    return;
  }

  // Case 1b: `if (p.get())` (`cir.cast ptr_to_bool`) on smart pointer `get()`.
  if (auto cast = cond.getDefiningOp<cir::CastOp>();
      truth && cast && cast.getKind() == cir::CastKind::ptr_to_bool) {
    if (auto call = cast.getSrc().getDefiningOp<cir::CallOp>()) {
      mlir::Value ptrObj;
      if (isSmartPtrGetCall(call, symTable, ptrObj))
        out.push_back(
            BranchGuardFact{call, std::nullopt, ptrObj, {}, 0, false});
    }
    return;
  }

  // Case 2: comparison involving `p.get() != nullptr`, `c.size()`, or
  // `v.index()`.
  auto cmp = cond.getDefiningOp<cir::CmpOp>();
  if (!cmp)
    return;
  if (mlir::isa<cir::PointerType>(cmp.getLhs().getType()) &&
      mlir::isa<cir::PointerType>(cmp.getRhs().getType())) {
    cir::CmpOpKind pkind = cmp.getKind();
    if (!truth) {
      auto neg = negateCmpKind(pkind);
      if (!neg)
        return;
      pkind = *neg;
    }
    if (pkind == cir::CmpOpKind::ne) {
      auto isNullPtrConst = [](mlir::Value v) {
        auto c = v.getDefiningOp<cir::ConstantOp>();
        return c && mlir::isa<cir::ConstPtrAttr>(c.getValue()) &&
               mlir::cast<cir::ConstPtrAttr>(c.getValue()).isNullValue();
      };
      mlir::Value ptrObj;
      if (auto c = cmp.getLhs().getDefiningOp<cir::CallOp>();
          c && isNullPtrConst(cmp.getRhs()) &&
          isSmartPtrGetCall(c, symTable, ptrObj)) {
        out.push_back(BranchGuardFact{c, std::nullopt, ptrObj, {}, 0, false});
      } else if (auto c = cmp.getRhs().getDefiningOp<cir::CallOp>();
                 c && isNullPtrConst(cmp.getLhs()) &&
                 isSmartPtrGetCall(c, symTable, ptrObj)) {
        out.push_back(BranchGuardFact{c, std::nullopt, ptrObj, {}, 0, false});
      }
    }
    return;
  }
  auto intTy = mlir::dyn_cast<cir::IntType>(cmp.getLhs().getType());
  if (!intTy || !intTy.isUnsigned())
    return;
  cir::CmpOpKind kind = cmp.getKind();
  if (!truth) {
    auto neg = negateCmpKind(kind);
    if (!neg)
      return;
    kind = *neg;
  }
  auto sizeCallOf = [&](mlir::Value v)
      -> std::optional<std::pair<cir::CallOp, lo::ContainerCall>> {
    auto call = v.getDefiningOp<cir::CallOp>();
    if (!call || call.getException() || !call.getCleanup().empty())
      return std::nullopt;
    std::optional<lo::ContainerCall> cc =
        classifyGuardContainerCall(call, symTable);
    if (!cc || cc->member != lo::ContainerMember::Size)
      return std::nullopt;
    return std::pair{call, *cc};
  };

  auto constU64 = [](mlir::Value v) -> std::optional<uint64_t> {
    auto c = v.getDefiningOp<cir::ConstantOp>();
    auto attr = c ? mlir::dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
    auto ty = c ? mlir::dyn_cast<cir::IntType>(c.getType()) : cir::IntType();
    if (!attr || !ty || !ty.isUnsigned() || ty.getWidth() > 64)
      return std::nullopt;
    return attr.getValue().getZExtValue();
  };

  mlir::Value other;
  std::optional<std::pair<cir::CallOp, lo::ContainerCall>> sz;
  if (auto r = sizeCallOf(cmp.getRhs())) {
    sz = r;
    other = cmp.getLhs();
  } else if (auto l = sizeCallOf(cmp.getLhs())) {
    sz = l;
    other = cmp.getRhs();
    auto flipped = flipCmpKind(kind);
    if (!flipped)
      return;
    kind = *flipped;
  } else {
    // Check exact equality `v.index() == K` (never `!=` / `<`, which still
    // permit `variant_npos` / other alternatives).
    if (kind == cir::CmpOpKind::eq) {
      auto checkVarIndex = [&](mlir::Value idxSide, mlir::Value constSide) {
        auto c = idxSide.getDefiningOp<cir::CallOp>();
        mlir::Value varObj;
        if (!c || !isStdVariantIndexCall(c, symTable, varObj))
          return false;
        std::optional<uint64_t> k = constU64(constSide);
        if (!k)
          return false;
        out.push_back(
            BranchGuardFact{c, std::nullopt, {}, {}, 0, false, varObj, *k});
        return true;
      };
      if (!checkVarIndex(cmp.getLhs(), cmp.getRhs()))
        checkVarIndex(cmp.getRhs(), cmp.getLhs());
    }
    // Check unsigned constant upper bound `idx < K` / `K > idx` / `idx <= K` /
    // `K >= idx` / `idx == K` (used for fixed-extent `array`/`span`/`bitset`).
    auto recordConstBound = [&](mlir::Value idxVal, uint64_t k,
                                cir::CmpOpKind knd) {
      if (knd == cir::CmpOpKind::lt && k > 0) {
        out.push_back(
            BranchGuardFact{{}, std::nullopt, {}, idxVal, 0, false, {}, 0, k});
      } else if ((knd == cir::CmpOpKind::le || knd == cir::CmpOpKind::eq) &&
                 k < std::numeric_limits<uint64_t>::max()) {
        out.push_back(BranchGuardFact{
            {}, std::nullopt, {}, idxVal, 0, false, {}, 0, k + 1});
      }
    };
    if (std::optional<uint64_t> rk = constU64(cmp.getRhs())) {
      recordConstBound(cmp.getLhs(), *rk, kind);
    } else if (std::optional<uint64_t> lk = constU64(cmp.getLhs())) {
      if (auto flipped = flipCmpKind(kind))
        recordConstBound(cmp.getRhs(), *lk, *flipped);
    }
    return;
  }

  // Now `other <kind> c.size()` holds in unsigned arithmetic.

  if (kind == cir::CmpOpKind::lt) {
    uint64_t lo = 1;
    if (std::optional<uint64_t> k = constU64(other)) {
      if (*k == std::numeric_limits<uint64_t>::max())
        return;
      lo = *k + 1;
    }
    out.push_back(BranchGuardFact{sz->first, sz->second, {}, other, lo});
    return;
  }
  if (kind == cir::CmpOpKind::le || kind == cir::CmpOpKind::eq) {
    uint64_t lo = 0;
    if (std::optional<uint64_t> k = constU64(other); k && *k >= 1)
      lo = *k;
    BranchGuardFact f{sz->first, sz->second, {}, other, lo};
    f.indexInclusive = true;
    out.push_back(std::move(f));
    return;
  }
  if (kind == cir::CmpOpKind::ne) {
    if (std::optional<uint64_t> k = constU64(other); k && *k == 0)
      out.push_back(BranchGuardFact{sz->first, sz->second, {}, {}, 1});
    return;
  }
}

/// True when `guardIdx` and `callIdx` read the same unsigned index value,
/// either as the same SSA value or via non-volatile loads from the same
/// unescaped local `alloca` slot (with identical optional integral cast).
/// Populates `idxSlot` and `guardLoadOp` when matched through a local slot.
bool sameIndexValue(mlir::Value guardIdx, mlir::Value callIdx,
                    mlir::Value &idxSlot, mlir::Operation *&guardLoadOp) {
  if (guardIdx.getType() != callIdx.getType())
    return false;
  if (guardIdx == callIdx)
    return true;
  auto stripCast = [](mlir::Value v,
                      std::optional<cir::CastKind> &ck) -> mlir::Value {
    if (auto c = v.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::integral) {
      ck = c.getKind();
      return c.getSrc();
    }
    return v;
  };
  std::optional<cir::CastKind> ck1, ck2;
  mlir::Value v1 = stripCast(guardIdx, ck1);
  mlir::Value v2 = stripCast(callIdx, ck2);
  if (ck1 != ck2 || v1.getType() != v2.getType())
    return false;
  if (v1 == v2)
    return true;
  auto l1 = v1.getDefiningOp<cir::LoadOp>();
  auto l2 = v2.getDefiningOp<cir::LoadOp>();
  if (!l1 || !l2 || lo::isVolatileOrAtomic(l1) || lo::isVolatileOrAtomic(l2) ||
      l1.getAddr() != l2.getAddr())
    return false;
  auto slot = l1.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!isUnescapedScalarSlot(slot))
    return false;
  idxSlot = slot.getResult();
  guardLoadOp = l1.getOperation();
  return true;
}

} // namespace

/// An enclosing `cir.if` or preceding early-return `cir.if` proves `call`'s
/// check (`!c.empty()`, `c.size() > 0`, `c.size() >= K`, `i < c.size()`) with
/// only straight-line read-only operations between the guard and `call`.
bool LibcxxRedundantChecksPass::provenByBranchGuard(
    cir::CallOp call, Accessor acc, uint64_t variantIdx, lo::LoopAnalysis &la,
    unsigned indexArg, unsigned objectArg) {
  if (cir::stdlib::ContainerStateAnalysis::isInExceptionRegion(call) ||
      objectArg >= call.getArgOperands().size())
    return false;
  mlir::Value callObjVal =
      stripIdentityStdRefCasts(call.getArgOperands()[objectArg], *symbolTable);
  if (acc == Accessor::OptionalDeref)
    callObjVal = stripSharedPtrBaseAddr(callObjVal);
  lo::Address callObj = la.decompose(callObjVal);
  if (callObj.kind == lo::BaseKind::Unknown)
    return false;
  cir::AllocaOp objAlloca = callObjVal.getDefiningOp<cir::AllocaOp>();

  auto isQuietOp = [&](mlir::Operation *op, mlir::Value idxSlot) -> bool {
    // A `cir.get_global` with memory effects stands for the initializer call
    // that LoweringPrepare puts in front of it.
    if (mlir::isa<cir::GetGlobalOp>(op))
      return mlir::isMemoryEffectFree(op);
    if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
                  cir::BinOp, cir::CmpOp, cir::SelectOp, cir::ExpectOp,
                  cir::GetMemberOp, cir::BaseClassAddrOp, cir::PtrStrideOp,
                  cir::ScopeOp, cir::TernaryOp, cir::YieldOp,
                  cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
      return true;
    if (auto ld = mlir::dyn_cast<cir::LoadOp>(op))
      return !lo::isVolatileOrAtomic(ld);
    if (auto st = mlir::dyn_cast<cir::StoreOp>(op)) {
      if (lo::isVolatileOrAtomic(st))
        return false;
      auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
      return slot && slot.getResult() != idxSlot &&
             (!objAlloca || slot != objAlloca) &&
             (isSingleStoreUnescapedSlot(slot) ||
              (mlir::isa<cir::BoolType, cir::IntType, cir::SingleType,
                         cir::DoubleType>(slot.getAllocaType()) &&
               isUnescapedScalarSlot(slot)));
    }
    if (auto c = mlir::dyn_cast<cir::CallOp>(op)) {
      if (c.isIndirect() || c.getException() || !c.getCleanup().empty())
        return false;
      if (cir::FuncOp accFn = accessorCallee(c)) {
        // Non-const `folly::basic_fbstring::at()` delegates to `operator[]`,
        // whose COW unshare calls replaceable `::operator new` (may mutate),
        // and non-const `std::bitset` methods mutate bit storage.
        auto *amd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            getFunctionDecl(accFn));
        // `std::basic_string::substr()` allocates via replaceable
        // `::operator new`, which can mutate the source string or globals;
        // `basic_string::copy()` and `basic_string_view::copy()` write
        // arbitrary bytes through `char *dest`, which may alias a trivially
        // copyable guarded object (e.g. `std::optional<int>` / `string_view`).
        if (amd && amd->getIdentifier() &&
            ((amd->getName() == "substr" &&
              (isStdRecordNamed(amd->getParent(), {"basic_string"}) ||
               isPrimaryFollyFBString(amd->getParent()))) ||
             (amd->getName() == "copy" &&
              (isStdRecordNamed(amd->getParent(), {"basic_string"}) ||
               isStdOrCudaStdRecordNamed(amd->getParent(),
                                         {"basic_string_view"}) ||
               isPrimaryFollyFBString(amd->getParent()))) ||
             (amd->getName() == "compare" &&
              isPrimaryFollyFBString(amd->getParent()))))
          return false;
        bool isMutPop =
            amd && !amd->isConst() && amd->getIdentifier() &&
            (amd->getName() == "pop_back" || amd->getName() == "pop_front" ||
             amd->getName() == "pop");
        if (!amd || amd->isConst() ||
            (!isMutPop &&
             accessors.lookup(accFn).accessor != Accessor::SlicePos &&
             !isPrimaryFollyFBString(amd->getParent()) &&
             !stdBitsetExtent(amd->getParent())))
          return true;
        return false;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
      if (callee && isIdentityStdRefCastDecl(getFunctionDecl(callee)))
        return true;
      if (callee && c.getArgOperands().size() == 1) {
        cir::FuncOp resolved = callee;
        for (unsigned k = 0; resolved && resolved.getAliasee() && k < 4; ++k)
          resolved = symbolTable->lookup<cir::FuncOp>(*resolved.getAliasee());
        const clang::FunctionDecl *rfd =
            resolved ? getFunctionDecl(resolved) : getFunctionDecl(callee);
        if (auto *allocCtor =
                llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(rfd);
            allocCtor && allocCtor->getNumParams() == 0 &&
            isStdRecordNamed(allocCtor->getParent(), {"allocator"})) {
          auto slot = c.getArgOperands()[0].getDefiningOp<cir::AllocaOp>();
          if (slot && (!objAlloca || slot != objAlloca) &&
              (!idxSlot || slot.getResult() != idxSlot))
            return true;
        }
      }
      mlir::Value dummyObj;
      uint64_t dummyIdx = 0;
      bool dummyNe = false;
      if (isOptionalHasValueCall(c, *symbolTable, dummyObj) ||
          isSmartPtrGetCall(c, *symbolTable, dummyObj) ||
          isSmartPtrNullCmpCall(c, *symbolTable, dummyObj, dummyNe) ||
          isFollyExpectedHasErrorCall(c, *symbolTable, dummyObj) ||
          isStdVariantIndexCall(c, *symbolTable, dummyObj) ||
          isStdVariantHoldsAlternativeCall(c, *symbolTable, dummyObj, dummyIdx))
        return true;
      if (std::optional<lo::ContainerCall> cc =
              classifyGuardContainerCall(c, *symbolTable))
        return cc->member == lo::ContainerMember::Size ||
               cc->member == lo::ContainerMember::Empty ||
               cc->member == lo::ContainerMember::Data ||
               cc->member == lo::ContainerMember::Begin ||
               cc->member == lo::ContainerMember::End;
      return false;
    }
    return false;
  };

  auto walkSubtreeQuiet = [&](mlir::Operation *root, mlir::Value idxSlot) {
    bool ok = true;
    std::function<void(mlir::Operation *)> visit = [&](mlir::Operation *op) {
      if (!ok)
        return;
      if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op)) {
        // An intermediate early-exit `if` whose `then` unconditionally exits
        // and whose `else` is empty did not execute `then` on the path to
        // `call`; only its condition ran (already evaluated prior to `ifOp`).
        if (ifOp.getElseRegion().empty() &&
            regionAlwaysExits(ifOp.getThenRegion()))
          return;
        ok = false;
        return;
      }
      if (!isQuietOp(op, idxSlot)) {
        ok = false;
        return;
      }
      for (mlir::Region &r : op->getRegions()) {
        if (r.empty())
          continue;
        if (!r.hasOneBlock()) {
          ok = false;
          return;
        }
        for (mlir::Operation &inner : r.front())
          visit(&inner);
      }
    };
    visit(root);
    return ok;
  };

  // True when every operation strictly between `from` and `to` in straight-line
  // control flow (entering only single-block `cir.scope` / `cir.if` /
  // `cir.ternary` branches along `to`'s ancestor chain) is quiet.
  auto quietBetween = [&](mlir::Operation *from, mlir::Operation *to,
                          mlir::Value idxSlot) -> bool {
    if (from == to)
      return true;
    mlir::Block *fromBlock = from->getBlock();
    // Climb from `to` until reaching an op in `fromBlock`, recording the path.
    llvm::SmallVector<mlir::Operation *, 8> path;
    mlir::Operation *cur = to;
    while (cur && cur->getBlock() != fromBlock) {
      mlir::Operation *parent = cur->getParentOp();
      if (!parent ||
          !mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(parent))
        return false;
      if (!cur->getParentRegion()->hasOneBlock())
        return false;
      path.push_back(cur);
      cur = parent;
    }
    if (!cur || !from->isBeforeInBlock(cur))
      return false;
    // Check ops in `fromBlock` strictly between `from` and `cur`.
    for (mlir::Operation *op = from->getNextNode(); op && op != cur;
         op = op->getNextNode())
      if (!walkSubtreeQuiet(op, idxSlot))
        return false;
    // Check prefix ops inside each nested scope/if/ternary branch down to `to`.
    for (mlir::Operation *step : llvm::reverse(path)) {
      for (mlir::Operation &op : *step->getBlock()) {
        if (&op == step)
          break;
        if (!walkSubtreeQuiet(&op, idxSlot))
          return false;
      }
    }
    return true;
  };

  // Like `quietBetween`, but also permits `from` to sit inside a single-block
  // `cir.ternary` / `cir.scope` sub-region evaluated as part of `to`'s
  // condition, verifying every trailing op inside that sub-region is quiet.
  auto quietFromGuardToOp = [&](mlir::Operation *from, mlir::Operation *to,
                                mlir::Value idxSlot) -> bool {
    mlir::Operation *cur = from;
    while (cur && cur->getBlock() != to->getBlock()) {
      mlir::Operation *parent = cur->getParentOp();
      if (!parent || parent->isProperAncestor(to))
        break;
      if (!mlir::isa<cir::TernaryOp, cir::ScopeOp>(parent) ||
          !cur->getParentRegion()->hasOneBlock())
        return false;
      for (mlir::Operation *op = cur->getNextNode(); op; op = op->getNextNode())
        if (!walkSubtreeQuiet(op, idxSlot))
          return false;
      cur = parent;
    }
    return cur && quietBetween(cur, to, idxSlot);
  };

  std::optional<uint64_t> fixedExtent =
      getFixedContainerExtent(callObjVal.getType(), getOperation());
  auto checkGuard = [&](mlir::Operation *guardOp, mlir::Value cond,
                        mlir::Region *branchRegion, bool branchTruth,
                        mlir::Operation *pathStart) -> bool {
    llvm::SmallVector<BranchGuardFact, 4> facts;
    extractGuardFacts(cond, branchTruth, *symbolTable, facts);
    for (BranchGuardFact &fact : facts) {
      mlir::Value idxSlot;
      mlir::Operation *guardLoadOp = nullptr;
      bool covers = false;
      if (fact.constUpperBound > 0) {
        if (acc != Accessor::Index || !fixedExtent ||
            fact.constUpperBound > *fixedExtent || !fact.guardIdx ||
            indexArg >= call.getArgOperands().size() ||
            !sameIndexValue(fact.guardIdx, call.getArgOperands()[indexArg],
                            idxSlot, guardLoadOp))
          continue;
        covers = true;
      } else {
        mlir::Value guardObjVal;
        if (acc == Accessor::OptionalDeref) {
          if (!fact.optionalObj || fact.expectedIsError)
            continue;
          guardObjVal = fact.optionalObj;
        } else if (acc == Accessor::ExpectedError) {
          if (!fact.optionalObj || !fact.expectedIsError)
            continue;
          guardObjVal = fact.optionalObj;
        } else if (acc == Accessor::VariantGet) {
          if (!fact.variantObj || fact.variantIndex != variantIdx)
            continue;
          guardObjVal = fact.variantObj;
        } else {
          if (!fact.cc)
            continue;
          guardObjVal = fact.cc->object;
        }
        if (callObjVal.getType() != guardObjVal.getType())
          continue;
        lo::Address guardObj = la.decompose(guardObjVal);
        if (!sameObject(callObj, guardObj))
          continue;

        if (acc == Accessor::OptionalDeref || acc == Accessor::ExpectedError ||
            acc == Accessor::VariantGet) {
          covers = true;
        } else if (acc == Accessor::SlicePos) {
          cir::FuncOp calleeFn = accessorCallee(call);
          if (std::optional<uint64_t> staticReq = stdSpanStaticSliceMinSize(
                  calleeFn ? getFunctionDecl(calleeFn) : nullptr)) {
            if (*staticReq <= fact.minSize)
              covers = true;
          } else {
            if (indexArg >= call.getArgOperands().size())
              continue;
            if (std::optional<int64_t> k =
                    constNonNegative(call.getArgOperands()[indexArg]);
                k && uint64_t(*k) <= fact.minSize) {
              covers = true;
            } else if (fact.guardIdx &&
                       sameIndexValue(fact.guardIdx,
                                      call.getArgOperands()[indexArg], idxSlot,
                                      guardLoadOp)) {
              covers = true;
            }
          }
        } else if (acc != Accessor::Index) {
          covers = fact.minSize >= 1;
        } else {
          if (indexArg >= call.getArgOperands().size())
            continue;
          if (std::optional<int64_t> k =
                  constNonNegative(call.getArgOperands()[indexArg]);
              k && uint64_t(*k) < fact.minSize) {
            covers = true;
          } else if (!fact.indexInclusive && fact.guardIdx &&
                     sameIndexValue(fact.guardIdx,
                                    call.getArgOperands()[indexArg], idxSlot,
                                    guardLoadOp)) {
            covers = true;
          }
        }
      }
      if (!covers)
        continue;

      // Nothing between the guard's size()/empty()/has_value() call (or index
      // load) and `guardOp` may mutate the container or index slot.
      if (fact.guardCall &&
          !quietFromGuardToOp(fact.guardCall.getOperation(), guardOp, idxSlot))
        continue;
      if (guardLoadOp && !quietFromGuardToOp(guardLoadOp, guardOp, idxSlot))
        continue;
      // Nothing between `pathStart` (start of branch or `guardOp` itself for an
      // early-return guard) and `call` may mutate the container or index slot.
      if (pathStart) {
        if (!quietBetween(pathStart, call.getOperation(), idxSlot))
          continue;
      } else {
        // `call` is inside `branchRegion`: verify quiet from start of that
        // branch region down to `call`.
        if (!branchRegion || !branchRegion->hasOneBlock())
          continue;
        llvm::SmallVector<mlir::Operation *, 8> path;
        mlir::Operation *cur = call.getOperation();
        while (cur && cur->getBlock() != &branchRegion->front()) {
          mlir::Operation *parent = cur->getParentOp();
          if (!parent ||
              !mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(parent) ||
              !cur->getParentRegion()->hasOneBlock()) {
            cur = nullptr;
            break;
          }
          path.push_back(cur);
          cur = parent;
        }
        if (!cur)
          continue;
        bool quiet = true;
        for (mlir::Operation &op : branchRegion->front()) {
          if (&op == cur)
            break;
          if (!walkSubtreeQuiet(&op, idxSlot)) {
            quiet = false;
            break;
          }
        }
        for (mlir::Operation *step : llvm::reverse(path)) {
          if (!quiet)
            break;
          for (mlir::Operation &op : *step->getBlock()) {
            if (&op == step)
              break;
            if (!walkSubtreeQuiet(&op, idxSlot)) {
              quiet = false;
              break;
            }
          }
        }
        if (!quiet)
          continue;
      }
      return true;
    }
    return false;
  };

  // Walk enclosing `cir.scope`, `cir.if`, and `cir.ternary` ancestors, checking
  // both:
  // 1. Enclosing `cir.if` / `cir.ternary` branches (`if (!v.empty()) ...`,
  //    `i < v.size() && v[i]`, `o ? *o : -1`), and
  // 2. Preceding early-exit sibling `cir.if` guards (`if (v.empty()) return;`,
  //    `if (!flag || !o) return;`).
  mlir::Operation *cur = call.getOperation();
  while (cur) {
    // Check preceding sibling early-exit `cir.if` ops in `cur`'s block.
    for (mlir::Operation *prev = cur->getPrevNode(); prev;
         prev = prev->getPrevNode()) {
      if (auto ifOp = mlir::dyn_cast<cir::IfOp>(prev)) {
        if (ifOp.getElseRegion().empty() &&
            regionAlwaysExits(ifOp.getThenRegion()) &&
            checkGuard(ifOp.getOperation(), ifOp.getCondition(),
                       /*branchRegion=*/nullptr, /*branchTruth=*/false,
                       ifOp.getOperation()))
          return true;
      }
    }
    mlir::Operation *parent = cur->getParentOp();
    if (!parent || mlir::isa<cir::FuncOp>(parent))
      break;
    if (auto ifOp = mlir::dyn_cast<cir::IfOp>(parent)) {
      bool inThen = ifOp.getThenRegion().isAncestor(cur->getParentRegion());
      bool inElse =
          !inThen && ifOp.getElseRegion().isAncestor(cur->getParentRegion());
      if ((inThen || inElse) &&
          checkGuard(ifOp.getOperation(), ifOp.getCondition(),
                     inThen ? &ifOp.getThenRegion() : &ifOp.getElseRegion(),
                     /*branchTruth=*/inThen, /*pathStart=*/nullptr))
        return true;
      cur = parent;
      continue;
    }
    if (auto ternOp = mlir::dyn_cast<cir::TernaryOp>(parent)) {
      bool inTrue = ternOp.getTrueRegion().isAncestor(cur->getParentRegion());
      bool inFalse =
          !inTrue && ternOp.getFalseRegion().isAncestor(cur->getParentRegion());
      if ((inTrue || inFalse) &&
          checkGuard(ternOp.getOperation(), ternOp.getCond(),
                     inTrue ? &ternOp.getTrueRegion()
                            : &ternOp.getFalseRegion(),
                     /*branchTruth=*/inTrue, /*pathStart=*/nullptr))
        return true;
      cur = parent;
      continue;
    }
    if (auto whileOp = mlir::dyn_cast<cir::WhileOp>(parent)) {
      if (whileOp.getCond().hasOneBlock() &&
          whileOp.getBody().isAncestor(cur->getParentRegion())) {
        if (auto condTerm = mlir::dyn_cast<cir::ConditionOp>(
                whileOp.getCond().front().getTerminator()))
          if (checkGuard(condTerm.getOperation(), condTerm.getCondition(),
                         &whileOp.getBody(), /*branchTruth=*/true,
                         /*pathStart=*/nullptr))
            return true;
      }
      break;
    }
    if (auto caseOp = mlir::dyn_cast<cir::CaseOp>(parent)) {
      if (acc == Accessor::VariantGet &&
          caseOp.getKind() == cir::CaseOpKind::Equal &&
          caseOp.getValue().size() == 1) {
        auto caseAttr = mlir::dyn_cast<cir::IntAttr>(caseOp.getValue()[0]);
        auto switchOp =
            mlir::dyn_cast_or_null<cir::SwitchOp>(caseOp->getParentOp());
        if (caseAttr && switchOp && switchOp.getBody().hasOneBlock() &&
            !caseAttr.getValue().isNegative() &&
            caseAttr.getValue().getActiveBits() <= 64 &&
            caseAttr.getValue().getZExtValue() == variantIdx) {
          // Reject any fallthrough from a preceding sibling into `caseOp`.
          bool noFallthrough = false;
          mlir::Operation *prevSibling = caseOp->getPrevNode();
          if (!prevSibling) {
            noFallthrough = true;
          } else if (auto prevCase = mlir::dyn_cast<cir::CaseOp>(prevSibling)) {
            noFallthrough = caseNeverFallsThrough(prevCase);
          }
          if (noFallthrough) {
            mlir::Value swCond = switchOp.getCondition();
            if (auto c = swCond.getDefiningOp<cir::CastOp>();
                c && c.getKind() == cir::CastKind::integral) {
              auto srcInt = mlir::dyn_cast<cir::IntType>(c.getSrc().getType());
              auto dstInt = mlir::dyn_cast<cir::IntType>(c.getType());
              if (srcInt && dstInt && dstInt.getWidth() >= srcInt.getWidth())
                swCond = c.getSrc();
            }
            auto idxCall = swCond.getDefiningOp<cir::CallOp>();
            mlir::Value varObj;
            if (idxCall &&
                isStdVariantIndexCall(idxCall, *symbolTable, varObj) &&
                callObjVal.getType() == varObj.getType() &&
                sameObject(callObj, la.decompose(varObj)) &&
                quietFromGuardToOp(idxCall.getOperation(),
                                   switchOp.getOperation(), mlir::Value())) {
              mlir::Region &caseReg = caseOp.getCaseRegion();
              if (caseReg.hasOneBlock()) {
                llvm::SmallVector<mlir::Operation *, 8> path;
                mlir::Operation *step = call.getOperation();
                while (step && step->getBlock() != &caseReg.front()) {
                  mlir::Operation *p = step->getParentOp();
                  if (!p ||
                      !mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(p) ||
                      !step->getParentRegion()->hasOneBlock()) {
                    step = nullptr;
                    break;
                  }
                  path.push_back(step);
                  step = p;
                }
                if (step) {
                  bool quiet = true;
                  for (mlir::Operation &op : caseReg.front()) {
                    if (&op == step)
                      break;
                    if (!walkSubtreeQuiet(&op, mlir::Value())) {
                      quiet = false;
                      break;
                    }
                  }
                  for (mlir::Operation *p : llvm::reverse(path)) {
                    if (!quiet)
                      break;
                    for (mlir::Operation &op : *p->getBlock()) {
                      if (&op == p)
                        break;
                      if (!walkSubtreeQuiet(&op, mlir::Value())) {
                        quiet = false;
                        break;
                      }
                    }
                  }
                  if (quiet)
                    return true;
                }
              }
            }
          }
        }
      }
      // Stop at switch boundary if not proven here.
      break;
    }
    if (mlir::isa<cir::ScopeOp>(parent)) {
      cur = parent;
      continue;
    }
    // Stop at loops, try/catch, or switch boundaries.
    break;
  }
  return false;
}
/// call the container holds more elements than a constant index, or at least
/// one for front() and back().
bool LibcxxRedundantChecksPass::provenBySizeFacts(
    cir::CallOp call, Accessor acc, cir::stdlib::ContainerStateAnalysis &csa,
    unsigned indexArg, unsigned objectArg) {
  if (acc == Accessor::OptionalDeref || acc == Accessor::ExpectedError ||
      acc == Accessor::VariantGet ||
      objectArg >= call.getArgOperands().size() ||
      cir::stdlib::ContainerStateAnalysis::isInExceptionRegion(call))
    return false;
  mlir::Value object = csa.canonical(call.getArgOperands()[objectArg]);
  if (!csa.lookupTracked(object))
    return false;
  cir::stdlib::ContainerFacts facts = csa.getFactsBefore(call, object);
  if (acc == Accessor::SlicePos) {
    if (indexArg >= call.getArgOperands().size())
      return false;
    std::optional<int64_t> k =
        constNonNegative(call.getArgOperands()[indexArg]);
    return k && facts.size.lo >= uint64_t(*k);
  }
  if (acc != Accessor::Index)
    return facts.size.lo >= 1;
  if (indexArg >= call.getArgOperands().size())
    return false;
  std::optional<int64_t> k = constNonNegative(call.getArgOperands()[indexArg]);
  return k && facts.size.lo > uint64_t(*k);
}

/// Sends every accessor call of `fn` whose check is proven to a copy of the
/// accessor without the check.
void LibcxxRedundantChecksPass::proveElementAccesses(
    cir::FuncOp fn, const mlir::DataLayout &dl,
    mlir::SymbolTableCollection &symbols) {
  llvm::SmallVector<std::pair<cir::CallOp, cir::FuncOp>> calls;
  fn.getBody().walk([&](cir::CallOp call) {
    if (cir::FuncOp callee = accessorCallee(call))
      calls.push_back({call, callee});
  });
  if (calls.empty())
    return;

  lo::LoopAnalysis la(fn, dl);
  la.allowInPlace = true;
  la.recognizeAll();
  std::optional<cir::stdlib::ContainerStateAnalysis> csa;

  // Never apply branch-guard proofs in functions containing unstructured
  // control flow (goto/labels or setjmp/longjmp/returns_twice), which can jump
  // past a guard into a guarded block.
  bool hasUnstructuredControlFlow = false;
  fn.getBody().walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::LabelOp, cir::GotoOp, cir::EhSetjmpOp, cir::EhLongjmpOp>(
            op)) {
      hasUnstructuredControlFlow = true;
      return mlir::WalkResult::interrupt();
    }
    if (auto call = mlir::dyn_cast<cir::CallOp>(op);
        call && !call.isIndirect()) {
      auto hasReturnsTwiceExtra = [](mlir::Operation *o) {
        auto extra =
            o->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
        return extra && extra.getElements().contains("returns_twice");
      };
      llvm::StringRef sym = call.getCalleeAttr().getValue();
      if (hasReturnsTwiceExtra(call) || sym == "setjmp" || sym == "_setjmp" ||
          sym == "sigsetjmp" || sym == "__sigsetjmp" || sym == "longjmp" ||
          sym == "_longjmp" || sym == "siglongjmp") {
        hasUnstructuredControlFlow = true;
        return mlir::WalkResult::interrupt();
      }
      if (auto callee = symbolTable->lookup<cir::FuncOp>(sym)) {
        if (hasReturnsTwiceExtra(callee)) {
          hasUnstructuredControlFlow = true;
          return mlir::WalkResult::interrupt();
        }
        if (const clang::FunctionDecl *calleeFD = getFunctionDecl(callee);
            calleeFD && calleeFD->hasAttr<clang::ReturnsTwiceAttr>()) {
          hasUnstructuredControlFlow = true;
          return mlir::WalkResult::interrupt();
        }
      }
    }
    return mlir::WalkResult::advance();
  });

  llvm::SmallVector<std::pair<cir::CallOp, cir::FuncOp>> proven;
  for (auto [call, callee] : calls) {
    const AccessorInfo &accInfo = accessors.lookup(callee);
    Accessor acc = accInfo.accessor;
    unsigned idxArg = accInfo.indexArg;
    unsigned objArg = accInfo.objectArg;
    bool ok = false;
    // For `SlicePos` (`basic_string_view::substr`, `copy`,
    // `folly::Range::subpiece`), position `0` is always `<= size()` even when
    // the container/view is empty.
    if (acc == Accessor::SlicePos && idxArg < call.getArgOperands().size()) {
      if (std::optional<int64_t> k =
              constNonNegative(call.getArgOperands()[idxArg]);
          k && *k == 0)
        ok = true;
    }
    if (!ok) {
      for (auto &entry : la.shapes)
        if ((ok = provenByLoop(call, acc, entry.second, la, idxArg, objArg)))
          break;
    }
    if (!ok && !hasUnstructuredControlFlow)
      ok = provenBySizeBoundedForLoop(call, acc, la, idxArg, objArg);
    if (!ok && objArg == 0)
      ok = provenByArrayExtent(call, acc, idxArg);
    if (!ok && !hasUnstructuredControlFlow)
      ok = provenByBranchGuard(call, acc, accInfo.variantIndex, la, idxArg,
                               objArg);
    if (!ok && ((acc != Accessor::Index && acc != Accessor::SlicePos) ||
                (idxArg < call.getArgOperands().size() &&
                 constNonNegative(call.getArgOperands()[idxArg])))) {
      if (!csa)
        csa.emplace(fn, symbols);
      ok = csa->isValid() && provenBySizeFacts(call, acc, *csa, idxArg, objArg);
    }
    if (ok)
      proven.push_back({call, callee});
  }
  for (auto [call, callee] : proven) {
    cir::FuncOp copy = getAccessorCopy(callee);
    call.setCalleeAttr(mlir::FlatSymbolRefAttr::get(copy.getSymNameAttr()));
    Accessor provenAcc = accessors.lookup(callee).accessor;
    if (provenAcc == Accessor::Index || provenAcc == Accessor::SlicePos)
      ++numIndexCalls;
    else
      ++numNonEmptyCalls;
  }
}

cir::FuncOp LibcxxRedundantChecksPass::getAccessorCopy(cir::FuncOp fn) {
  auto it = uncheckedCopies.find(fn);
  if (it != uncheckedCopies.end())
    return it->second;
  cir::FuncOp copy = cloneUnchecked(fn);
  AccessorInfo info = accessors.lookup(fn);
  size_t expectedTraps =
      accessors.count(fn) ? info.numTraps : optionalBaseGetters.lookup(fn);
  cir::FuncOp delegateTarget = info.delegateTarget;
  cir::FuncOp eraseHelper = info.eraseHelper;
  if (!eraseHelper)
    eraseHelper = strSubstrCtorHelpers.lookup(fn);
  if (!delegateTarget)
    delegateTarget = strSubstrCtorDelegates.lookup(fn);

  if (info.isThrowCheck && info.accessor == Accessor::VariantGet) {
    cir::IfOp throwIf =
        findRemovableVariantThrowIf(copy, info.variantIndex, *symbolTable);
    assert(throwIf && "verified when registering VariantGet accessor");
    throwIf.erase();
    ++numAccessorChecks;
    return copy;
  }

  if (info.isThrowCheck) {
    auto *md =
        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
    bool isOptional = info.accessor == Accessor::OptionalDeref;
    bool isStdExpected =
        isOptional && md && isPrimaryStdExpected(md->getParent());
    bool isNonstdExpected =
        isOptional && md && isPrimaryNonstdExpected(md->getParent());
    bool isFollyTryException = info.accessor == Accessor::ExpectedError && md &&
                               isPrimaryFollyTry(md->getParent());
    cir::CallOp throwCall;
    cir::ThrowOp directThrow;
    copy.getBody().walk([&](mlir::Operation *op) {
      if (isStdExpected) {
        if (auto th = mlir::dyn_cast<cir::ThrowOp>(op);
            th && isStdBadExpectedDirectThrow(th))
          directThrow = th;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(op)) {
        bool match =
            isFollyTryException
                ? isFollyTryExceptionThrowCall(call, *symbolTable)
            : isNonstdExpected ? isNonstdExpectedRethrowCall(call, *symbolTable)
            : isStdExpected ? (isStdBadExpectedThrowCall(call, *symbolTable) ||
                               isStdBadExpectedCxaThrowCall(call))
            : isOptional    ? isStdBadOptionalThrowCall(call, *symbolTable)
                            : isStdOutOfRangeThrowCall(call, *symbolTable);
        if (match)
          throwCall = call;
      }
    });
    assert((throwCall || directThrow) &&
           "verified by analyzeThrowCheckFunction");
    bool isSlicePos = info.accessor == Accessor::SlicePos;
    const clang::CXXRecordDecl *checkedRD = follyRangeSliceCtorSourceRD(md);
    if (!checkedRD && md)
      checkedRD = md->getParent();
    RemovableThrowCheck removable =
        throwCall
            ? findRemovableThrowCheck(
                  throwCall, copy, checkedRD, isOptional, *symbolTable,
                  /*allowEqual=*/isSlicePos,
                  /*isStdExpected=*/isStdExpected || isNonstdExpected ||
                      isFollyTryException,
                  /*posArgIdx=*/info.indexArg, /*objArgIdx=*/info.objectArg)
            : findEarlyReturnThrowCheck(directThrow, copy, checkedRD,
                                        /*isOptional=*/false,
                                        /*isStdExpected=*/true, *symbolTable);
    assert(removable && "verified by analyzeThrowCheckFunction");
    if (removable.ifOp && removable.earlyReturnIf) {
      // GCC `libstdc++` inverted early-return shape:
      // `if (engaged) { ... return val; } <throw_tail>; unreachable;`
      // Drop the unreachable throw tail after `ifOp` and hoist the `then` body
      // (including its `cir.return`) in place of `ifOp`.
      llvm::SmallVector<mlir::Operation *, 4> tailOps;
      for (mlir::Operation *cur = removable.ifOp->getNextNode();
           cur; // debug-ops: erasing dead tail incl. debug ops
           cur = cur->getNextNode()) // debug-ops: erasing dead tail incl. debug
                                     // ops
        tailOps.push_back(cur);
      for (mlir::Operation *op : llvm::reverse(tailOps))
        cir::eraseWithDebugUses(op);
      mlir::Block &thenBlock = removable.ifOp.getThenRegion().front();
      for (mlir::Operation &op : llvm::make_early_inc_range(thenBlock))
        op.moveBefore(removable.ifOp);
      removable.ifOp.erase();
    } else if (removable.ifOp) {
      if (!removable.ifOp.getElseRegion().empty()) {
        mlir::Block &elseBlock = removable.ifOp.getElseRegion().front();
        for (mlir::Operation &op :
             llvm::make_early_inc_range(elseBlock.without_terminator()))
          op.moveBefore(removable.ifOp);
      }
      removable.ifOp.erase();
    } else {
      cir::TernaryOp tern = removable.ternaryOp;
      mlir::Region &keepReg = removable.ternaryThrowsInTrue
                                  ? tern.getFalseRegion()
                                  : tern.getTrueRegion();
      mlir::Block &keepBlock = keepReg.front();
      auto yieldOp = mlir::cast<cir::YieldOp>(keepBlock.getTerminator());
      mlir::Value yieldVal = yieldOp.getOperands()[0];
      for (mlir::Operation &op :
           llvm::make_early_inc_range(keepBlock.without_terminator()))
        op.moveBefore(tern);
      tern.getResult().replaceAllUsesWith(yieldVal);
      tern.erase();
    }
    ++numAccessorChecks;
    // Redirect any inner verified `_Optional_base_impl::_M_get()` (libstdc++
    // `optional::value()` under `_GLIBCXX_ASSERTIONS`) or `this->operator[]()`
    // (libc++ `basic_string::at()` under hardening) to its unchecked copy.
    llvm::SmallVector<std::pair<cir::CallOp, cir::FuncOp>, 2> innerCalls;
    copy.getBody().walk([&](cir::CallOp call) {
      if (call.isIndirect())
        return;
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (!callee || callee == fn)
        return;
      if (isOptional && optionalBaseGetters.count(callee)) {
        innerCalls.push_back({call, callee});
      } else if (!isOptional && call.getArgOperands().size() == 2 &&
                 isFuncParamValue(call.getArgOperands()[0], copy, 0) &&
                 isFuncParamValue(call.getArgOperands()[1], copy, 1)) {
        if (cir::FuncOp accCallee = accessorCallee(call);
            accCallee && accCallee != fn &&
            accessors.lookup(accCallee).accessor == Accessor::Index) {
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              getFunctionDecl(accCallee));
          if (cmd && md && cmd->getParent() == md->getParent())
            innerCalls.push_back({call, accCallee});
        }
      }
    });
    for (auto [call, callee] : innerCalls) {
      cir::FuncOp innerCopy = getAccessorCopy(callee);
      call.setCalleeAttr(
          mlir::FlatSymbolRefAttr::get(innerCopy.getSymNameAttr()));
    }
    return copy;
  }

  if (eraseHelper) {
    llvm::SmallVector<cir::CallOp, 2> helperCalls;
    llvm::SmallVector<std::pair<cir::CallOp, cir::FuncOp>, 2> innerIdx;
    auto *fnMD =
        llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
    copy.getBody().walk([&](cir::CallOp call) {
      if (call.isIndirect())
        return;
      if (call.getCalleeAttr().getValue() == eraseHelper.getSymName()) {
        helperCalls.push_back(call);
        return;
      }
      if (call.getArgOperands().size() == 2 &&
          isFuncParamValue(call.getArgOperands()[0], copy, 0)) {
        if (cir::FuncOp callee = accessorCallee(call);
            callee && callee != fn &&
            accessors.lookup(callee).accessor == Accessor::Index) {
          auto *calleeMD = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              getFunctionDecl(callee));
          if (calleeMD && fnMD && calleeMD->getParent() == fnMD->getParent())
            innerIdx.push_back({call, callee});
        }
      }
    });
    assert(helperCalls.size() == 1 && "verified during registration");
    cir::CallOp hcall = helperCalls.front();
    if (hcall->getNumResults() == 1 && hcall.getArgOperands().size() == 3)
      hcall.getResult().replaceAllUsesWith(hcall.getArgOperands()[1]);
    hcall.erase();
    ++numAccessorChecks;
    for (auto [call, callee] : innerIdx) {
      cir::FuncOp idxCopy = getAccessorCopy(callee);
      call.setCalleeAttr(
          mlir::FlatSymbolRefAttr::get(idxCopy.getSymNameAttr()));
    }
    if (delegateTarget) {
      cir::FuncOp targetCopy = getAccessorCopy(delegateTarget);
      copy.getBody().walk([&](cir::CallOp call) {
        if (!call.isIndirect() &&
            call.getCalleeAttr().getValue() == delegateTarget.getSymName())
          call.setCalleeAttr(
              mlir::FlatSymbolRefAttr::get(targetCopy.getSymNameAttr()));
      });
    }
    return copy;
  }

  bool firstTrapOnly = info.firstTrapOnly;
  llvm::SmallVector<mlir::Operation *, 4> traps;
  copy.getBody().walk<mlir::WalkOrder::PreOrder>([&](mlir::Operation *op) {
    if (isCheckOp(op))
      traps.push_back(op);
  });
  assert(traps.size() == expectedTraps &&
         "a copy has the traps of its original");
  if (firstTrapOnly) {
    eraseRemovableCheckOp(traps.front(), *symbolTable);
    ++numAccessorChecks;
  } else {
    for (mlir::Operation *trap : traps)
      eraseRemovableCheckOp(trap, *symbolTable);
    numAccessorChecks += traps.size();
  }
  // libstdc++ std::optional::operator*()/operator->() delegate their engaged
  // check to _Optional_base_impl::_M_get(); redirect that inner call to its
  // unchecked copy.
  if (delegateTarget) {
    cir::FuncOp targetCopy = getAccessorCopy(delegateTarget);
    copy.getBody().walk([&](cir::CallOp call) {
      if (!call.isIndirect() &&
          call.getCalleeAttr().getValue() == delegateTarget.getSymName())
        call.setCalleeAttr(
            mlir::FlatSymbolRefAttr::get(targetCopy.getSymNameAttr()));
    });
    return copy;
  }
  // libstdc++ basic_string::front() / back() delegate to operator[](0) /
  // operator[](size() - 1) on `this` after checking !empty(); redirect that
  // inner call to its unchecked copy too.
  Accessor acc = accessors.lookup(fn).accessor;
  if (acc == Accessor::Front || acc == Accessor::Back) {
    const clang::FunctionDecl *fnDecl = getFunctionDecl(fn);
    auto *fnMD = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fnDecl);
    if (fnMD && isStdRecordNamed(fnMD->getParent(), {"basic_string"}) &&
        !copy.getBody().empty() &&
        copy.getBody().front().getNumArguments() >= 1) {
      mlir::Value thisArg = copy.getBody().front().getArgument(0);
      auto isThisObj = [&](mlir::Value v) {
        if (v == thisArg)
          return true;
        if (auto ld = v.getDefiningOp<cir::LoadOp>())
          if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
            mlir::Value stored;
            for (mlir::Operation *u : slot.getResult().getUsers()) {
              if (auto st = mlir::dyn_cast<cir::StoreOp>(u);
                  st && st.getAddr() == slot.getResult()) {
                if (stored)
                  return false;
                stored = st.getValue();
              } else if (!mlir::isa<cir::LoadOp, cir::LifetimeStartOp,
                                    cir::LifetimeEndOp>(u)) {
                return false;
              }
            }
            return stored == thisArg;
          }
        return false;
      };
      llvm::SmallVector<std::pair<cir::CallOp, cir::FuncOp>, 2> innerIdx;
      copy.getBody().walk([&](cir::CallOp call) {
        if (call.getArgOperands().size() == 2 &&
            isThisObj(call.getArgOperands()[0])) {
          if (cir::FuncOp callee = accessorCallee(call);
              callee && callee != fn &&
              accessors.lookup(callee).accessor == Accessor::Index) {
            auto *calleeMD = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                getFunctionDecl(callee));
            if (calleeMD && calleeMD->getParent() == fnMD->getParent())
              innerIdx.push_back({call, callee});
          }
        }
      });
      for (auto [call, callee] : innerIdx) {
        cir::FuncOp idxCopy = getAccessorCopy(callee);
        call.setCalleeAttr(
            mlir::FlatSymbolRefAttr::get(idxCopy.getSymNameAttr()));
      }
    }
  }
  return copy;
}

void LibcxxRedundantChecksPass::runOnOperation() {
  if (!astCtx)
    return;
  mlir::ModuleOp module = getOperation();
  mlir::SymbolTable table(module);
  symbolTable = &table;

  // Neither a fact nor a rewrite comes from a function with unmodeled
  // control flow: there block order is not execution order.
  llvm::SmallVector<cir::FuncOp> funcs;
  for (auto fn : module.getOps<cir::FuncOp>())
    if (!fn.isDeclaration() && !cir::findUnmodeledControlFlowOrReturnsTwice(fn))
      funcs.push_back(fn);

  llvm::DenseSet<mlir::Operation *> svCheckHelpers;
  llvm::DenseSet<mlir::Operation *> strCheckHelpers;

  for (cir::FuncOp fn : funcs) {
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    std::optional<FunctionChecks> checks = analyzeFunction(fn, fd);
    if (checks && (checks->kind == CheckKind::IndexAccess ||
                   checks->kind == CheckKind::NonEmptyAccess ||
                   checks->kind == CheckKind::OptionalEngaged)) {
      if (Accessor acc = accessorOf(fd); acc != Accessor::None) {
        auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
        if (acc == Accessor::OptionalDeref && md &&
            isGlibcxxOptionalBaseImpl(md->getParent()))
          optionalBaseGetters[fn] = checks->traps.size();
        else
          accessors[fn] = AccessorInfo{acc, checks->traps.size(), {}, {}, false,
                                       0,   checks->firstTrapOnly};
      }
      continue;
    }
    if (std::optional<CheckKind> throwKind =
            analyzeThrowCheckFunction(fn, fd)) {
      if (isGlibcxxSvCheck(fd)) {
        svCheckHelpers.insert(fn);
      } else if (isGlibcxxBasicStringCheck(fd)) {
        strCheckHelpers.insert(fn);
      } else if (isGlibcxxVectorRangeCheck(fd)) {
        rangeCheckHelpers.insert(fn);
      } else if (isFollyOptionalRequireValue(fd) ||
                 isFollyExpectedRequireValue(fd) ||
                 isFollyTryThrowUnlessValue(fd) ||
                 isThriftOptionalFieldRefThrowIfUnset(fd) ||
                 isThriftOptionalBoxedFieldRefThrowIfUnset(fd) ||
                 isThriftUnionFieldRefThrowIfUnset(fd)) {
        follyOptionalRequireHelpers.insert(fn);
      } else if (isFollyExpectedRequireError(fd)) {
        follyExpectedRequireErrorHelpers.insert(fn);
      } else if (Accessor acc = accessorOf(fd); acc != Accessor::None) {
        accessors[fn] = AccessorInfo{acc,
                                     /*numTraps=*/0,
                                     {},
                                     {},
                                     /*isThrowCheck=*/true,
                                     /*variantIndex=*/0,
                                     /*firstTrapOnly=*/false,
                                     /*indexArg=*/accessorIndexArg(fd),
                                     /*objectArg=*/accessorObjectArg(fd)};
      }
      continue;
    }
    if (isStringViewPtrLenCtor(fd)) {
      bool hasTraps = false;
      fn.getBody().walk(
          [&](mlir::Operation *op) { hasTraps |= isCheckOp(op); });
      if (!hasTraps && fn.getBody().front().getNumArguments() == 3)
        stringViewCtors[fn] = FunctionChecks();
      else if (checks && checks->kind == CheckKind::StringViewLength)
        stringViewCtors[fn] = std::move(*checks);
      continue;
    }
    if (!checks || checks->kind != CheckKind::SortGuard ||
        !comparatorIsStrictWeakOrder(fn, fd))
      continue;
    for (mlir::Operation *trap : checks->traps)
      eraseRemovableCheckOp(trap, *symbolTable);
    numSortGuards += checks->traps.size();
  }

  // Register libstdc++ std::optional::operator*()/operator->() wrappers that
  // contain no direct check ops and delegate their engaged check to a verified
  // _Optional_base_impl::_M_get().
  if (!optionalBaseGetters.empty()) {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || optionalBaseGetters.count(fn) ||
          fn.getBody().empty() || fn.getBody().front().getNumArguments() != 1)
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (accessorOf(fd) != Accessor::OptionalDeref || !md ||
          !isPrimaryStdOptional(md->getParent()))
        continue;
      mlir::Value thisArg = fn.getBody().front().getArgument(0);
      auto isThisObj = [&](mlir::Value v) {
        if (v == thisArg)
          return true;
        if (auto ld = v.getDefiningOp<cir::LoadOp>())
          if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
            mlir::Value stored;
            for (mlir::Operation *u : slot.getResult().getUsers()) {
              if (auto st = mlir::dyn_cast<cir::StoreOp>(u);
                  st && st.getAddr() == slot.getResult()) {
                if (stored)
                  return false;
                stored = st.getValue();
              } else if (!mlir::isa<cir::LoadOp, cir::LifetimeStartOp,
                                    cir::LifetimeEndOp>(u)) {
                return false;
              }
            }
            return stored == thisArg;
          }
        return false;
      };
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp target;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty()) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && optionalBaseGetters.count(callee)) {
          auto bca = call.getArgOperands().size() == 1
                         ? call.getArgOperands()[0]
                               .getDefiningOp<cir::BaseClassAddrOp>()
                         : cir::BaseClassAddrOp();
          if (!bca || !isThisObj(bca.getDerivedAddr()) || target) {
            badCall = true;
            return;
          }
          target = callee;
          return;
        }
        const clang::FunctionDecl *cfd =
            callee ? getFunctionDecl(callee) : nullptr;
        if (cfd && cfd->isInStdNamespace() && cfd->getIdentifier() &&
            (cfd->getName() == "__addressof" || cfd->getName() == "addressof"))
          return;
        badCall = true;
      });
      if (!hasDirectCheck && !badCall && target)
        accessors[fn] =
            AccessorInfo{Accessor::OptionalDeref, 0, target, {}, false};
    }
  }

  // Register libstdc++ std::vector::at(), std::deque::at(), and
  // std::bitset<N>::{test,set,reset,flip}() wrappers that delegate their range
  // check to a verified `_M_range_check(size_type)` / `_M_check(size_t, const
  // char *)` helper.
  if (!rangeCheckHelpers.empty()) {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || rangeCheckHelpers.count(fn) ||
          fn.getBody().empty())
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || !md->getIdentifier())
        continue;
      bool isAtWrapper =
          fn.getBody().front().getNumArguments() == 2 &&
          md->getName() == "at" && md->getNumParams() == 1 &&
          md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
          ((isStdRecordNamed(md->getParent(), {"vector"}) &&
            isSupportedStdContainer(md->getParent())) ||
           isPrimaryStdDeque(md->getParent()));
      bool isBitsetWrapper =
          stdBitsetExtent(md->getParent()) &&
          (((md->getName() == "test" || md->getName() == "reset" ||
             md->getName() == "flip") &&
            fn.getBody().front().getNumArguments() == 2 &&
            md->getNumParams() == 1 &&
            md->getParamDecl(0)->getType()->isUnsignedIntegerType()) ||
           (md->getName() == "set" &&
            fn.getBody().front().getNumArguments() == 3 &&
            md->getNumParams() == 2 &&
            md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
            md->getParamDecl(1)->getType()->isBooleanType()));
      if (!isAtWrapper && !isBitsetWrapper)
        continue;
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp helper;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup")) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && rangeCheckHelpers.count(callee)) {
          unsigned wantArgs = isBitsetWrapper ? 3u : 2u;
          if (call.getArgOperands().size() != wantArgs ||
              !isFuncParamValue(call.getArgOperands()[0], fn, 0) ||
              !isFuncParamValue(call.getArgOperands()[1], fn, 1) || helper) {
            badCall = true;
            return;
          }
          helper = callee;
          return;
        }
        // Only allow `this->operator[](arg1)` (vector/deque) or
        // `this->_Unchecked_{test,set,reset,flip}(arg1[, arg2])` (bitset)
        // alongside the range-check helper.
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            callee ? getFunctionDecl(callee) : nullptr);
        if (!cmd || cmd->getParent() != md->getParent() ||
            call.getArgOperands().size() < 2 ||
            !isFuncParamValue(call.getArgOperands()[0], fn, 0) ||
            !isFuncParamValue(call.getArgOperands()[1], fn, 1)) {
          badCall = true;
          return;
        }
        if (isAtWrapper) {
          if (cmd->getOverloadedOperator() != clang::OO_Subscript ||
              call.getArgOperands().size() != 2)
            badCall = true;
        } else {
          llvm::StringRef cname =
              cmd->getIdentifier() ? cmd->getName() : llvm::StringRef();
          bool okBitsetUnchecked =
              (cname == "_Unchecked_test" || cname == "_Unchecked_reset" ||
               cname == "_Unchecked_flip" || cname == "_Unchecked_set") &&
              call.getArgOperands().size() ==
                  fn.getBody().front().getNumArguments();
          if (!okBitsetUnchecked)
            badCall = true;
        }
      });
      if (!hasDirectCheck && !badCall && helper)
        accessors[fn] = AccessorInfo{Accessor::Index, 0, {}, helper, false};
    }
  }

  // Register libstdc++ `std::basic_string_view::{substr, copy}` wrappers that
  // delegate their `pos > size()` check to a verified `std::__sv_check(size(),
  // pos, msg)` helper.
  if (!svCheckHelpers.empty()) {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || svCheckHelpers.count(fn) ||
          fn.getBody().empty())
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
          !isStdOrCudaStdRecordNamed(md->getParent(), {"basic_string_view"}) ||
          !isSupportedStdContainer(md->getParent()) ||
          accessorOf(fd) != Accessor::SlicePos)
        continue;
      bool isSubstr = md->getName() == "substr" && md->getNumParams() == 2;
      bool isCopy = md->getName() == "copy" && md->getNumParams() == 3;
      if ((!isSubstr && !isCopy) ||
          fn.getBody().front().getNumArguments() != md->getNumParams() + 1)
        continue;
      unsigned posArgIdx = isCopy ? 3u : 1u;
      auto isThisSizeExpr = [&](mlir::Value v) {
        if (auto c = v.getDefiningOp<cir::CallOp>();
            c && !c.isIndirect() && !c.getException() &&
            c.getCleanup().empty() && c.getArgOperands().size() == 1 &&
            isFuncParamValue(c.getArgOperands()[0], fn, 0)) {
          auto cal =
              symbolTable->lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              cal ? getFunctionDecl(cal) : nullptr);
          return cmd && cmd->isConst() && cmd->getIdentifier() &&
                 cmd->getName() == "size" &&
                 cmd->getParent() == md->getParent();
        }
        return false;
      };
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp helper;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup")) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && svCheckHelpers.count(callee)) {
          auto isSvPosArg = [&](mlir::Value v) {
            if (isFuncParamValue(v, fn, posArgIdx))
              return true;
            // GCC writes `__pos = std::__sv_check(size(), __pos, msg)`, which
            // puts a second store (`svCheck` result) on `__pos`'s alloca after
            // the load passed to `__sv_check`.
            auto ld = v.getDefiningOp<cir::LoadOp>();
            if (!ld || ld.getIsVolatile() || ld.getMemOrder())
              return false;
            auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
            if (!slot || slot->getBlock() != &fn.getBody().front())
              return false;
            mlir::Value posArg = fn.getBody().front().getArgument(posArgIdx);
            bool sawInit = false;
            for (mlir::Operation *u : slot.getResult().getUsers()) {
              if (auto st = mlir::dyn_cast<cir::StoreOp>(u)) {
                if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
                    st.getMemOrder() || st->getBlock() != ld->getBlock())
                  return false;
                if (st.getValue() == posArg && st->isBeforeInBlock(ld)) {
                  if (sawInit)
                    return false;
                  sawInit = true;
                } else if (st.getValue() == call.getResult() &&
                           call->isBeforeInBlock(st)) {
                  continue;
                } else {
                  return false;
                }
              } else if (auto l = mlir::dyn_cast<cir::LoadOp>(u)) {
                if (l.getAddr() != slot.getResult() || l.getIsVolatile() ||
                    l.getMemOrder())
                  return false;
              } else if (!mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(
                             u)) {
                return false;
              }
            }
            return sawInit;
          };
          if (call.getArgOperands().size() != 3 ||
              !isThisSizeExpr(call.getArgOperands()[0]) ||
              !isSvPosArg(call.getArgOperands()[1]) || helper) {
            badCall = true;
            return;
          }
          helper = callee;
          return;
        }
        const clang::FunctionDecl *cfd =
            callee ? getFunctionDecl(callee) : nullptr;
        if (cfd && cfd->isInStdNamespace() && cfd->getIdentifier() &&
            cfd->getName() == "min")
          return;
        if (auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(cfd)) {
          if (cmd->getParent() == md->getParent() &&
              (llvm::isa<clang::CXXConstructorDecl>(cmd) ||
               (cmd->isConst() && cmd->getIdentifier() &&
                (cmd->getName() == "size" || cmd->getName() == "data"))))
            return;
          if (isCopy && cmd->isStatic() && cmd->getIdentifier() &&
              cmd->getName() == "copy" &&
              isStdRecordNamed(cmd->getParent(), {"char_traits"}))
            return;
        }
        badCall = true;
      });
      if (!hasDirectCheck && !badCall && helper)
        accessors[fn] = AccessorInfo{
            Accessor::SlicePos, 0, {}, helper, false, 0, false, posArgIdx};
    }
  }

  // Register libstdc++ `std::basic_string::erase(pos, n)` and `substr(pos, n)`
  // (plus inline `basic_string(const basic_string &, pos, n)` substring ctors)
  // that delegate their `pos > size()` check to a verified `_M_check` helper.
  if (!strCheckHelpers.empty()) {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || strCheckHelpers.count(fn) ||
          fn.getNumArguments() != 4)
        continue;
      auto *ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(
          getFunctionDecl(fn));
      if (!ctor || ctor->getNumParams() != 3 ||
          !isStdRecordNamed(ctor->getParent(), {"basic_string"}) ||
          !isSupportedStdContainer(ctor->getParent()) ||
          !hasPrimaryStdAllocator(ctor->getParent()) ||
          !ctor->getParamDecl(1)->getType()->isUnsignedIntegerType() ||
          !ctor->getParamDecl(2)->getType()->isUnsignedIntegerType())
        continue;
      const auto *refTy =
          ctor->getParamDecl(0)->getType()->getAs<clang::LValueReferenceType>();
      if (!refTy || !refTy->getPointeeType().isConstQualified() ||
          refTy->getPointeeType()->getAsCXXRecordDecl() != ctor->getParent())
        continue;
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp helper;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect()) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && strCheckHelpers.count(callee)) {
          if (!call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup") ||
              call.getArgOperands().size() != 3 ||
              !isFuncParamValue(call.getArgOperands()[0], fn, 1) ||
              !isFuncParamValue(call.getArgOperands()[1], fn, 2) || helper) {
            badCall = true;
            return;
          }
          helper = callee;
          return;
        }
        if (isStdOutOfRangeThrowCall(call, *symbolTable))
          badCall = true;
      });
      if (!hasDirectCheck && !badCall && helper)
        strSubstrCtorHelpers[fn] = helper;
    }

    // Also accept complete-object `C1` substring constructors that only
    // forward `(this, __str, __pos, __n)` verbatim to a verified `C2` ctor.
    if (!strSubstrCtorHelpers.empty()) {
      for (cir::FuncOp fn : funcs) {
        if (accessors.count(fn) || strSubstrCtorHelpers.count(fn) ||
            fn.getNumArguments() != 4)
          continue;
        auto *ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(
            getFunctionDecl(fn));
        if (!ctor || ctor->getNumParams() != 3 ||
            !isStdRecordNamed(ctor->getParent(), {"basic_string"}) ||
            !isSupportedStdContainer(ctor->getParent()) ||
            !hasPrimaryStdAllocator(ctor->getParent()))
          continue;
        bool hasDirectCheck = false;
        bool badCall = false;
        cir::FuncOp target;
        fn.getBody().walk([&](mlir::Operation *op) {
          if (isCheckOp(op))
            hasDirectCheck = true;
          auto call = mlir::dyn_cast<cir::CallOp>(op);
          if (!call)
            return;
          if (call.isIndirect() || call.getException() ||
              !call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup") ||
              call.getArgOperands().size() != 4 || target) {
            badCall = true;
            return;
          }
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (!callee || !strSubstrCtorHelpers.count(callee) ||
              !isFuncParamValue(call.getArgOperands()[0], fn, 0) ||
              !isFuncParamValue(call.getArgOperands()[1], fn, 1) ||
              !isFuncParamValue(call.getArgOperands()[2], fn, 2) ||
              !isFuncParamValue(call.getArgOperands()[3], fn, 3)) {
            badCall = true;
            return;
          }
          target = callee;
        });
        if (!hasDirectCheck && !badCall && target)
          strSubstrCtorDelegates[fn] = target;
      }
    }

    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || strCheckHelpers.count(fn))
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || !md->getIdentifier() ||
          !isStdRecordNamed(md->getParent(), {"basic_string"}) ||
          !isSupportedStdContainer(md->getParent()) ||
          accessorOf(fd) != Accessor::SlicePos)
        continue;
      if (fn.getNumArguments() != md->getNumParams() + 1)
        continue;
      bool isErase =
          !md->isConst() && md->getName() == "erase" && md->getNumParams() == 2;
      bool isInsertFill = !md->isConst() && md->getName() == "insert" &&
                          md->getNumParams() == 3;
      bool isReplaceFill = !md->isConst() && md->getName() == "replace" &&
                           md->getNumParams() == 4;
      bool isAssignAppendSub =
          !md->isConst() &&
          (md->getName() == "assign" || md->getName() == "append") &&
          md->getNumParams() == 3 && accessorObjectArg(fd) == 1;
      bool isSubstr = md->isConst() && md->getName() == "substr" &&
                      md->getNumParams() == 2 &&
                      hasPrimaryStdAllocator(md->getParent());
      bool isCompare = md->isConst() && md->getName() == "compare" &&
                       (md->getNumParams() == 3 || md->getNumParams() == 4);
      bool isCopy =
          md->isConst() && md->getName() == "copy" && md->getNumParams() == 3;
      if (!isErase && !isInsertFill && !isReplaceFill && !isAssignAppendSub &&
          !isSubstr && !isCompare && !isCopy)
        continue;
      unsigned objArgIdx = isAssignAppendSub ? 1u : 0u;
      unsigned posArgIdx = isAssignAppendSub ? 2u : (isCopy ? 3u : 1u);
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp helper;
      cir::CallOp helperCall;
      cir::FuncOp substrCtor;
      cir::CallOp substrCtorCall;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup")) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && strCheckHelpers.count(callee)) {
          if (call.getArgOperands().size() != 3 ||
              !isFuncParamValue(call.getArgOperands()[0], fn, objArgIdx) ||
              !isFuncParamValue(call.getArgOperands()[1], fn, posArgIdx) ||
              helper) {
            badCall = true;
            return;
          }
          helper = callee;
          helperCall = call;
          return;
        }
        if (isCompare) {
          if (isStdOutOfRangeThrowCall(call, *symbolTable))
            badCall = true;
          return;
        }
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            callee ? getFunctionDecl(callee) : nullptr);
        if (!cmd || cmd->getParent() != md->getParent()) {
          badCall = true;
          return;
        }
        if (isAssignAppendSub) {
          llvm::StringRef cname =
              cmd->getIdentifier() ? cmd->getName() : llvm::StringRef();
          bool okSelf = (cname == "_M_append" || cname == "_M_replace" ||
                         cname == "size" ||
                         (cname == "assign" && cmd->getNumParams() == 2 &&
                          cmd->getParamDecl(0)->getType()->isPointerType()) ||
                         (cname == "append" && cmd->getNumParams() == 2 &&
                          cmd->getParamDecl(0)->getType()->isPointerType())) &&
                        call.getArgOperands().size() >= 1 &&
                        isFuncParamValue(call.getArgOperands()[0], fn, 0);
          bool okSrc =
              (cname == "_M_data" || cname == "_M_limit" || cname == "size") &&
              call.getArgOperands().size() >= 1 &&
              isFuncParamValue(call.getArgOperands()[0], fn, 1);
          if (!okSelf && !okSrc)
            badCall = true;
          return;
        }
        if (isCopy) {
          llvm::StringRef cname =
              cmd->getIdentifier() ? cmd->getName() : llvm::StringRef();
          bool okCopyHelper =
              (cname == "_M_limit" || cname == "_M_data" || cname == "size") &&
              call.getArgOperands().size() >= 1 &&
              isFuncParamValue(call.getArgOperands()[0], fn, 0);
          if (cmd->isStatic() && cname == "_S_copy")
            okCopyHelper = true;
          if (!okCopyHelper)
            badCall = true;
          return;
        }
        if (isErase || isInsertFill || isReplaceFill) {
          llvm::StringRef cname =
              cmd->getIdentifier() ? cmd->getName() : llvm::StringRef();
          bool okHelper =
              (cname == "_M_set_length" || cname == "_M_erase" ||
               cname == "_M_limit" || cname == "_M_mutate" ||
               ((isInsertFill || isReplaceFill) && cname == "_M_replace_aux") ||
               (isReplaceFill && cname == "_M_replace")) &&
              call.getArgOperands().size() >= 1 &&
              isFuncParamValue(call.getArgOperands()[0], fn, 0);
          if (!okHelper)
            badCall = true;
          return;
        }
        if (llvm::isa<clang::CXXConstructorDecl>(cmd) && callee &&
            (strSubstrCtorHelpers.count(callee) ||
             strSubstrCtorDelegates.count(callee)) &&
            call.getArgOperands().size() == 4 &&
            isFuncParamValue(call.getArgOperands()[1], fn, 0) && !substrCtor) {
          substrCtor = callee;
          substrCtorCall = call;
          return;
        }
        badCall = true;
      });
      bool substrPosOk =
          !isSubstr ||
          (substrCtor && substrCtorCall &&
           (substrCtorCall.getArgOperands()[2] == helperCall.getResult() ||
            isFuncParamValue(substrCtorCall.getArgOperands()[2], fn, 1)));
      if (!hasDirectCheck && !badCall && helper && substrPosOk)
        accessors[fn] = AccessorInfo{
            Accessor::SlicePos, 0,        substrCtor, helper, false, 0, false,
            posArgIdx,          objArgIdx};
    }
  }

  // Register complete-object `C1` `std::basic_string` substring constructors
  // forwarding directly to an already-registered `C2` throw-checked substring
  // constructor, and `std::basic_string::substr(pos, n) const` wrappers
  // delegating directly to such a registered substring constructor (e.g.
  // `libc++`'s `basic_string::substr` -> `basic_string(*this, __pos, __n)`).
  for (cir::FuncOp fn : funcs) {
    if (accessors.count(fn) || fn.isDeclaration())
      continue;
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    if (!isStdStringSubstrCtor(fd))
      continue;
    unsigned nArgs = fn.getNumArguments();
    if (nArgs < 3)
      continue;
    bool hasDirectCheck = false;
    bool badCall = false;
    cir::FuncOp target;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasDirectCheck = true;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      if (!call)
        return;
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup")) {
        badCall = true;
        return;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (callee && callee != fn && accessors.count(callee) &&
          isStdStringSubstrCtor(getFunctionDecl(callee)) &&
          call.getArgOperands().size() == nArgs &&
          isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
          isFuncParamValue(call.getArgOperands()[1], fn, 1) &&
          isFuncParamValue(call.getArgOperands()[2], fn, 2) && !target) {
        target = callee;
        return;
      }
      badCall = true;
    });
    if (!hasDirectCheck && !badCall && target)
      accessors[fn] = AccessorInfo{
          Accessor::SlicePos, 0, target, {}, false, 0, false, /*indexArg=*/2,
          /*objectArg=*/1};
  }
  for (cir::FuncOp fn : funcs) {
    if (accessors.count(fn) || fn.isDeclaration() || fn.getNumArguments() != 3)
      continue;
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
    if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
        md->getName() != "substr" || md->getNumParams() != 2 ||
        !md->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
        !md->getParamDecl(1)->getType()->isUnsignedIntegerType() ||
        !isStdRecordNamed(md->getParent(), {"basic_string"}) ||
        !isSupportedStdContainer(md->getParent()) ||
        !hasPrimaryStdAllocator(md->getParent()))
      continue;
    bool hasDirectCheck = false;
    bool badCall = false;
    cir::FuncOp target;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasDirectCheck = true;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      if (!call)
        return;
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup")) {
        badCall = true;
        return;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      const clang::FunctionDecl *cfd =
          callee ? getFunctionDecl(callee) : nullptr;
      if (auto *allocCtor =
              llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(cfd);
          allocCtor && allocCtor->getNumParams() == 0 &&
          isStdRecordNamed(allocCtor->getParent(), {"allocator"}))
        return;
      if (callee && accessors.count(callee) && isStdStringSubstrCtor(cfd) &&
          call.getArgOperands().size() >= 4 &&
          isFuncParamValue(call.getArgOperands()[1], fn, 0) &&
          isFuncParamValue(call.getArgOperands()[2], fn, 1) && !target) {
        auto *cmd = llvm::cast<clang::CXXMethodDecl>(cfd);
        if (cmd->getParent()->getCanonicalDecl() ==
            md->getParent()->getCanonicalDecl()) {
          target = callee;
          return;
        }
      }
      badCall = true;
    });
    if (!hasDirectCheck && !badCall && target)
      accessors[fn] = AccessorInfo{
          Accessor::SlicePos, 0, target, {}, false, 0, false, /*indexArg=*/1,
          /*objectArg=*/0};
  }

  // Register `folly::Range<T *>::substr(first, len)` thin wrappers forwarding
  // directly to a registered `subpiece(first, len)`.
  for (cir::FuncOp fn : funcs) {
    if (accessors.count(fn) || fn.getBody().empty() ||
        fn.getNumArguments() != 3)
      continue;
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
    if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
        md->getName() != "substr" || md->getNumParams() != 2 ||
        !md->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
        !md->getParamDecl(1)->getType()->isUnsignedIntegerType() ||
        !isFollyPtrRange(md->getParent()))
      continue;
    bool hasDirectCheck = false;
    bool badCall = false;
    cir::FuncOp target;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasDirectCheck = true;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      if (!call)
        return;
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup")) {
        badCall = true;
        return;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (callee && accessors.count(callee) &&
          accessors.lookup(callee).accessor == Accessor::SlicePos) {
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            getFunctionDecl(callee));
        if (cmd && cmd->getParent() == md->getParent() &&
            call.getArgOperands().size() == 3 &&
            isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
            isFuncParamValue(call.getArgOperands()[1], fn, 1) &&
            isFuncParamValue(call.getArgOperands()[2], fn, 2) && !target) {
          target = callee;
          return;
        }
      }
      badCall = true;
    });
    if (!hasDirectCheck && !badCall && target)
      accessors[fn] = AccessorInfo{Accessor::SlicePos, 0, target, {}, false};
  }

  // Register `folly::Range<T *>(const Range &other, first, len)` constructors
  // forwarding directly to a registered `other.subpiece(first, len)`, as well
  // as complete-object (`C1`) `folly::Range` sub-slice constructors forwarding
  // 1:1 to a registered base-object (`C2`) sub-slice constructor.
  for (unsigned pass = 0; pass < 2; ++pass) {
    bool added = false;
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || fn.isDeclaration())
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *ctor = llvm::dyn_cast_or_null<clang::CXXConstructorDecl>(fd);
      const clang::CXXRecordDecl *srcRD = follyRangeSliceCtorSourceRD(fd);
      if (!ctor || !srcRD || fn.getNumArguments() != ctor->getNumParams() + 1)
        continue;
      bool isRangeCopy =
          srcRD->getCanonicalDecl() == ctor->getParent()->getCanonicalDecl();
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp target;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup")) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && accessors.count(callee) &&
            accessors.lookup(callee).accessor == Accessor::SlicePos &&
            !target) {
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              getFunctionDecl(callee));
          if (cmd && cmd->getParent()->getCanonicalDecl() ==
                         ctor->getParent()->getCanonicalDecl()) {
            if (isRangeCopy && fn.getNumArguments() == 4 &&
                call.getArgOperands().size() == 3 &&
                isFuncParamValue(call.getArgOperands()[0], fn, 1) &&
                isFuncParamValue(call.getArgOperands()[1], fn, 2) &&
                isFuncParamValue(call.getArgOperands()[2], fn, 3)) {
              target = callee;
              return;
            }
            if (llvm::isa<clang::CXXConstructorDecl>(cmd) &&
                call.getArgOperands().size() == fn.getNumArguments()) {
              bool allMatch = true;
              for (unsigned k = 0, e = fn.getNumArguments(); k < e; ++k)
                if (!isFuncParamValue(call.getArgOperands()[k], fn, k))
                  allMatch = false;
              if (allMatch) {
                target = callee;
                return;
              }
            }
          }
        }
        badCall = true;
      });
      if (!hasDirectCheck && !badCall && target) {
        accessors[fn] = AccessorInfo{
            Accessor::SlicePos, 0, target, {}, false, 0, false, /*indexArg=*/2,
            /*objectArg=*/1};
        added = true;
      }
    }
    if (!added)
      break;
  }

  // Register `std::basic_string_view::compare(pos1, n1, sv | cstr[, n2])`
  // wrappers that call a registered `this->substr(pos1, n1)` and then 1-arg
  // `basic_string_view::compare(basic_string_view)` (plus optional
  // `basic_string_view` ctor). Excludes 5-arg `(pos1, n1, sv, pos2, n2)`.
  for (cir::FuncOp fn : funcs) {
    if (accessors.count(fn) || fn.isDeclaration())
      continue;
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
    if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
        md->getName() != "compare" ||
        !isStdOrCudaStdRecordNamed(md->getParent(), {"basic_string_view"}) ||
        !isSupportedStdContainer(md->getParent()) ||
        accessorOf(fd) != Accessor::SlicePos)
      continue;
    unsigned numArgs = fn.getBody().front().getNumArguments();
    if (numArgs != md->getNumParams() + 1)
      continue;
    bool hasDirectCheck = false;
    bool badCall = false;
    cir::FuncOp target;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasDirectCheck = true;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      if (!call)
        return;
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup")) {
        badCall = true;
        return;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (!callee) {
        badCall = true;
        return;
      }
      if (isIdentityStdRefCastDecl(getFunctionDecl(callee)))
        return;
      auto *cmd =
          llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(callee));
      if (accessors.count(callee) &&
          accessors.lookup(callee).accessor == Accessor::SlicePos && cmd &&
          cmd->getParent()->getCanonicalDecl() ==
              md->getParent()->getCanonicalDecl() &&
          cmd->getIdentifier() && cmd->getName() == "substr" &&
          call.getArgOperands().size() == 3 &&
          isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
          isFuncParamValue(call.getArgOperands()[1], fn, 1) &&
          isFuncParamValue(call.getArgOperands()[2], fn, 2) && !target) {
        target = callee;
        return;
      }
      if (cmd && cmd->getParent()->getCanonicalDecl() ==
                     md->getParent()->getCanonicalDecl()) {
        if (llvm::isa<clang::CXXConstructorDecl>(cmd) &&
            (cmd->getNumParams() == 1 || cmd->getNumParams() == 2))
          return;
        if (cmd->isConst() && cmd->getIdentifier() &&
            cmd->getName() == "compare" && cmd->getNumParams() == 1)
          return;
      }
      badCall = true;
    });
    if (!hasDirectCheck && !badCall && target)
      accessors[fn] = AccessorInfo{Accessor::SlicePos, 0, target, {}, false};
  }

  // Register `std::basic_string::compare(pos1, n1, const basic_string & |
  // const basic_string_view & | const C *)` wrappers that delegate to a
  // registered `SlicePos` `this->compare(pos1, n1, ptr, len)` (libc++) or to a
  // registered `SlicePos` `basic_string_view(*this).substr(pos1, n1)`
  // (libstdc++). Direct checks (e.g. hardened `_LIBCPP_ASSERT_NON_NULL` on
  // `const C *`) set `hasDirectCheck` and stay untouched.
  for (cir::FuncOp fn : funcs) {
    if (accessors.count(fn) || fn.isDeclaration())
      continue;
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
    if (!md || md->isStatic() || !md->isConst() || !md->getIdentifier() ||
        md->getName() != "compare" || md->getNumParams() != 3 ||
        !isStdRecordNamed(md->getParent(), {"basic_string"}) ||
        !isSupportedStdContainer(md->getParent()) ||
        accessorOf(fd) != Accessor::SlicePos)
      continue;
    unsigned numArgs = fn.getBody().front().getNumArguments();
    if (numArgs != 4)
      continue;
    bool hasDirectCheck = false;
    bool badCall = false;
    cir::FuncOp target;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasDirectCheck = true;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      if (!call)
        return;
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup")) {
        badCall = true;
        return;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (!callee) {
        badCall = true;
        return;
      }
      if (isIdentityStdRefCastDecl(getFunctionDecl(callee)))
        return;
      auto *cmd =
          llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(callee));
      if (accessors.count(callee) &&
          accessors.lookup(callee).accessor == Accessor::SlicePos && cmd &&
          !target) {
        if (cmd->getParent()->getCanonicalDecl() ==
                md->getParent()->getCanonicalDecl() &&
            cmd->isConst() && cmd->getIdentifier() &&
            cmd->getName() == "compare" && cmd->getNumParams() == 4 &&
            call.getArgOperands().size() == 5 &&
            isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
            isFuncParamValue(call.getArgOperands()[1], fn, 1) &&
            isFuncParamValue(call.getArgOperands()[2], fn, 2)) {
          target = callee;
          return;
        }
        if (isStdOrCudaStdRecordNamed(cmd->getParent(),
                                      {"basic_string_view"}) &&
            isSupportedStdContainer(cmd->getParent()) && cmd->isConst() &&
            cmd->getIdentifier() && cmd->getName() == "substr" &&
            call.getArgOperands().size() == 3 &&
            isFuncParamValue(call.getArgOperands()[1], fn, 1) &&
            isFuncParamValue(call.getArgOperands()[2], fn, 2)) {
          target = callee;
          return;
        }
      }
      if (cmd && cmd->getParent()->getCanonicalDecl() ==
                     md->getParent()->getCanonicalDecl()) {
        if (cmd->isConst() && cmd->getIdentifier() &&
            (cmd->getName() == "data" || cmd->getName() == "size") &&
            cmd->getNumParams() == 0)
          return;
        if (llvm::isa<clang::CXXConversionDecl>(cmd) && cmd->isConst())
          return;
      }
      if (cmd &&
          isStdOrCudaStdRecordNamed(cmd->getParent(), {"basic_string_view"}) &&
          isSupportedStdContainer(cmd->getParent())) {
        if (cmd->isConst() && cmd->getIdentifier() &&
            ((cmd->getName() == "data" || cmd->getName() == "size") &&
             cmd->getNumParams() == 0))
          return;
        if (cmd->isConst() && cmd->getIdentifier() &&
            cmd->getName() == "compare" && cmd->getNumParams() == 1)
          return;
        if (llvm::isa<clang::CXXConstructorDecl>(cmd) &&
            (cmd->getNumParams() == 1 || cmd->getNumParams() == 2))
          return;
      }
      badCall = true;
    });
    if (!hasDirectCheck && !badCall && target)
      accessors[fn] = AccessorInfo{Accessor::SlicePos, 0, target, {}, false};
  }

  // Register 1-line delegating `std::basic_string` `insert` and `replace`
  // wrappers (2 passes so `libstdc++` `insert(pos, str)` -> `insert(pos, s, n)`
  // -> `replace(pos, 0, s, n)` resolves cleanly). `isSupportedStdContainer`
  // guarantees `std::char_traits<CharT>`, so `char_traits::length` is pure.
  for (unsigned pass = 0; pass < 2; ++pass) {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || fn.isDeclaration())
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || md->isConst() || !md->getIdentifier() ||
          (md->getName() != "insert" && md->getName() != "replace") ||
          !isStdRecordNamed(md->getParent(), {"basic_string"}) ||
          !isSupportedStdContainer(md->getParent()) ||
          accessorOf(fd) != Accessor::SlicePos)
        continue;
      if (fn.getBody().front().getNumArguments() != md->getNumParams() + 1)
        continue;
      unsigned otherArgIdx =
          (md->getName() == "insert" && md->getNumParams() == 2) ? 2 : 3;
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp target;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup")) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (!callee) {
          badCall = true;
          return;
        }
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            getFunctionDecl(callee));
        if (accessors.count(callee) &&
            accessors.lookup(callee).accessor == Accessor::SlicePos &&
            accessors.lookup(callee).indexArg == 1 && cmd && !target &&
            cmd->getParent()->getCanonicalDecl() ==
                md->getParent()->getCanonicalDecl() &&
            !cmd->isConst() && cmd->getIdentifier() &&
            (cmd->getName() == "insert" || cmd->getName() == "replace") &&
            call.getArgOperands().size() >= 2 &&
            isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
            isFuncParamValue(call.getArgOperands()[1], fn, 1)) {
          target = callee;
          return;
        }
        if (cmd && cmd->getIdentifier()) {
          llvm::StringRef cn = cmd->getName();
          if (cmd->isStatic() && cn == "length" &&
              isStdRecordNamed(cmd->getParent(), {"char_traits"}) &&
              call.getArgOperands().size() == 1)
            return;
          if (!cmd->isStatic() && cmd->isConst() &&
              cmd->getParent()->getCanonicalDecl() ==
                  md->getParent()->getCanonicalDecl() &&
              (cn == "data" || cn == "_M_data" || cn == "size" ||
               cn == "length") &&
              call.getArgOperands().size() == 1 &&
              isFuncParamValue(call.getArgOperands()[0], fn, otherArgIdx))
            return;
        }
        badCall = true;
      });
      if (!hasDirectCheck && !badCall && target)
        accessors[fn] = AccessorInfo{Accessor::SlicePos, 0, target, {}, false};
    }
  }

  // Register non-const `at(size_type)` wrappers (e.g. `folly::fbvector::at`)
  // that delegate directly to a registered `const at(size_type)` on the same
  // container class.
  for (cir::FuncOp fn : funcs) {
    if (accessors.count(fn) || fn.getBody().empty() ||
        fn.getBody().front().getNumArguments() != 2)
      continue;
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
    if (!md || md->isStatic() || !md->getIdentifier() ||
        md->getName() != "at" || md->getNumParams() != 1 ||
        !md->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
        !isSupportedFollyAtContainer(md->getParent()))
      continue;
    bool hasDirectCheck = false;
    bool badCall = false;
    cir::FuncOp target;
    fn.getBody().walk([&](mlir::Operation *op) {
      if (isCheckOp(op))
        hasDirectCheck = true;
      auto call = mlir::dyn_cast<cir::CallOp>(op);
      if (!call)
        return;
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() ||
          call->hasAttr("cir.share_synthetic_cleanup")) {
        badCall = true;
        return;
      }
      auto callee =
          symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (callee && accessors.count(callee) &&
          accessors.lookup(callee).accessor == Accessor::Index) {
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            getFunctionDecl(callee));
        if (cmd && cmd->getParent() == md->getParent() &&
            call.getArgOperands().size() == 2 &&
            isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
            isFuncParamValue(call.getArgOperands()[1], fn, 1) && !target) {
          target = callee;
          return;
        }
      }
      badCall = true;
    });
    if (!hasDirectCheck && !badCall && target)
      accessors[fn] = AccessorInfo{Accessor::Index, 0, target, {}, false};
  }

  // Register 0-arg member wrappers `folly::Expected::requireValueMove()` /
  // `const` that only forward `*this` to a verified static
  // `requireValueMove(Self &)` helper.
  if (!follyOptionalRequireHelpers.empty()) {
    llvm::SmallVector<cir::FuncOp, 4> moveWrappers;
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || follyOptionalRequireHelpers.count(fn) ||
          !fn.getBody().hasOneBlock() ||
          fn.getBody().front().getNumArguments() != 1)
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      if (!isFollyExpectedRequireValueMoveWrapper(fd))
        continue;
      bool ok = true;
      cir::FuncOp target;
      for (mlir::Operation &op : fn.getBody().front()) {
        if (isCheckOp(&op)) {
          ok = false;
          break;
        }
        if (mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp,
                      cir::ReturnOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(
                op))
          continue;
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(op);
            ld && !ld.getIsVolatile() && !ld.getMemOrder())
          continue;
        if (auto st = mlir::dyn_cast<cir::StoreOp>(op);
            st && !st.getIsVolatile() && !st.getMemOrder() &&
            st.getAddr().getDefiningOp<cir::AllocaOp>())
          continue;
        if (auto call = mlir::dyn_cast<cir::CallOp>(op);
            call && !call.isIndirect() && !call.getException() &&
            call.getCleanup().empty() &&
            !call->hasAttr("cir.share_synthetic_cleanup") &&
            call.getArgOperands().size() == 1 &&
            isFuncParamValue(call.getArgOperands()[0], fn, 0)) {
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (callee && follyOptionalRequireHelpers.count(callee) && !target) {
            target = callee;
            continue;
          }
        }
        ok = false;
        break;
      }
      if (ok && target)
        moveWrappers.push_back(fn);
    }
    for (cir::FuncOp fn : moveWrappers)
      follyOptionalRequireHelpers.insert(fn);
  }

  // Register folly::Optional<T>::value() and folly::Expected<V, E>::value()
  // wrappers delegating their engaged check to a verified `require_value()` /
  // `requireValue()` / `requireValueMove()` helper, and then `operator*()` /
  // `operator->()` wrappers delegating to a registered `value()`, plus
  // `folly::Expected<V, E>::error()` wrappers calling `requireError()`.
  if (!follyOptionalRequireHelpers.empty() ||
      !follyExpectedRequireErrorHelpers.empty()) {
    llvm::DenseSet<mlir::Operation *> follyOptionalValueFns;
    auto isIdentityStdCall = [&](cir::FuncOp callee) {
      const clang::FunctionDecl *cfd =
          callee ? getFunctionDecl(callee) : nullptr;
      return cfd && cfd->isInStdNamespace() && cfd->getIdentifier() &&
             (cfd->getName() == "move" || cfd->getName() == "__addressof" ||
              cfd->getName() == "addressof");
    };
    auto isExpectedBaseAccessorCall = [&](cir::CallOp call, cir::FuncOp callee,
                                          cir::FuncOp fn,
                                          llvm::StringRef memberName) {
      if (call.getArgOperands().size() != 1)
        return false;
      auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
          callee ? getFunctionDecl(callee) : nullptr);
      if (!cmd || cmd->isStatic() || cmd->getNumParams() != 0 ||
          !cmd->getIdentifier() || cmd->getName() != memberName ||
          !isInFollyExpectedDetailNamespace(cmd->getParent()->getDeclContext()))
        return false;
      mlir::Value obj = call.getArgOperands()[0];
      for (unsigned i = 0; i < 4; ++i) {
        if (auto bca = obj.getDefiningOp<cir::BaseClassAddrOp>())
          obj = bca.getDerivedAddr();
        else
          break;
      }
      return isFuncParamValue(obj, fn, 0);
    };
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || follyOptionalRequireHelpers.count(fn) ||
          follyExpectedRequireErrorHelpers.count(fn) || fn.getBody().empty() ||
          fn.getBody().front().getNumArguments() != 1)
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || md->getNumParams() != 0)
        continue;
      bool isExpected = isPrimaryFollyExpected(md->getParent());
      bool isThriftOpt = isPrimaryThriftOptionalFieldRef(md->getParent());
      bool isThriftOptBoxed =
          isPrimaryThriftOptionalBoxedFieldRef(md->getParent());
      bool isThriftUnion = isPrimaryThriftUnionFieldRef(md->getParent());
      bool isThriftDirectDeref =
          (isThriftOpt || isThriftOptBoxed || isThriftUnion) &&
          (md->getOverloadedOperator() == clang::OO_Star ||
           md->getOverloadedOperator() == clang::OO_Arrow);
      bool isValueFn = md->getIdentifier() && md->getName() == "value" &&
                       (isPrimaryFollyOptional(md->getParent()) || isExpected ||
                        isPrimaryFollyTry(md->getParent()) || isThriftOpt ||
                        isThriftOptBoxed || isThriftUnion);
      bool isErrorFn =
          md->getIdentifier() && md->getName() == "error" && isExpected;
      if (!isValueFn && !isErrorFn && !isThriftDirectDeref)
        continue;
      const auto &helperSet = isErrorFn ? follyExpectedRequireErrorHelpers
                                        : follyOptionalRequireHelpers;
      if (helperSet.empty())
        continue;
      bool hasDirectCheck = false;
      bool badCall = false;
      cir::FuncOp helper;
      fn.getBody().walk([&](mlir::Operation *op) {
        if (isCheckOp(op))
          hasDirectCheck = true;
        auto call = mlir::dyn_cast<cir::CallOp>(op);
        if (!call)
          return;
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup")) {
          badCall = true;
          return;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (callee && helperSet.count(callee)) {
          if (call.getArgOperands().size() != 1 ||
              !isFuncParamValue(call.getArgOperands()[0], fn, 0) || helper) {
            badCall = true;
            return;
          }
          helper = callee;
          return;
        }
        if (isIdentityStdCall(callee))
          return;
        if (isExpected && isExpectedBaseAccessorCall(
                              call, callee, fn, isErrorFn ? "error" : "value"))
          return;
        if (isThriftOptBoxed && callee && call.getArgOperands().size() == 1) {
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              getFunctionDecl(callee));
          auto ld = call.getArgOperands()[0].getDefiningOp<cir::LoadOp>();
          auto gm = ld ? ld.getAddr().getDefiningOp<cir::GetMemberOp>()
                       : cir::GetMemberOp();
          if (cmd && !cmd->isStatic() && cmd->getNumParams() == 0 &&
              cmd->getOverloadedOperator() == clang::OO_Star &&
              isPrimaryThriftBoxedValuePtr(cmd->getParent()) && ld &&
              !ld.getIsVolatile() && !ld.getMemOrder() && gm &&
              gm.getName() == "value_" && isFuncParamValue(gm.getAddr(), fn, 0))
            return;
        }
        if (isThriftUnion && callee && call.getArgOperands().size() == 1 &&
            isFuncParamValue(call.getArgOperands()[0], fn, 0)) {
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              getFunctionDecl(callee));
          if (cmd && !cmd->isStatic() && cmd->isConst() &&
              cmd->getNumParams() == 0 && cmd->getIdentifier() &&
              cmd->getName() == "get_value" &&
              cmd->getParent() == md->getParent())
            return;
        }
        badCall = true;
      });
      if (!hasDirectCheck && !badCall && helper) {
        accessors[fn] = AccessorInfo{isErrorFn ? Accessor::ExpectedError
                                               : Accessor::OptionalDeref,
                                     0,
                                     {},
                                     helper,
                                     false};
        if (isValueFn)
          follyOptionalValueFns.insert(fn);
      }
    }
    if (!follyOptionalValueFns.empty()) {
      for (cir::FuncOp fn : funcs) {
        if (accessors.count(fn) || follyOptionalRequireHelpers.count(fn) ||
            fn.getBody().empty() || fn.getBody().front().getNumArguments() != 1)
          continue;
        const clang::FunctionDecl *fd = getFunctionDecl(fn);
        auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
        if (!md || md->isStatic() || md->getNumParams() != 0 ||
            (!isPrimaryFollyOptional(md->getParent()) &&
             !isPrimaryFollyExpected(md->getParent()) &&
             !isPrimaryFollyTry(md->getParent()) &&
             !isPrimaryThriftOptionalFieldRef(md->getParent()) &&
             !isPrimaryThriftOptionalBoxedFieldRef(md->getParent()) &&
             !isPrimaryThriftUnionFieldRef(md->getParent())) ||
            (md->getOverloadedOperator() != clang::OO_Star &&
             md->getOverloadedOperator() != clang::OO_Arrow))
          continue;
        bool hasDirectCheck = false;
        bool badCall = false;
        cir::FuncOp target;
        fn.getBody().walk([&](mlir::Operation *op) {
          if (isCheckOp(op))
            hasDirectCheck = true;
          auto call = mlir::dyn_cast<cir::CallOp>(op);
          if (!call)
            return;
          if (call.isIndirect() || call.getException() ||
              !call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup")) {
            badCall = true;
            return;
          }
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (callee && follyOptionalValueFns.count(callee)) {
            if (call.getArgOperands().size() != 1 ||
                !isFuncParamValue(call.getArgOperands()[0], fn, 0) || target) {
              badCall = true;
              return;
            }
            target = callee;
            return;
          }
          if (isIdentityStdCall(callee))
            return;
          badCall = true;
        });
        if (!hasDirectCheck && !badCall && target)
          accessors[fn] =
              AccessorInfo{Accessor::OptionalDeref, 0, target, {}, false};
      }
    }
  }

  // Register `std::get<I>(variant)` / `std::__generic_get<I>(variant)` whose
  // body has a single verified `cir.if` throwing `std::bad_variant_access` on
  // `index() != I` / `!__holds_alternative<I>`, plus thin forwarding wrappers
  // (`std::get<T>(v)` -> `std::get<I>(v)` -> `std::__generic_get<I>(v)`).
  {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || fn.getBody().empty() ||
          fn.getBody().front().getNumArguments() != 1)
        continue;
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      if (!fd || !isInStdOrCudaStdNamespace(fd) || !fd->getIdentifier())
        continue;
      llvm::StringRef name = fd->getName();
      if (name != "get" && name != "__generic_get")
        continue;
      std::optional<uint64_t> targetIdx = stdVariantTargetIndex(fd);
      if (!targetIdx)
        continue;
      if (findRemovableVariantThrowIf(fn, *targetIdx, *symbolTable))
        accessors[fn] =
            AccessorInfo{Accessor::VariantGet, 0, {}, {}, true, *targetIdx};
    }
    for (unsigned round = 0; round < 2; ++round) {
      bool added = false;
      for (cir::FuncOp fn : funcs) {
        if (accessors.count(fn) || fn.getBody().empty() ||
            fn.getBody().front().getNumArguments() != 1)
          continue;
        const clang::FunctionDecl *fd = getFunctionDecl(fn);
        if (!fd || !isInStdOrCudaStdNamespace(fd) || !fd->getIdentifier() ||
            fd->getName() != "get")
          continue;
        std::optional<uint64_t> targetIdx = stdVariantTargetIndex(fd);
        if (!targetIdx)
          continue;
        bool hasDirectCheck = false;
        bool badCall = false;
        cir::FuncOp target;
        fn.getBody().walk([&](mlir::Operation *op) {
          if (isCheckOp(op))
            hasDirectCheck = true;
          auto call = mlir::dyn_cast<cir::CallOp>(op);
          if (!call)
            return;
          if (call.isIndirect() || call.getException() ||
              !call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup")) {
            badCall = true;
            return;
          }
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (callee && accessors.count(callee)) {
            const AccessorInfo &ci = accessors.lookup(callee);
            if (ci.accessor == Accessor::VariantGet &&
                ci.variantIndex == *targetIdx &&
                call.getArgOperands().size() == 1 &&
                isFuncParamValue(stripIdentityStdRefCasts(
                                     call.getArgOperands()[0], *symbolTable),
                                 fn, 0) &&
                !target) {
              target = callee;
              return;
            }
          }
          if (callee && isIdentityStdRefCastDecl(getFunctionDecl(callee)))
            return;
          badCall = true;
        });
        if (!hasDirectCheck && !badCall && target) {
          accessors[fn] = AccessorInfo{
              Accessor::VariantGet, 0, target, {}, false, *targetIdx};
          added = true;
        }
      }
      if (!added)
        break;
    }
  }

  // Register `folly::basic_fbstring::at(size_type)` (both `const` and
  // non-`const`) whose body calls a verified
  // `enforce<std::out_of_range>(n < size(), ...)` before `(*this)[n]`.
  {
    llvm::DenseSet<mlir::Operation *> fbstringEnforceHelpers;
    for (cir::FuncOp fn : funcs)
      if (isVerifiedFollyFBStringEnforce(fn, *symbolTable))
        fbstringEnforceHelpers.insert(fn);
    if (!fbstringEnforceHelpers.empty()) {
      for (cir::FuncOp fn : funcs) {
        if (accessors.count(fn) || fn.getBody().empty() ||
            fn.getBody().front().getNumArguments() != 2)
          continue;
        auto *md =
            llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
        if (!md || md->isStatic() || !md->getIdentifier() ||
            md->getName() != "at" || md->getNumParams() != 1 ||
            !md->getParamDecl(0)->getType()->isUnsignedIntegerType() ||
            !isPrimaryFollyFBString(md->getParent()))
          continue;
        bool hasDirectCheck = false;
        bool badCall = false;
        cir::FuncOp enforceHelper;
        fn.getBody().walk([&](mlir::Operation *op) {
          if (isCheckOp(op))
            hasDirectCheck = true;
          auto call = mlir::dyn_cast<cir::CallOp>(op);
          if (!call)
            return;
          if (call.isIndirect() || call.getException() ||
              !call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup")) {
            badCall = true;
            return;
          }
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (callee && fbstringEnforceHelpers.count(callee)) {
            if (enforceHelper || call.getArgOperands().empty()) {
              badCall = true;
              return;
            }
            // Verify `enforce`'s condition is `arg1 < this->size()` (or
            // `this->size() > arg1`).
            auto cmp = call.getArgOperands()[0].getDefiningOp<cir::CmpOp>();
            if (!cmp) {
              badCall = true;
              return;
            }
            auto matchesBounds = [&](mlir::Value idxSide, mlir::Value szSide) {
              if (!isFuncParamValue(idxSide, fn, 1))
                return false;
              auto szCall = szSide.getDefiningOp<cir::CallOp>();
              if (!szCall)
                return false;
              auto cc = classifyGuardContainerCall(szCall, *symbolTable);
              return cc && cc->member == lo::ContainerMember::Size &&
                     isFuncParamValue(cc->object, fn, 0);
            };
            bool okBounds = (cmp.getKind() == cir::CmpOpKind::lt &&
                             matchesBounds(cmp.getLhs(), cmp.getRhs())) ||
                            (cmp.getKind() == cir::CmpOpKind::gt &&
                             matchesBounds(cmp.getRhs(), cmp.getLhs()));
            if (!okBounds) {
              badCall = true;
              return;
            }
            enforceHelper = callee;
            return;
          }
          // Allow only `this->size()` and `this->operator[](arg1)`.
          if (auto cc = classifyGuardContainerCall(call, *symbolTable);
              cc && cc->member == lo::ContainerMember::Size &&
              isFuncParamValue(cc->object, fn, 0))
            return;
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              callee ? getFunctionDecl(callee) : nullptr);
          if (!cmd || cmd->getParent() != md->getParent() ||
              cmd->getOverloadedOperator() != clang::OO_Subscript ||
              call.getArgOperands().size() != 2 ||
              !isFuncParamValue(call.getArgOperands()[0], fn, 0) ||
              !isFuncParamValue(call.getArgOperands()[1], fn, 1))
            badCall = true;
        });
        if (!hasDirectCheck && !badCall && enforceHelper)
          accessors[fn] =
              AccessorInfo{Accessor::Index, 0, {}, enforceHelper, false};
      }
      // Also register `folly::basic_fbstring` `SlicePos` methods (`substr`,
      // `copy`, `compare`, `insert`) whose entry block calls a verified
      // `enforce<std::out_of_range>(pos <= size()/length(), ...)` before any
      // mutating/external call, with no other `enforce` or check ops in `fn`.
      for (cir::FuncOp fn : funcs) {
        if (accessors.count(fn) || fn.isDeclaration())
          continue;
        auto *md =
            llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
        if (!md || md->isStatic() || !md->getIdentifier() ||
            !isPrimaryFollyFBString(md->getParent()))
          continue;
        unsigned numArgs = fn.getNumArguments();
        if (numArgs != md->getNumParams() + 1)
          continue;
        llvm::StringRef name = md->getName();
        unsigned objArg = 0;
        unsigned posArg = 0;
        if (name == "substr" && md->isConst() && md->getNumParams() == 2 &&
            md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
            md->getParamDecl(1)->getType()->isUnsignedIntegerType()) {
          posArg = 1;
        } else if (name == "copy" && md->isConst() && md->getNumParams() == 3 &&
                   md->getParamDecl(0)->getType()->isPointerType() &&
                   md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
                   md->getParamDecl(2)->getType()->isUnsignedIntegerType()) {
          posArg = 3;
        } else if (name == "compare" && md->isConst() &&
                   md->getNumParams() == 4 &&
                   md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
                   md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
                   md->getParamDecl(2)->getType()->isPointerType() &&
                   md->getParamDecl(3)->getType()->isUnsignedIntegerType()) {
          posArg = 1;
        } else if (name == "insert" && !md->isConst() &&
                   md->getNumParams() == 3 &&
                   md->getParamDecl(0)->getType()->isUnsignedIntegerType()) {
          clang::QualType p1 = md->getParamDecl(1)->getType();
          clang::QualType p2 = md->getParamDecl(2)->getType();
          bool isFill = p1->isUnsignedIntegerType() && p2->isIntegerType();
          bool isPtrLen = p1->isPointerType() &&
                          p1->getPointeeType().isConstQualified() &&
                          p2->isUnsignedIntegerType();
          if (isFill || isPtrLen)
            posArg = 1;
        } else if ((name == "assign" || name == "append") && !md->isConst() &&
                   md->getNumParams() == 3 &&
                   md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
                   md->getParamDecl(2)->getType()->isUnsignedIntegerType()) {
          clang::QualType p0 = md->getParamDecl(0)->getType();
          const clang::CXXRecordDecl *p0RD =
              p0.getNonReferenceType()->getAsCXXRecordDecl();
          if (p0->isLValueReferenceType() &&
              p0.getNonReferenceType().isConstQualified() && p0RD &&
              p0RD->getCanonicalDecl() == md->getParent()->getCanonicalDecl()) {
            objArg = 1;
            posArg = 2;
          }
        }
        if (posArg == 0)
          continue;
        bool hasDirectCheck = false;
        bool badEnforce = false;
        cir::CallOp enforceCall;
        cir::FuncOp enforceHelper;
        mlir::Block *entryBlock =
            &fn.getBody().front(); // debug-ops: entry block address only
        fn.getBody().walk([&](mlir::Operation *op) {
          if (isCheckOp(op))
            hasDirectCheck = true;
          auto call = mlir::dyn_cast<cir::CallOp>(op);
          if (!call || call.isIndirect())
            return;
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (!callee || !fbstringEnforceHelpers.count(callee))
            return;
          if (enforceCall || call.getException() ||
              !call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup") ||
              call->getBlock() != entryBlock ||
              call.getArgOperands().size() == 0) {
            badEnforce = true;
            return;
          }
          auto cmp = call.getArgOperands()[0].getDefiningOp<cir::CmpOp>();
          if (!cmp) {
            badEnforce = true;
            return;
          }
          auto matchesBounds = [&](mlir::Value idxSide, mlir::Value szSide) {
            if (!isFuncParamValue(idxSide, fn, posArg))
              return false;
            if (auto ld = szSide.getDefiningOp<cir::LoadOp>()) {
              if (mlir::Value stored = getLoadedLocalSlotValue(ld, fn))
                szSide = stored;
            }
            auto szCall = szSide.getDefiningOp<cir::CallOp>();
            if (!szCall)
              return false;
            auto cc = classifyGuardContainerCall(szCall, *symbolTable);
            return cc && cc->member == lo::ContainerMember::Size &&
                   isFuncParamValue(cc->object, fn, objArg);
          };
          bool okBounds = (cmp.getKind() == cir::CmpOpKind::le &&
                           matchesBounds(cmp.getLhs(), cmp.getRhs())) ||
                          (cmp.getKind() == cir::CmpOpKind::ge &&
                           matchesBounds(cmp.getRhs(), cmp.getLhs()));
          if (!okBounds) {
            badEnforce = true;
            return;
          }
          enforceCall = call;
          enforceHelper = callee;
        });
        if (hasDirectCheck || badEnforce || !enforceCall)
          continue;
        // Verify nothing before `enforceCall` in the entry block mutates
        // non-local memory or calls anything other than
        // `this->size()/length()`.
        bool cleanPrefix = true;
        for (mlir::Operation &op : *entryBlock) {
          if (&op == enforceCall.getOperation())
            break;
          if (cir::isDebugOp(&op) ||
              mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::CmpOp,
                        cir::LifetimeStartOp, cir::LifetimeEndOp>(&op))
            continue;
          // A `cir.get_global` with memory effects stands for the
          // initializer call that LoweringPrepare puts in front of it.
          if (mlir::isa<cir::GetGlobalOp>(&op) && mlir::isMemoryEffectFree(&op))
            continue;
          if (auto ld = mlir::dyn_cast<cir::LoadOp>(&op)) {
            if (!lo::isVolatileOrAtomic(ld) &&
                ld.getAddr().getDefiningOp<cir::AllocaOp>())
              continue;
            cleanPrefix = false;
            break;
          }
          if (auto st = mlir::dyn_cast<cir::StoreOp>(&op)) {
            if (!lo::isVolatileOrAtomic(st) &&
                st.getAddr().getDefiningOp<cir::AllocaOp>())
              continue;
            cleanPrefix = false;
            break;
          }
          if (auto c = mlir::dyn_cast<cir::CallOp>(&op)) {
            if (!c.isIndirect() && !c.getException() &&
                c.getCleanup().empty()) {
              auto cc = classifyGuardContainerCall(c, *symbolTable);
              if (cc && cc->member == lo::ContainerMember::Size &&
                  isFuncParamValue(cc->object, fn, objArg))
                continue;
            }
          }
          cleanPrefix = false;
          break;
        }
        if (cleanPrefix) {
          AccessorInfo info;
          info.accessor = Accessor::SlicePos;
          info.eraseHelper = enforceHelper;
          info.indexArg = posArg;
          info.objectArg = objArg;
          accessors[fn] = info;
        }
      }
      // Register 1-line `folly::basic_fbstring` delegating wrappers:
      //   `compare(pos1, n1, const basic_fbstring &)` -> `compare(pos1, n1, s,
      //   n2)` `compare(pos1, n1, const value_type *)`     -> `compare(pos1,
      //   n1, s, n2)` `insert(pos, const value_type *)`           ->
      //   `insert(pos, s, n)`
      // Requires standard `std::char_traits` so `traitsLength(s)` cannot mutate
      // `this` before the delegated call.
      auto hasStdCharTraits = [](const clang::CXXRecordDecl *rd) {
        auto *spec =
            llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                rd);
        if (!spec || spec->getTemplateArgs().size() < 2 ||
            spec->getTemplateArgs()[0].getKind() !=
                clang::TemplateArgument::Type ||
            spec->getTemplateArgs()[1].getKind() !=
                clang::TemplateArgument::Type)
          return false;
        clang::QualType charTy =
            spec->getTemplateArgs()[0].getAsType().getCanonicalType();
        if (!charTy->isAnyCharacterType())
          return false;
        auto *trSpec =
            llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                spec->getTemplateArgs()[1].getAsType()->getAsCXXRecordDecl());
        return trSpec && isStdRecordNamed(trSpec, {"char_traits"}) &&
               trSpec->getTemplateArgs().size() == 1 &&
               trSpec->getTemplateArgs()[0].getKind() ==
                   clang::TemplateArgument::Type &&
               trSpec->getTemplateArgs()[0].getAsType().getCanonicalType() ==
                   charTy;
      };
      for (cir::FuncOp fn : funcs) {
        if (accessors.count(fn) || fn.isDeclaration())
          continue;
        auto *md =
            llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
        if (!md || md->isStatic() || !md->getIdentifier() ||
            !isPrimaryFollyFBString(md->getParent()) ||
            !hasStdCharTraits(md->getParent()) ||
            fn.getNumArguments() != md->getNumParams() + 1)
          continue;
        llvm::StringRef name = md->getName();
        bool isCompareDel =
            name == "compare" && md->isConst() && md->getNumParams() == 3 &&
            md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
            md->getParamDecl(1)->getType()->isUnsignedIntegerType() &&
            ((md->getParamDecl(2)->getType()->isPointerType() &&
              md->getParamDecl(2)
                  ->getType()
                  ->getPointeeType()
                  .isConstQualified()) ||
             (md->getParamDecl(2)
                  ->getType()
                  .getNonReferenceType()
                  ->getAsCXXRecordDecl() &&
              md->getParamDecl(2)
                      ->getType()
                      .getNonReferenceType()
                      ->getAsCXXRecordDecl()
                      ->getCanonicalDecl() ==
                  md->getParent()->getCanonicalDecl()));
        bool isInsertDel =
            name == "insert" && !md->isConst() && md->getNumParams() == 2 &&
            md->getParamDecl(0)->getType()->isUnsignedIntegerType() &&
            ((md->getParamDecl(1)->getType()->isPointerType() &&
              md->getParamDecl(1)
                  ->getType()
                  ->getPointeeType()
                  .isConstQualified()) ||
             (md->getParamDecl(1)
                  ->getType()
                  .getNonReferenceType()
                  ->getAsCXXRecordDecl() &&
              md->getParamDecl(1)
                      ->getType()
                      .getNonReferenceType()
                      ->getAsCXXRecordDecl()
                      ->getCanonicalDecl() ==
                  md->getParent()->getCanonicalDecl()));
        if (!isCompareDel && !isInsertDel)
          continue;
        unsigned otherArgIdx = isInsertDel ? 2 : 3;
        bool hasDirectCheck = false;
        bool badOp = false;
        cir::FuncOp target;
        fn.getBody().walk([&](mlir::Operation *op) {
          if (isCheckOp(op))
            hasDirectCheck = true;
          auto call = mlir::dyn_cast<cir::CallOp>(op);
          if (!call)
            return;
          if (call.isIndirect() || call.getException() ||
              !call.getCleanup().empty() ||
              call->hasAttr("cir.share_synthetic_cleanup")) {
            badOp = true;
            return;
          }
          auto callee =
              symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
          if (callee && accessors.count(callee)) {
            const AccessorInfo &ci = accessors.lookup(callee);
            auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
                getFunctionDecl(callee));
            if (!target && ci.accessor == Accessor::SlicePos &&
                ci.indexArg == 1 && cmd &&
                cmd->getParent() == md->getParent() && cmd->getIdentifier() &&
                cmd->getName() == name && call.getArgOperands().size() >= 2 &&
                isFuncParamValue(call.getArgOperands()[0], fn, 0) &&
                isFuncParamValue(call.getArgOperands()[1], fn, 1)) {
              target = callee;
              return;
            }
          }
          // Allow read-only `str.data()` / `str.size()` (on arg 3) and
          // `traitsLength(s)` (static helper on the same `basic_fbstring`).
          auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
              callee ? getFunctionDecl(callee) : nullptr);
          if (cmd && cmd->getParent() == md->getParent() &&
              cmd->getIdentifier()) {
            llvm::StringRef cn = cmd->getName();
            if (cmd->isStatic() && cn == "traitsLength" &&
                call.getArgOperands().size() == 1)
              return;
            if (!cmd->isStatic() && cmd->isConst() &&
                (cn == "data" || cn == "size" || cn == "length") &&
                call.getArgOperands().size() == 1 &&
                isFuncParamValue(call.getArgOperands()[0], fn, otherArgIdx))
              return;
          }
          badOp = true;
        });
        if (!hasDirectCheck && !badOp && target) {
          AccessorInfo info;
          info.accessor = Accessor::SlicePos;
          info.delegateTarget = target;
          info.indexArg = 1;
          accessors[fn] = info;
        }
      }
    }
  }

  // Register 1-call `std::queue` / `std::stack` / `std::priority_queue`
  // delegating wrappers: `libc++` `<queue>` / `<stack>` put zero asserts
  // directly inside `queue::{front,back,pop}`, `stack::{top,pop}`, and
  // `priority_queue::top`, instead delegating to
  // `this->c.{front,back,pop_front,pop_back}()`.
  if (!accessors.empty()) {
    for (cir::FuncOp fn : funcs) {
      if (accessors.count(fn) || fn.isDeclaration() ||
          !fn.getBody().hasOneBlock())
        continue;
      auto *md =
          llvm::dyn_cast_or_null<clang::CXXMethodDecl>(getFunctionDecl(fn));
      if (!md || md->isStatic() || !md->getIdentifier() ||
          !isPrimaryStdContainerAdaptor(md->getParent()) ||
          fn.getNumArguments() != 1)
        continue;
      Accessor acc = accessorOf(md);
      if (acc != Accessor::Front && acc != Accessor::Back)
        continue;
      llvm::StringRef adaptName = md->getParent()->getName();
      llvm::StringRef methName = md->getName();
      llvm::StringRef expectedInner;
      if (adaptName == "queue") {
        if (methName == "front")
          expectedInner = "front";
        else if (methName == "back")
          expectedInner = "back";
        else if (methName == "pop")
          expectedInner = "pop_front";
      } else if (adaptName == "stack") {
        if (methName == "top")
          expectedInner = "back";
        else if (methName == "pop")
          expectedInner = "pop_back";
      } else if (adaptName == "priority_queue" && methName == "top") {
        expectedInner = "front";
      }
      if (expectedInner.empty())
        continue;
      auto *adaptSpec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
          md->getParent());
      if (!adaptSpec || adaptSpec->getTemplateArgs().size() < 2 ||
          adaptSpec->getTemplateArgs()[1].getKind() !=
              clang::TemplateArgument::Type)
        continue;
      const clang::CXXRecordDecl *underlyingRD = adaptSpec->getTemplateArgs()[1]
                                                     .getAsType()
                                                     .getCanonicalType()
                                                     ->getAsCXXRecordDecl();
      if (!underlyingRD)
        continue;
      bool badOp = false;
      cir::FuncOp target;
      for (mlir::Operation &op : fn.getBody().front()) {
        if (isCheckOp(&op)) {
          badOp = true;
          break;
        }
        if (cir::isDebugOp(&op) ||
            mlir::isa<cir::AllocaOp, cir::GetMemberOp, cir::CastOp,
                      cir::ReturnOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(
                &op))
          continue;
        if (auto ld = mlir::dyn_cast<cir::LoadOp>(&op)) {
          if (!lo::isVolatileOrAtomic(ld) &&
              ld.getAddr().getDefiningOp<cir::AllocaOp>())
            continue;
          badOp = true;
          break;
        }
        if (auto st = mlir::dyn_cast<cir::StoreOp>(&op)) {
          if (!lo::isVolatileOrAtomic(st) &&
              st.getAddr().getDefiningOp<cir::AllocaOp>())
            continue;
          badOp = true;
          break;
        }
        auto call = mlir::dyn_cast<cir::CallOp>(&op);
        if (!call || target || call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() ||
            call->hasAttr("cir.share_synthetic_cleanup") ||
            call.getArgOperands().size() != 1) {
          badOp = true;
          break;
        }
        auto callee =
            symbolTable->lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        if (!callee || !accessors.count(callee)) {
          badOp = true;
          break;
        }
        const AccessorInfo &ci = accessors.lookup(callee);
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            getFunctionDecl(callee));
        if (ci.accessor != acc || !cmd || cmd->isStatic() ||
            !cmd->getIdentifier() || cmd->getName() != expectedInner ||
            cmd->getParent()->getCanonicalDecl() !=
                underlyingRD->getCanonicalDecl()) {
          badOp = true;
          break;
        }
        auto gm = call.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>();
        if (!gm || gm.getName() != "c" ||
            !isFuncParamValue(gm.getAddr(), fn, 0)) {
          badOp = true;
          break;
        }
        target = callee;
      }
      if (!badOp && target) {
        AccessorInfo info;
        info.accessor = acc;
        info.delegateTarget = target;
        accessors[fn] = info;
      }
    }
  }

  if (!accessors.empty()) {
    mlir::DataLayout dl(module);
    mlir::SymbolTableCollection symbols;
    // The loop analysis reads small callees' bodies to see that they write
    // nothing of the caller's. front() and back() only read: a loop that
    // calls them still keeps its containers' sizes.
    lo::CalleeFacts facts;
    for (const auto &[fn, info] : accessors) {
      if (info.accessor != Accessor::Front && info.accessor != Accessor::Back)
        continue;
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
          getFunctionDecl(mlir::cast<cir::FuncOp>(fn)));
      // Only read-only observers (`front`, `back`, `top`) are memory-free;
      // mutating accessors mapped to `Front`/`Back` (`pop_back`, `pop_front`,
      // `pop`) shrink the container and must invalidate loop size bounds.
      if (!md || !md->getIdentifier() ||
          (md->getName() != "front" && md->getName() != "back" &&
           md->getName() != "top"))
        continue;
      // Never assume a legacy pre-C++11 COW libstdc++ basic_string front() or
      // back() (plain `namespace std`, not `std::__cxx11`) is memory-free:
      // non-const overloads unshare via `_M_leak()` -> `::operator new`.
      if (md->getParent() && md->getParent()->getIdentifier() &&
          md->getParent()->getName() == "basic_string") {
        const auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(
            md->getParent()->getDeclContext());
        if (ns && !ns->isInline() && ns->isStdNamespace())
          continue;
      }
      facts.memoryFree[fn] = true;
    }
    lo::LoopAnalysis::calleeFacts = &facts;
    auto isExplicitOptNone = [&](cir::FuncOp fn) {
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      return fd && fd->hasAttr<clang::OptimizeNoneAttr>();
    };
    for (cir::FuncOp fn : funcs)
      if (!accessors.count(fn) && !isExplicitOptNone(fn))
        proveElementAccesses(fn, dl, symbols);
    lo::LoopAnalysis::calleeFacts = nullptr;
  }

  if (stringViewCtors.empty())
    return;
  for (cir::FuncOp fn : funcs) {
    const clang::FunctionDecl *fd = getFunctionDecl(fn);
    if (!fd || !fd->hasAttr<clang::OptimizeNoneAttr>())
      redirectBoundedCalls(fn, mlir::Value());
  }
}

} // namespace

std::unique_ptr<Pass> mlir::createLibcxxRedundantChecksPass() {
  return std::make_unique<LibcxxRedundantChecksPass>();
}

std::unique_ptr<Pass>
mlir::createLibcxxRedundantChecksPass(clang::ASTContext *astCtx) {
  return std::make_unique<LibcxxRedundantChecksPass>(astCtx);
}
