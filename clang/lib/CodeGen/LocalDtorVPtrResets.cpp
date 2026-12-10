//===--- LocalDtorVPtrResets.cpp - Destructor vptr resets local to a TU ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CodeGen/LocalDtorVPtrResets.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclObjC.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/Basic/TargetInfo.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/CommandLine.h"

using namespace clang;
using namespace CodeGen;

static llvm::cl::opt<bool> ClSkipLocalDtorVPtrResets(
    "skip-local-dtor-vptr-resets", llvm::cl::Hidden, llvm::cl::init(false),
    llvm::cl::desc("Do not emit the stores by which a destructor resets the "
                   "vtable pointers of its object, for a class that no other "
                   "translation unit can name and that no class of this "
                   "translation unit derives from"));

bool CodeGen::skipLocalDtorVPtrResets() { return ClSkipLocalDtorVPtrResets; }

static bool hasLocalRoot(const Decl *D, unsigned Depth);
static bool argHasLocalRoot(const TemplateArgument &Arg, unsigned Depth);

// Whether the type T names an entity that is unique to this translation unit.
static bool typeHasLocalRoot(QualType T, unsigned Depth) {
  if (T.isNull() || Depth > 16)
    return false;
  T = T.getCanonicalType();
  if (const auto *PT = T->getAs<PointerType>())
    return typeHasLocalRoot(PT->getPointeeType(), Depth + 1);
  if (const auto *RT = T->getAs<ReferenceType>())
    return typeHasLocalRoot(RT->getPointeeType(), Depth + 1);
  if (const auto *MPT = T->getAs<MemberPointerType>()) {
    const CXXRecordDecl *Class = MPT->getMostRecentCXXRecordDecl();
    return typeHasLocalRoot(MPT->getPointeeType(), Depth + 1) ||
           (Class && hasLocalRoot(Class, Depth + 1));
  }
  if (const auto *AT = dyn_cast<ArrayType>(T.getTypePtr()))
    return typeHasLocalRoot(AT->getElementType(), Depth + 1);
  if (const auto *FT = T->getAs<FunctionProtoType>())
    return typeHasLocalRoot(FT->getReturnType(), Depth + 1) ||
           llvm::any_of(FT->getParamTypes(), [&](QualType P) {
             return typeHasLocalRoot(P, Depth + 1);
           });
  if (const TagDecl *TD = T->getAsTagDecl())
    return hasLocalRoot(TD, Depth + 1);
  return false;
}

// Whether D is a function or variable at namespace scope that is static
// without an internal_linkage attribute: like a C static, it is a different
// entity in each translation unit.
static bool isStaticAtNamespaceScope(const Decl *D) {
  const auto *VD = dyn_cast<VarDecl>(D);
  const auto *FD = dyn_cast<FunctionDecl>(D);
  if (!(VD && VD->getStorageClass() == SC_Static) &&
      !(FD && FD->getStorageClass() == SC_Static))
    return false;
  return !D->hasAttr<InternalLinkageAttr>() &&
         D->getDeclContext()->getRedeclContext()->isFileContext();
}

static bool argHasLocalRoot(const TemplateArgument &Arg, unsigned Depth) {
  switch (Arg.getKind()) {
  case TemplateArgument::Type:
    return typeHasLocalRoot(Arg.getAsType(), Depth);
  case TemplateArgument::Declaration: {
    const ValueDecl *VD = Arg.getAsDecl();
    return hasLocalRoot(VD, Depth + 1) || isStaticAtNamespaceScope(VD);
  }
  case TemplateArgument::Template:
  case TemplateArgument::TemplateExpansion:
    if (const TemplateDecl *TD =
            Arg.getAsTemplateOrTemplatePattern().getAsTemplateDecl())
      return hasLocalRoot(TD, Depth + 1);
    return false;
  case TemplateArgument::Pack:
    return llvm::any_of(Arg.pack_elements(), [&](const TemplateArgument &A) {
      return argHasLocalRoot(A, Depth);
    });
  default:
    return false;
  }
}

// Whether the definition of FD, and so every class and lambda in its body,
// belongs to this translation unit alone: FD names an entity unique to it, is
// static at namespace scope, or has one definition in the program because it
// is externally visible and neither inline nor a template. An internal_linkage
// attribute or a type with internal linkage in FD's signature makes FD a
// different function in each translation unit in name only, so neither counts.
static bool isUniqueFunction(const FunctionDecl *FD, unsigned Depth) {
  if (hasLocalRoot(cast<Decl>(FD->getDeclContext()), Depth + 1))
    return true;
  if (const TemplateArgumentList *Args = FD->getTemplateSpecializationArgs())
    if (llvm::any_of(Args->asArray(), [&](const TemplateArgument &A) {
          return argHasLocalRoot(A, Depth + 1);
        }))
      return true;
  if (FD->hasAttr<InternalLinkageAttr>() || FD->isWeak())
    return false;
  if (isStaticAtNamespaceScope(FD))
    return true;
  return !FD->isInlined() &&
         FD->getTemplatedKind() == FunctionDecl::TK_NonTemplate &&
         FD->isExternallyVisible();
}

// Whether D belongs to this translation unit alone: D is in an anonymous
// namespace; is declared in the body of a function that isUniqueFunction
// accepts; is a class without a name at namespace scope (not a lambda); is a
// specialization with such a template argument; or is a member of a class
// that qualifies. An internal_linkage attribute gives a class internal
// linkage, but every translation unit that includes the class's definition
// names the same class, so it is not a root.
static bool hasLocalRoot(const Decl *D, unsigned Depth) {
  if (Depth > 16 || isa<TranslationUnitDecl>(D))
    return false;
  if (D->isInAnonymousNamespace())
    return true;
  const DeclContext *DC = D->getDeclContext();
  if (const auto *FD = dyn_cast<FunctionDecl>(DC))
    return isUniqueFunction(FD, Depth + 1);
  if (isa<BlockDecl, CapturedDecl>(DC))
    return hasLocalRoot(cast<Decl>(DC), Depth + 1);
  if (const auto *Tag = dyn_cast<TagDecl>(D)) {
    const auto *RD = dyn_cast<CXXRecordDecl>(Tag);
    if (!Tag->hasNameForLinkage() && !(RD && RD->isLambda()) &&
        DC->getRedeclContext()->isFileContext())
      return true;
    if (const auto *Spec = dyn_cast<ClassTemplateSpecializationDecl>(Tag))
      if (llvm::any_of(Spec->getTemplateArgs().asArray(),
                       [&](const TemplateArgument &A) {
                         return argHasLocalRoot(A, Depth + 1);
                       }))
        return true;
  }
  if (isa<CXXRecordDecl>(DC))
    return hasLocalRoot(cast<Decl>(DC), Depth + 1);
  return false;
}

bool LocalDtorVPtrResetTracker::translationUnitQualifies(
    const ASTContext &Ctx) {
  const LangOptions &LangOpts = Ctx.getLangOpts();
  return Ctx.getTargetInfo().getCXXABI().isItaniumFamily() &&
         !LangOpts.IncrementalExtensions && !LangOpts.isCompilingModule() &&
         !LangOpts.CompilingPCH && !LangOpts.BuildingPCHWithObjectFile &&
         !Ctx.getCurrentNamedModule();
}

bool LocalDtorVPtrResetTracker::isCandidate(const ASTContext &Ctx,
                                            const CXXRecordDecl *RD) {
  return translationUnitQualifies(Ctx) && RD->getNumVBases() == 0 &&
         !RD->isExternallyVisible() && hasLocalRoot(RD, 0) &&
         llvm::none_of(RD->redecls(),
                       [](const Decl *D) { return D->isFromASTFile(); });
}

void LocalDtorVPtrResetTracker::noteDefinition(const TagDecl *D) {
  const auto *RD = dyn_cast<CXXRecordDecl>(D);
  if (!RD || !RD->hasDefinition())
    return;
  for (const CXXBaseSpecifier &Base : RD->bases())
    if (const CXXRecordDecl *BaseRD = Base.getType()->getAsCXXRecordDecl())
      Bases.insert(BaseRD->getCanonicalDecl());
}

bool LocalDtorVPtrResetTracker::hasSubclass(const CXXRecordDecl *RD) const {
  return Bases.contains(RD->getCanonicalDecl());
}
