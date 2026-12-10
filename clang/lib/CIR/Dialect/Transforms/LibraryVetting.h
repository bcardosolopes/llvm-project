//===- LibraryVetting.h - Shared primary-template library vetting -*- C++ -*-=//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Sibling to StdLibraryModel.h:
// - StdLibraryModel describes WHAT library code does.
// - LibraryVetting decides WHETHER a resolved callee or record really belongs
//   to that library's primary class template (never a user ADL overload, a
//   free function in a reopened library namespace, an explicit class or member
//   specialization, a user partial specialization, or an out-of-class friend
//   definition).
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_LIBRARYVETTING_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_LIBRARYVETTING_H

#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclFriend.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Casting.h"

namespace cir::stdlib {

/// True when `d` is declared directly inside top-level `nsChain` (outermost
/// first, e.g. `{"folly", "f14", "detail"}`), skipping inline namespaces, with
/// the outermost parent being the translation unit.
inline bool
isInExactTopLevelNamespace(const clang::Decl *d,
                           llvm::ArrayRef<llvm::StringRef> nsChain) {
  if (!d || nsChain.empty())
    return false;
  const clang::DeclContext *dc = d->getDeclContext()->getRedeclContext();
  for (auto it = nsChain.rbegin(), end = nsChain.rend(); it != end; ++it) {
    bool matched = false;
    while (auto *ns = llvm::dyn_cast_or_null<clang::NamespaceDecl>(dc)) {
      if (ns->isInline()) {
        dc = ns->getParent()->getRedeclContext();
        continue;
      }
      if (!ns->getIdentifier() || ns->getName() != *it)
        return false;
      dc = ns->getParent()->getRedeclContext();
      matched = true;
      break;
    }
    if (!matched)
      return false;
  }
  return dc && dc->isTranslationUnit();
}

/// True when `spec` is an implicit instantiation of a primary
/// `ClassTemplateDecl` (never an explicit specialization and never a
/// `ClassTemplatePartialSpecializationDecl`).
inline bool isPrimaryClassTemplateInstantiation(
    const clang::ClassTemplateSpecializationDecl *spec) {
  return spec && !spec->isExplicitSpecialization() &&
         llvm::isa<clang::ClassTemplateDecl *>(
             spec->getSpecializedTemplateOrPartial());
}

/// True when `rd` is an implicit instantiation of a primary class template
/// declared directly inside top-level `nsChain` (and named `expectedName` when
/// non-empty). Rejects explicit class specializations, partial specializations,
/// and non-template records in reopened namespaces.
inline bool
isPrimaryClassTemplateInstInNamespace(const clang::CXXRecordDecl *rd,
                                      llvm::ArrayRef<llvm::StringRef> nsChain,
                                      llvm::StringRef expectedName = {}) {
  if (!rd)
    return false;
  if (!expectedName.empty() &&
      (!rd->getIdentifier() || rd->getName() != expectedName))
    return false;
  auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
  if (!isPrimaryClassTemplateInstantiation(spec))
    return false;
  return isInExactTopLevelNamespace(rd, nsChain);
}

/// True when `fd` is an un-specialized member method OR in-class hidden friend
/// instantiated from a primary class template (never an explicit member or
/// function specialization, never an explicit or partial class specialization,
/// never an out-of-class friend definition, and never a free function in a
/// user or reopened library namespace). Sets `outOwnerRD` to the instantiated
/// owning class when returning true.
inline bool isPrimaryTemplateClassOp(const clang::FunctionDecl *fd,
                                     const clang::CXXRecordDecl *&outOwnerRD) {
  outOwnerRD = nullptr;
  if (!fd)
    return false;
  if (fd->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization)
    return false;
  const clang::FunctionDecl *defFD = fd->getDefinition();
  const clang::FunctionDecl *checkFD = defFD ? defFD : fd;
  if (checkFD->getTemplateSpecializationKind() ==
      clang::TSK_ExplicitSpecialization)
    return false;

  const clang::FunctionDecl *patFD = checkFD->getTemplateInstantiationPattern();
  if (!patFD)
    return false;

  // Determine the owning record in both the template pattern and the
  // instantiation. For hidden friends, require BOTH pattern and defining
  // declaration to be lexically inside their owning class (rejecting
  // out-of-class friend definitions and reopened-namespace free functions).
  const clang::CXXRecordDecl *patOwner = nullptr;
  const clang::CXXRecordDecl *instOwner = nullptr;
  if (const auto *patMD = llvm::dyn_cast<clang::CXXMethodDecl>(patFD)) {
    const auto *instMD = llvm::dyn_cast<clang::CXXMethodDecl>(checkFD);
    if (!instMD)
      return false;
    patOwner = patMD->getParent();
    instOwner = instMD->getParent();
  } else if (patFD->getFriendObjectKind() != clang::Decl::FOK_None &&
             checkFD->getFriendObjectKind() != clang::Decl::FOK_None) {
    patOwner = llvm::dyn_cast_or_null<clang::CXXRecordDecl>(
        patFD->getLexicalDeclContext());
    instOwner = llvm::dyn_cast_or_null<clang::CXXRecordDecl>(
        checkFD->getLexicalDeclContext());
  }
  if (!patOwner || !instOwner)
    return false;

  // Reject partial specializations on the pattern side.
  if (llvm::isa<clang::ClassTemplatePartialSpecializationDecl>(patOwner))
    return false;
  const clang::ClassTemplateDecl *primaryTpl =
      patOwner->getDescribedClassTemplate();
  if (!primaryTpl)
    return false;

  // Require the instantiated owner to be a primary-template instantiation of
  // that exact primary `ClassTemplateDecl`.
  auto *spec =
      llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(instOwner);
  if (!isPrimaryClassTemplateInstantiation(spec))
    return false;
  if (spec->getSpecializedTemplate()->getCanonicalDecl() !=
      primaryTpl->getCanonicalDecl())
    return false;

  outOwnerRD = instOwner;
  return true;
}

/// True when `fd` is an un-specialized member method belonging to
/// `expectedOwnerRD` (or one of its bases). When the owning record is a
/// `ClassTemplateSpecializationDecl`, requires it to be a primary-template
/// instantiation and, for non-implicit members, requires
/// `isPrimaryTemplateClassOp` (rejecting explicit member specializations,
/// explicit/partial class specializations, and out-of-line specializations).
inline bool isVettedLibraryMember(const clang::FunctionDecl *fd,
                                  const clang::CXXRecordDecl *expectedOwnerRD) {
  if (!fd || !expectedOwnerRD)
    return false;
  if (fd->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization)
    return false;
  if (const auto *defFD = fd->getDefinition();
      defFD && defFD->getTemplateSpecializationKind() ==
                   clang::TSK_ExplicitSpecialization)
    return false;
  const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd);
  if (!md)
    return false;
  const clang::CXXRecordDecl *ownerRD = md->getParent();
  if (!ownerRD)
    return false;
  const clang::CXXRecordDecl *oCan = ownerRD->getCanonicalDecl();
  const clang::CXXRecordDecl *eCan = expectedOwnerRD->getCanonicalDecl();
  if (oCan != eCan && !(eCan->hasDefinition() && oCan->hasDefinition() &&
                        eCan->isDerivedFrom(oCan)))
    return false;
  if (const auto *spec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(ownerRD)) {
    if (!isPrimaryClassTemplateInstantiation(spec))
      return false;
    if (!md->isImplicit()) {
      const clang::CXXRecordDecl *patOwner = nullptr;
      if (!isPrimaryTemplateClassOp(fd, patOwner) ||
          patOwner->getCanonicalDecl() != oCan)
        return false;
    }
  }
  return true;
}

/// True when `fd` is a vetted F14 iterator equality operator (`operator==` or
/// `operator!=`): an un-specialized member or in-class hidden friend of
/// `iterRD` (a primary template in top-level `folly::f14::detail`) or of its
/// primary `folly::detail::IteratorFacade` base class template.
inline bool isVettedFollyIterClassOp(const clang::FunctionDecl *fd,
                                     const clang::CXXRecordDecl *iterRD) {
  if (!fd || !iterRD)
    return false;
  const clang::CXXRecordDecl *ownerRD = nullptr;
  if (!isPrimaryTemplateClassOp(fd, ownerRD))
    return false;
  const clang::CXXRecordDecl *oCan = ownerRD->getCanonicalDecl();
  const clang::CXXRecordDecl *iCan = iterRD->getCanonicalDecl();
  if (oCan != iCan && !(iCan->hasDefinition() && oCan->hasDefinition() &&
                        iCan->isDerivedFrom(oCan)))
    return false;
  if (isInExactTopLevelNamespace(ownerRD, {"folly", "f14", "detail"}))
    return true;
  if (ownerRD->getIdentifier() && ownerRD->getName() == "IteratorFacade" &&
      isInExactTopLevelNamespace(ownerRD, {"folly", "detail"}))
    return true;
  return false;
}

/// Belt-and-braces AST check that comparing two values of enum type `enumTy`
/// with `op` (`OO_EqualEqual` or `OO_Less`, and for `std::equal_to<E>` /
/// `std::less<E>` via `cmpObjTy`) invokes only the built-in integer enum
/// comparison and zero user-declared `operator==`/`operator<` overloads.
inline bool isStatelessEnumComparison(clang::QualType enumTy,
                                      clang::QualType cmpObjTy,
                                      clang::ASTContext &ast,
                                      clang::OverloadedOperatorKind op) {
  const auto *et = enumTy.getCanonicalType()->getAs<clang::EnumType>();
  if (!et)
    return false;
  const clang::EnumDecl *ed = et->getDecl();
  if (!ed || !ed->isComplete())
    return false;

  // Check both the requested operator (`==` or `<`) AND C++20 `operator<=>`
  // (from which `<` and relational comparisons synthesize).
  clang::DeclarationName opNames[2] = {
      ast.DeclarationNames.getCXXOperatorName(op),
      ast.DeclarationNames.getCXXOperatorName(clang::OO_Spaceship),
  };

  auto funcCouldMatchEnum = [&](const clang::FunctionDecl *fn) -> bool {
    if (!fn || fn->isDeleted())
      return false;
    for (const clang::ParmVarDecl *p : fn->parameters()) {
      clang::QualType pt = p->getType()
                               .getNonReferenceType()
                               .getCanonicalType()
                               .getUnqualifiedType();
      if (pt == et->getCanonicalTypeInternal().getUnqualifiedType())
        return true;
      if (const auto *crd = pt->getAsCXXRecordDecl();
          crd && crd->hasDefinition()) {
        for (const clang::CXXConstructorDecl *ctor : crd->ctors()) {
          if (ctor->isDeleted() || ctor->isExplicit() ||
              ctor->getMinRequiredArguments() > 1 || ctor->getNumParams() == 0)
            continue;
          clang::QualType cpt = ctor->getParamDecl(0)
                                    ->getType()
                                    .getNonReferenceType()
                                    .getCanonicalType()
                                    .getUnqualifiedType();
          if (cpt == et->getCanonicalTypeInternal().getUnqualifiedType() ||
              (!ed->isScoped() && cpt->isArithmeticType()))
            return true;
        }
      }
    }
    return false;
  };

  llvm::SmallPtrSet<const clang::DeclContext *, 16> visitedContexts;
  auto checkContext = [&](auto &&self, const clang::DeclContext *dc,
                          bool rejectAnyTemplate, unsigned depth = 0) -> bool {
    if (!dc || depth > 6)
      return depth <= 6;
    const clang::DeclContext *rdc = dc->getRedeclContext();
    if (!visitedContexts.insert(rdc).second)
      return true;
    for (clang::DeclarationName opName : opNames) {
      for (const clang::NamedDecl *nd : rdc->lookup(opName)) {
        // Unwrap `UsingShadowDecl` (e.g. `namespace N { using Impl::operator==;
        // }`) so operators imported by using-declarations are never missed!
        const clang::NamedDecl *u = nd->getUnderlyingDecl();
        if (llvm::isa<clang::FunctionTemplateDecl>(u)) {
          if (rejectAnyTemplate)
            return false;
          const auto *ftd = llvm::cast<clang::FunctionTemplateDecl>(u);
          for (const clang::FunctionDecl *sp : ftd->specializations())
            if (funcCouldMatchEnum(sp))
              return false;
          continue;
        }
        if (const auto *fd = llvm::dyn_cast<clang::FunctionDecl>(u)) {
          if (funcCouldMatchEnum(fd))
            return false;
          continue;
        }
        // Fail closed on any unexpected shadow/unresolved decl naming `opName`.
        if (llvm::isa<clang::UsingShadowDecl>(nd))
          return false;
      }
    }
    // Also follow `using namespace X;` directives in `rdc` so operators brought
    // into scope via using-directives are inspected too!
    for (const clang::UsingDirectiveDecl *ud : rdc->using_directives()) {
      if (const clang::NamespaceDecl *nom = ud->getNominatedNamespace())
        if (!self(self, nom, /*rejectAnyTemplate=*/true, depth + 1))
          return false;
    }
    return true;
  };

  // 1. If nested inside a class, check the class (including hidden friends).
  const clang::DeclContext *dc = ed->getDeclContext();
  while (dc && llvm::isa<clang::CXXRecordDecl>(dc)) {
    const auto *crd = llvm::cast<clang::CXXRecordDecl>(dc);
    if (!checkContext(checkContext, crd, /*rejectAnyTemplate=*/true))
      return false;
    if (crd->hasDefinition()) {
      for (const clang::FriendDecl *fr : crd->getDefinition()->friends()) {
        if (const clang::NamedDecl *fd = fr->getFriendDecl()) {
          if (fd->getDeclName() == opNames[0] ||
              fd->getDeclName() == opNames[1])
            return false;
        }
      }
    }
    dc = dc->getParent();
  }

  // 2. Walk enclosing namespaces up to TranslationUnitDecl, also checking each
  //    enclosing namespace's anonymous namespace (where TU/parent-scope unnamed
  //    `operator==`/`operator<`/`operator<=>` live).
  for (const clang::DeclContext *ns = ed->getEnclosingNamespaceContext();
       ns != nullptr; ns = ns->getParent()) {
    bool isTU = ns->isTranslationUnit();
    if (!checkContext(checkContext, ns, /*rejectAnyTemplate=*/!isTU))
      return false;
    const clang::NamespaceDecl *anon = nullptr;
    if (const auto *tu = llvm::dyn_cast<clang::TranslationUnitDecl>(ns))
      anon = tu->getAnonymousNamespace();
    else if (const auto *nsd = llvm::dyn_cast<clang::NamespaceDecl>(ns))
      anon = nsd->getAnonymousNamespace();
    if (anon && !checkContext(checkContext, anon, /*rejectAnyTemplate=*/!isTU))
      return false;
    if (isTU)
      break;
  }

  // 3. Belt-and-braces (fail-closed): `cmpObjTy` MUST be a complete record
  //    type whose instantiated `operator()` bodies (on `crd` and any bases)
  //    contain zero `CallExpr`s (including C++20 rewritten
  //    `CXXRewrittenBinaryOperator` semantic forms). Missing `cmpObjTy` or an
  //    incomplete comparator record fails closed.
  if (cmpObjTy.isNull())
    return false;
  const auto *crd = cmpObjTy.getCanonicalType()->getAsCXXRecordDecl();
  if (!crd || !crd->hasDefinition())
    return false;
  struct CallFinder : clang::RecursiveASTVisitor<CallFinder> {
    bool foundCall = false;
    bool shouldVisitImplicitCode() const { return true; }
    bool VisitCallExpr(clang::CallExpr *) {
      foundCall = true;
      return false;
    }
  };
  auto checkRecordCalls = [&](auto &&self, const clang::CXXRecordDecl *r,
                              unsigned depth = 0) -> bool {
    if (!r || !r->hasDefinition() || depth > 4)
      return false;
    for (const clang::CXXMethodDecl *m : r->getDefinition()->methods()) {
      if (m->getOverloadedOperator() == clang::OO_Call && m->hasBody()) {
        CallFinder cf;
        cf.TraverseStmt(m->getBody());
        if (cf.foundCall)
          return false;
      }
    }
    for (const clang::CXXBaseSpecifier &base : r->getDefinition()->bases()) {
      if (const auto *brd = base.getType()->getAsCXXRecordDecl())
        if (!self(self, brd, depth + 1))
          return false;
    }
    return true;
  };
  return checkRecordCalls(checkRecordCalls, crd);
}
} // namespace cir::stdlib

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_LIBRARYVETTING_H
