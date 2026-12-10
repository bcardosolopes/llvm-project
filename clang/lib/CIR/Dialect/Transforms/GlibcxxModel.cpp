//===- GlibcxxModel.cpp - The std-library layer's model of libstdc++ ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// What the raised std-library layer knows of GNU libstdc++ (GCC 11+ C++11 ABI):
// - std::__cxx11::basic_string<char, std::char_traits<char>,
//   std::allocator<char>> with the GCC 11+ P0966 split (separate 0-argument
//   reserve() member, inline local capacity 15, _M_is_local()).
// - std::vector<T, std::allocator<T>> (T != bool, inheriting _Vector_base).
//
// Soundness rules audited against GCC 11 libstdc++ bits/basic_string.{h,tcc}:
// - _M_is_local() is classified as StdMember::RepIsLocal ("rep_is_local") with
//   valueWhenInline returning true.
// - basic_string is only recognized when the GCC 11+ P0966 shape is present (a
//   separate zero-parameter reserve() member); pre-GCC-11 reserve(size_type)
//   could shrink a heap string back to local storage.
// - operator=(basic_string&&) and assign(basic_string&&) keep an existing heap
//   buffer when moving from a local string (basic_string.h:732-741) and are
//   classified as AssignOther so SizeThreshold stays sound.
// - 0-argument reserve() shrinks heap storage back to local (ShrinkToFit);
//   1-argument reserve(size_type) never shrinks under P0966 (Reserve).
// - _M_realloc_insert and _M_realloc_append (GCC 14) on vector, and 4-arg
//   _M_mutate on basic_string, map to GrowSlowPath.
// - Every unrecognized member (const or non-const) maps to MutateOther so
//   StdQueries never assumes read-only without reading the body.
//
//===----------------------------------------------------------------------===//

#include "StdLibraryModel.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Type.h"
#include "llvm/ADT/StringSwitch.h"

namespace cir::stdlib {

namespace {

static bool isPlainStdNamespace(const clang::DeclContext *dc) {
  const auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(dc);
  return ns && !ns->isInline() && ns->isStdNamespace();
}

static bool isStdNamed(const clang::NamedDecl *d, llvm::StringRef name) {
  return d && d->getIdentifier() && d->getName() == name &&
         d->getDeclContext()->isStdNamespace();
}

static const clang::ClassTemplateSpecializationDecl *
plainStdSpecialization(clang::QualType t, llvm::StringRef name,
                       bool allowStandardArrayPartial = false) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl());
  if (!spec || !spec->getIdentifier() || spec->getName() != name ||
      !isPlainStdNamespace(spec->getDeclContext()) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return nullptr;
  if (!spec->hasDefinition()) {
    if (allowStandardArrayPartial)
      return nullptr;
    if (const auto *ctd = spec->getSpecializedTemplate()) {
      llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
          partials;
      ctd->getPartialSpecializations(partials);
      if (!partials.empty())
        return nullptr;
    }
  }
  return spec;
}

static bool isPrimaryStdDefaultDeleteOf(clang::QualType del,
                                        clang::QualType elem,
                                        clang::ASTContext &ast) {
  if (del.isNull())
    return false;
  const auto *spec = plainStdSpecialization(del, "default_delete",
                                            /*allowStandardArrayPartial=*/true);
  if (!spec)
    return false;
  const auto &args = spec->getTemplateArgs();
  return args.size() == 1 &&
         args[0].getKind() == clang::TemplateArgument::Type &&
         ast.hasSameUnqualifiedType(args[0].getAsType(), elem);
}

static bool isStdAllocatorOf(clang::QualType alloc, clang::QualType elt) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          alloc->getAsCXXRecordDecl());
  if (!spec || !isStdNamed(spec, "allocator") ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (!spec->hasDefinition()) {
    if (const auto *ctd = spec->getSpecializedTemplate()) {
      llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
          partials;
      ctd->getPartialSpecializations(partials);
      if (!partials.empty())
        return false;
    }
  }
  const auto &args = spec->getTemplateArgs();
  return args.size() == 1 &&
         args[0].getKind() == clang::TemplateArgument::Type &&
         args[0].getAsType().getCanonicalType() == elt.getCanonicalType();
}

static bool isStdCharTraitsOf(clang::QualType traits, clang::QualType c) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          traits->getAsCXXRecordDecl());
  if (!spec || !isStdNamed(spec, "char_traits"))
    return false;
  const auto &args = spec->getTemplateArgs();
  return args.size() == 1 &&
         args[0].getKind() == clang::TemplateArgument::Type &&
         args[0].getAsType().getCanonicalType() == c.getCanonicalType();
}

static clang::QualType
typeArg(const clang::ClassTemplateSpecializationDecl *spec, unsigned i) {
  const auto &args = spec->getTemplateArgs();
  if (i >= args.size() || args[i].getKind() != clang::TemplateArgument::Type)
    return {};
  return args[i].getAsType();
}

static bool isCharType(clang::QualType c) {
  return !c.isNull() && (c.getCanonicalType()->isSpecificBuiltinType(
                             clang::BuiltinType::Char_S) ||
                         c.getCanonicalType()->isSpecificBuiltinType(
                             clang::BuiltinType::Char_U));
}

static bool isPointerToConstChar(clang::QualType t) {
  const auto *p = t->getAs<clang::PointerType>();
  if (!p)
    return false;
  clang::QualType pointee = p->getPointeeType();
  return pointee.isConstQualified() && pointee->isCharType();
}

static bool isCharParam(clang::QualType t) {
  return t.getCanonicalType()->isCharType();
}

static bool isSizeParam(clang::QualType t) {
  return t.getCanonicalType()->isUnsignedIntegerType() &&
         !t.getCanonicalType()->isCharType() && !t->isBooleanType();
}

static const clang::CXXRecordDecl *refRecord(clang::QualType t) {
  if (const auto *r = t->getAs<clang::ReferenceType>())
    return r->getPointeeType()->getAsCXXRecordDecl();
  return nullptr;
}

static bool isStdAllocatorRef(clang::QualType t) {
  return t->isReferenceType() && refRecord(t) &&
         isStdNamed(refRecord(t), "allocator");
}

static bool isConstRefTo(clang::QualType t, const clang::CXXRecordDecl *rd) {
  const auto *r = t->getAs<clang::LValueReferenceType>();
  if (!r)
    return false;
  clang::QualType pointee = r->getPointeeType();
  return pointee.isConstQualified() && pointee->getAsCXXRecordDecl() &&
         pointee->getAsCXXRecordDecl()->getCanonicalDecl() ==
             rd->getCanonicalDecl();
}

static bool isConstRefToElement(clang::QualType t,
                                const clang::CXXRecordDecl *rd) {
  const auto *r = t->getAs<clang::LValueReferenceType>();
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!r || !spec || spec->getTemplateArgs().size() == 0)
    return false;
  const clang::TemplateArgument &elt = spec->getTemplateArgs()[0];
  if (elt.getKind() != clang::TemplateArgument::Type)
    return false;
  clang::QualType pointee = r->getPointeeType();
  return pointee.isConstQualified() &&
         rd->getASTContext().hasSameUnqualifiedType(pointee, elt.getAsType());
}

static bool isInitList(clang::QualType t) {
  if (const auto *r = t->getAs<clang::ReferenceType>())
    t = r->getPointeeType();
  return isStdNamed(t->getAsCXXRecordDecl(), "initializer_list");
}

static bool isInCxx11Namespace(const clang::Decl *d) {
  const auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(
      d ? d->getDeclContext() : nullptr);
  return ns && ns->getIdentifier() && ns->getName() == "__cxx11" &&
         ns->isStdNamespace();
}

static const clang::CXXRecordDecl *
getSpecOrTemplateDef(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec)
    return nullptr;
  if (const auto *def = spec->getDefinition())
    return def;
  auto instFrom = spec->getInstantiatedFrom();
  if (const auto *partial =
          instFrom.dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>())
    if (const auto *def = partial->getDefinition())
      return def;
  if (const auto *ctd = spec->getSpecializedTemplate())
    if (const auto *td = ctd->getTemplatedDecl())
      return td->getDefinition();
  return nullptr;
}

static bool hasVectorBase(const clang::ClassTemplateSpecializationDecl *spec) {
  const clang::CXXRecordDecl *def = getSpecOrTemplateDef(spec);
  if (!def)
    return false;
  for (const clang::CXXBaseSpecifier &base : def->bases()) {
    clang::QualType bt = base.getType();
    if (const auto *baseRD = bt->getAsCXXRecordDecl()) {
      if (isStdNamed(baseRD, "_Vector_base"))
        return true;
      continue;
    }
    if (const auto *tst = bt->getAs<clang::TemplateSpecializationType>()) {
      const auto *td = tst->getTemplateName().getAsTemplateDecl();
      const auto *templated = td ? td->getTemplatedDecl() : nullptr;
      if (isStdNamed(templated, "_Vector_base"))
        return true;
    }
  }
  return false;
}

/// GCC 11+ (P0966) splits `reserve()` (zero parameters, shrink-to-fit) from
/// `reserve(size_type)` (non-shrinking). Pre-GCC-11 had a single defaulted
/// `reserve(size_type = 0)` that could shrink a heap string back to local.
static bool
hasP0966ZeroArgReserve(const clang::ClassTemplateSpecializationDecl *spec) {
  const clang::CXXRecordDecl *def = getSpecOrTemplateDef(spec);
  if (!def)
    return false;
  for (const clang::CXXMethodDecl *md : def->methods()) {
    if (md->getIdentifier() && md->getName() == "reserve" &&
        md->getNumParams() == 0)
      return true;
  }
  return false;
}

static bool
isGlibcxxBasicStringSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "basic_string" ||
      !isInCxx11Namespace(spec))
    return false;
  clang::QualType c = typeArg(spec, 0), traits = typeArg(spec, 1),
                  alloc = typeArg(spec, 2);
  return isCharType(c) && !traits.isNull() && !alloc.isNull() &&
         isStdCharTraitsOf(traits, c) && isStdAllocatorOf(alloc, c) &&
         hasP0966ZeroArgReserve(spec);
}

static bool
isGlibcxxVectorSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "vector" ||
      !spec->getDeclContext()->isStdNamespace())
    return false;
  clang::QualType t = typeArg(spec, 0), alloc = typeArg(spec, 1);
  if (t.isNull() || alloc.isNull() || t->isBooleanType() ||
      !isStdAllocatorOf(alloc, t))
    return false;
  return hasVectorBase(spec);
}

static bool hasSingleFieldNamed(const clang::CXXRecordDecl *def,
                                llvm::StringRef name) {
  if (!def || def->isPolymorphic() || def->getNumBases() != 0)
    return false;
  auto it = def->field_begin();
  return it != def->field_end() && it->getIdentifier() &&
         it->getName() == name && std::next(it) == def->field_end();
}

static bool hasTwoFieldsNamed(const clang::CXXRecordDecl *def,
                              llvm::StringRef f0, llvm::StringRef f1) {
  if (!def || def->isPolymorphic() || def->getNumBases() != 0)
    return false;
  auto it = def->field_begin();
  if (it == def->field_end() || !it->getIdentifier() || it->getName() != f0)
    return false;
  ++it;
  if (it == def->field_end() || !it->getIdentifier() || it->getName() != f1)
    return false;
  return std::next(it) == def->field_end();
}

static bool
isPrimaryPlainStdSpec(const clang::ClassTemplateSpecializationDecl *spec,
                      llvm::StringRef name) {
  if (!spec || !spec->getIdentifier() || spec->getName() != name ||
      !isPlainStdNamespace(spec->getDeclContext()) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (!spec->hasDefinition()) {
    if (const auto *ctd = spec->getSpecializedTemplate()) {
      llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
          partials;
      ctd->getPartialSpecializations(partials);
      if (!partials.empty())
        return false;
    }
  }
  return true;
}

static bool
isGlibcxxArraySpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!isPrimaryPlainStdSpec(spec, "array"))
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Integral ||
      !args[1].getAsIntegral().isNonNegative())
    return false;
  return hasSingleFieldNamed(getSpecOrTemplateDef(spec), "_M_elems");
}

static bool
isGlibcxxSpanSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!isPrimaryPlainStdSpec(spec, "span"))
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Integral)
    return false;
  return hasTwoFieldsNamed(getSpecOrTemplateDef(spec), "_M_ptr", "_M_extent");
}

static bool isGnuCxxNamespace(const clang::DeclContext *dc) {
  if (!dc)
    return false;
  while (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc)) {
    if (!ns->isInline()) {
      const clang::DeclContext *parent = ns->getParent()->getRedeclContext();
      return parent->isTranslationUnit() && ns->getIdentifier() &&
             ns->getName() == "__gnu_cxx";
    }
    dc = ns->getParent();
  }
  return false;
}

static bool
isGlibcxxStringViewSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!isPrimaryPlainStdSpec(spec, "basic_string_view"))
    return false;
  clang::QualType c = typeArg(spec, 0), traits = typeArg(spec, 1);
  if (!isCharType(c) || traits.isNull() || !isStdCharTraitsOf(traits, c))
    return false;
  return hasTwoFieldsNamed(getSpecOrTemplateDef(spec), "_M_len", "_M_str");
}

static bool isGlibcxxStringViewFor(clang::QualType t, clang::QualType charTy) {
  if (t.isNull() || charTy.isNull())
    return false;
  clang::QualType canon = t.getNonReferenceType().getCanonicalType();
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          canon->getAsCXXRecordDecl());
  if (!isGlibcxxStringViewSpec(spec))
    return false;
  clang::QualType viewChar = typeArg(spec, 0);
  return !viewChar.isNull() &&
         viewChar.getCanonicalType().getUnqualifiedType() ==
             charTy.getCanonicalType().getUnqualifiedType();
}

static bool isStringSearchObserverName(llvm::StringRef name) {
  return llvm::StringSwitch<bool>(name)
      .Cases("starts_with", "ends_with", "contains", true)
      .Cases("find", "rfind", "find_first_of", "find_last_of",
             "find_first_not_of", "find_last_not_of", true)
      .Default(false);
}

static bool isSpanObserverOrSubspan(const clang::CXXMethodDecl *md) {
  if (!md || !md->isConst() || !md->getIdentifier())
    return false;
  llvm::StringRef name = md->getName();
  unsigned n = md->getNumParams();
  auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };
  if (name == "size_bytes")
    return n == 0;
  if (name == "first" || name == "last")
    return n == 0 || (n == 1 && isSizeParam(param(0)));
  if (name == "subspan")
    return n == 0 || (n == 1 && isSizeParam(param(0))) ||
           (n == 2 && isSizeParam(param(0)) && isSizeParam(param(1)));
  return false;
}

static bool isConstReverseIterName(llvm::StringRef name) {
  return name == "rbegin" || name == "crbegin" || name == "rend" ||
         name == "crend";
}

static bool isSafeStringObserverParam(clang::QualType t,
                                      const clang::CXXRecordDecl *rd,
                                      clang::QualType charTy) {
  if (isCharParam(t) || isPointerToConstChar(t) || isSizeParam(t) ||
      isGlibcxxStringViewFor(t, charTy))
    return true;
  if (rd && isConstRefTo(t, rd))
    return true;
  return false;
}

static std::optional<StdMember>
classifyGlibcxxCompare(const clang::CXXMethodDecl *md,
                       const clang::CXXRecordDecl *rd, clang::QualType charTy,
                       bool isString) {
  if (!md->isConst())
    return std::nullopt;
  unsigned n = md->getNumParams();
  if (n == 0)
    return std::nullopt;
  for (unsigned i = 0; i < n; ++i)
    if (!isSafeStringObserverParam(md->getParamDecl(i)->getType(),
                                   isString ? rd : nullptr, charTy))
      return std::nullopt;
  if (n == 1) {
    clang::QualType p0 = md->getParamDecl(0)->getType();
    if (isString && isConstRefTo(p0, rd))
      return StdMember::CompareStr;
    if (isPointerToConstChar(p0))
      return StdMember::CompareCStr;
    if (isGlibcxxStringViewFor(p0, charTy))
      return StdMember::CompareView;
    return std::nullopt;
  }
  return StdMember::CompareSub;
}

static bool
isGlibcxxCharTraitsSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "char_traits" ||
      !isPlainStdNamespace(spec->getDeclContext()))
    return false;
  return spec->getTemplateArgs().size() == 1 && isCharType(typeArg(spec, 0));
}

static bool
isGlibcxxSeqIterSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() ||
      spec->getName() != "__normal_iterator" ||
      !isGnuCxxNamespace(spec->getDeclContext()) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (!spec->hasDefinition()) {
    if (const auto *ctd = spec->getSpecializedTemplate()) {
      llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
          partials;
      ctd->getPartialSpecializations(partials);
      if (!partials.empty())
        return false;
    }
  }
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Type ||
      !args[0].getAsType()->isPointerType())
    return false;
  const auto *container =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          args[1].getAsType()->getAsCXXRecordDecl());
  if (!container ||
      (!isGlibcxxVectorSpec(container) &&
       !isGlibcxxBasicStringSpec(container) && !isGlibcxxSpanSpec(container)))
    return false;
  return hasSingleFieldNamed(getSpecOrTemplateDef(spec), "_M_current");
}

static uint64_t readGlibcxxLocalCapacity(const clang::CXXRecordDecl *rd) {
  const clang::CXXRecordDecl *def = rd ? rd->getDefinition() : nullptr;
  if (!def)
    return 0;
  for (const clang::Decl *d : def->decls()) {
    const auto *ed = llvm::dyn_cast<clang::EnumDecl>(d);
    if (!ed)
      continue;
    for (const clang::EnumConstantDecl *ec : ed->enumerators()) {
      if (ec->getIdentifier() && ec->getName() == "_S_local_capacity") {
        llvm::APSInt val = ec->getInitVal();
        return val.isNonNegative() ? val.getZExtValue() : 0;
      }
    }
  }
  return 0;
}

static bool mayCallAllocationFunctions(StdMember m) {
  switch (m) {
  case StdMember::CtorDefault:
  case StdMember::CtorMove:
  case StdMember::Clear:
  case StdMember::PopBack:
  case StdMember::Erase:
  case StdMember::Swap:
  case StdMember::Size:
  case StdMember::Empty:
  case StdMember::Capacity:
  case StdMember::Data:
  case StdMember::Begin:
  case StdMember::End:
  case StdMember::Index:
  case StdMember::Front:
  case StdMember::Back:
  case StdMember::MaxSize:
  case StdMember::RepIsLocal:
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
  case StdMember::GreaterEqCStrStr:
  case StdMember::ThreeWayStrStr:
  case StdMember::ThreeWayStrCStr:
  case StdMember::ThreeWayCStrStr:
  case StdMember::EqualViewView:
  case StdMember::LessViewView:
  case StdMember::LessEqViewView:
  case StdMember::GreaterViewView:
  case StdMember::GreaterEqViewView:
  case StdMember::ThreeWayViewView:
  case StdMember::CompareStr:
  case StdMember::CompareCStr:
  case StdMember::CompareView:
  case StdMember::ToView:
  case StdMember::ObserveOther:
  case StdMember::Find:
  case StdMember::Count:
  case StdMember::Contains:
  case StdMember::LowerBound:
  case StdMember::UpperBound:
  case StdMember::EqualRange:
    return false;
  default:
    return true;
  }
}

static bool mayThrowOutOfRange(const StdCallInfo &info) {
  if (info.member != StdMember::Erase)
    return false;
  const clang::FunctionDecl *fd = getFunctionDecl(info.callee);
  return !fd || fd->getNumParams() == 0 ||
         fd->getParamDecl(0)->getType()->isIntegerType();
}

/// True when copying `t` only reads the source and keeps no pointer into it.
/// Excludes `std::shared_ptr` (writes the shared control block refcount).
static bool copyReadsSourceOnly(clang::QualType t, clang::ASTContext &ast,
                                unsigned depth = 0) {
  if (t.isNull() || t->isDependentType() || t.isVolatileQualified() ||
      depth > 4)
    return false;
  if (elementCopiesBytes(t, ast))
    return true;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl());
  if (!spec)
    return false;
  if (isGlibcxxBasicStringSpec(spec))
    return true;
  if (isGlibcxxVectorSpec(spec))
    return copyReadsSourceOnly(typeArg(spec, 0), ast, depth + 1);
  if (isGlibcxxArraySpec(spec)) {
    clang::QualType e = typeArg(spec, 0);
    if (t.isConstQualified() && !e.isNull())
      e.addConst();
    return copyReadsSourceOnly(e, ast, depth + 1);
  }
  if (plainStdSpecialization(t, "pair")) {
    clang::QualType a0 = typeArg(spec, 0), a1 = typeArg(spec, 1);
    if (t.isConstQualified()) {
      if (!a0.isNull())
        a0.addConst();
      if (!a1.isNull())
        a1.addConst();
    }
    return copyReadsSourceOnly(a0, ast, depth + 1) &&
           copyReadsSourceOnly(a1, ast, depth + 1);
  }
  return false;
}

static StdMemberTraits glibcxxTraits(StdMember member) {
  switch (member) {
  case StdMember::CtorDefault:
  case StdMember::CtorCopy:
  case StdMember::CtorMove:
  case StdMember::CtorCStr:
  case StdMember::CtorCStrLen:
  case StdMember::CtorFill:
  case StdMember::CtorCount:
  case StdMember::CtorInitList:
  case StdMember::CtorOther:
    return {false, true, true, false};
  case StdMember::Dtor:
    return {false, true, false, true};
  case StdMember::Size:
  case StdMember::Empty:
  case StdMember::Capacity:
  case StdMember::Data:
  case StdMember::Begin:
  case StdMember::End:
  case StdMember::Index:
  case StdMember::Front:
  case StdMember::Back:
  case StdMember::MaxSize:
  case StdMember::RepIsLocal:
  case StdMember::EqualStrStr:
  case StdMember::EqualStrCStr:
  case StdMember::EqualCStrStr:
    return {true, false, false, false};
  case StdMember::At:
  case StdMember::ObserveOther:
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
  case StdMember::GreaterEqCStrStr:
  case StdMember::ThreeWayStrStr:
  case StdMember::ThreeWayStrCStr:
  case StdMember::ThreeWayCStrStr:
  case StdMember::EqualViewView:
  case StdMember::LessViewView:
  case StdMember::LessEqViewView:
  case StdMember::GreaterViewView:
  case StdMember::GreaterEqViewView:
  case StdMember::ThreeWayViewView:
  case StdMember::CompareStr:
  case StdMember::CompareCStr:
  case StdMember::CompareView:
  case StdMember::CompareSub:
  case StdMember::ToView:
  case StdMember::TraitsCompare:
  case StdMember::Identity:
  case StdMember::IterEq:
  case StdMember::IterInc:
  case StdMember::IterDeref:
  case StdMember::IterNe:
  case StdMember::IterDec:
  case StdMember::IterArrow:
  case StdMember::IterAdvance:
  case StdMember::IterRetreat:
  case StdMember::IterIndex:
  case StdMember::IterOffset:
  case StdMember::IterDiff:
  case StdMember::IterCmp:
  case StdMember::IterBase:
  case StdMember::None:
    return {false, false, false, false};
  default:
    return {false, true, false, false};
  }
}

class GlibcxxModel final : public LibraryModel {
  StdFamily basicString = StdFamily::None;
  StdFamily vector = StdFamily::None;
  StdFamily array = StdFamily::None;
  StdFamily span = StdFamily::None;
  StdFamily stringView = StdFamily::None;
  StdFamily seqIter = StdFamily::None;
  StdFamily charTraits = StdFamily::None;
  StdFamily identity = StdFamily::None;
  StdFamily map = StdFamily::None;
  StdFamily multiMap = StdFamily::None;
  StdFamily set = StdFamily::None;
  StdFamily multiSet = StdFamily::None;
  StdFamily unorderedMap = StdFamily::None;
  StdFamily unorderedMultiMap = StdFamily::None;
  StdFamily unorderedSet = StdFamily::None;
  StdFamily unorderedMultiSet = StdFamily::None;

  bool isAssociativeFamily(StdFamily f) const {
    return f == map || f == multiMap || f == set || f == multiSet ||
           f == unorderedMap || f == unorderedMultiMap || f == unorderedSet ||
           f == unorderedMultiSet;
  }

public:
  llvm::StringRef id() const override { return "libstdc++"; }

  void registerFamilies(FamilyRegistrar &registrar) override {
    basicString = registrar.add("glibcxx.basic_string", StdKind::String);
    vector = registrar.add("glibcxx.vector", StdKind::Sequence);
    array = registrar.add("glibcxx.array", StdKind::Fixed);
    span = registrar.add("glibcxx.span", StdKind::View);
    stringView = registrar.add("glibcxx.string_view", StdKind::View);
    seqIter = registrar.add("glibcxx.seq_iter", StdKind::Iterator);
    charTraits = registrar.add("glibcxx.char_traits", StdKind::Helper);
    identity = registrar.add("glibcxx.identity", StdKind::Helper);
    map = registrar.add("glibcxx.map", StdKind::Ordered);
    multiMap = registrar.add("glibcxx.multimap", StdKind::Ordered);
    set = registrar.add("glibcxx.set", StdKind::Ordered);
    multiSet = registrar.add("glibcxx.multiset", StdKind::Ordered);
    unorderedMap = registrar.add("glibcxx.unordered_map", StdKind::HashTable);
    unorderedMultiMap =
        registrar.add("glibcxx.unordered_multimap", StdKind::HashTable);
    unorderedSet = registrar.add("glibcxx.unordered_set", StdKind::HashTable);
    unorderedMultiSet =
        registrar.add("glibcxx.unordered_multiset", StdKind::HashTable);
  }

  StdFamily recognizeRecord(const clang::RecordDecl *rd, bool) const override {
    const auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
    if (!spec)
      return StdFamily::None;
    if (isGlibcxxBasicStringSpec(spec))
      return basicString;
    if (isGlibcxxVectorSpec(spec))
      return vector;
    if (isGlibcxxArraySpec(spec))
      return array;
    if (isGlibcxxSpanSpec(spec))
      return span;
    if (isGlibcxxStringViewSpec(spec))
      return stringView;
    if (isGlibcxxSeqIterSpec(spec))
      return seqIter;
    if (isGlibcxxCharTraitsSpec(spec))
      return charTraits;
    if (spec->getIdentifier()) {
      StdFamily assoc = llvm::StringSwitch<StdFamily>(spec->getName())
                            .Case("map", map)
                            .Case("multimap", multiMap)
                            .Case("set", set)
                            .Case("multiset", multiSet)
                            .Case("unordered_map", unorderedMap)
                            .Case("unordered_multimap", unorderedMultiMap)
                            .Case("unordered_set", unorderedSet)
                            .Case("unordered_multiset", unorderedMultiSet)
                            .Default(StdFamily::None);
      if (assoc != StdFamily::None &&
          isPrimaryPlainStdSpec(spec, spec->getName()))
        return assoc;
    }
    return StdFamily::None;
  }

  std::optional<StdFnTag>
  classifySeqIterNonMember(const clang::FunctionDecl *fd, bool stage) const {
    if (!isGnuCxxNamespace(fd->getDeclContext()) || fd->getNumParams() != 2)
      return std::nullopt;
    auto isIter = [&](clang::QualType t) {
      if (const auto *r = t->getAs<clang::ReferenceType>())
        t = r->getPointeeType();
      return recognizeRecord(t->getAsCXXRecordDecl(), stage) == seqIter;
    };
    bool a = isIter(fd->getParamDecl(0)->getType());
    bool b = isIter(fd->getParamDecl(1)->getType());
    StdMember m = StdMember::None;
    switch (fd->getOverloadedOperator()) {
    case clang::OO_EqualEqual:
      m = a && b ? StdMember::IterEq : StdMember::None;
      break;
    case clang::OO_ExclaimEqual:
      m = a && b ? StdMember::IterNe : StdMember::None;
      break;
    case clang::OO_Less:
    case clang::OO_LessEqual:
    case clang::OO_Greater:
    case clang::OO_GreaterEqual:
    case clang::OO_Spaceship:
      m = a && b ? StdMember::IterCmp : StdMember::None;
      break;
    case clang::OO_Minus:
      m = a && b ? StdMember::IterDiff : StdMember::None;
      break;
    case clang::OO_Plus:
      m = (a != b) ? StdMember::IterOffset : StdMember::None;
      break;
    default:
      break;
    }
    if (m == StdMember::None)
      return std::nullopt;
    return StdFnTag{seqIter, m};
  }

  std::optional<StdFnTag> classifyNonMember(const clang::FunctionDecl *fd,
                                            bool stage) const {
    if (!fd)
      return std::nullopt;
    if (auto tag = classifySeqIterNonMember(fd, stage))
      return tag;
    if (!isPlainStdNamespace(fd->getDeclContext()))
      return std::nullopt;
    if (fd->getIdentifier() && fd->getNumParams() == 1 &&
        fd->getPrimaryTemplate() != nullptr &&
        fd->getTemplateSpecializationKind() !=
            clang::TSK_ExplicitSpecialization) {
      llvm::StringRef name = fd->getName();
      clang::QualType p0 = fd->getParamDecl(0)->getType();
      clang::QualType ret = fd->getReturnType();
      bool refOrPtr = ret->isReferenceType() || ret->isPointerType();
      if (p0->isReferenceType() && refOrPtr &&
          (name == "move" || name == "forward" || name == "addressof" ||
           name == "as_const"))
        return StdFnTag{identity, StdMember::Identity};
    }
    if (fd->getNumParams() != 2)
      return std::nullopt;
    unsigned op;
    switch (fd->getOverloadedOperator()) {
    case clang::OO_EqualEqual:
      op = 0;
      break;
    case clang::OO_Less:
      op = 1;
      break;
    case clang::OO_LessEqual:
      op = 2;
      break;
    case clang::OO_Greater:
      op = 3;
      break;
    case clang::OO_GreaterEqual:
      op = 4;
      break;
    case clang::OO_Spaceship:
      op = 5;
      break;
    default:
      return std::nullopt;
    }
    clang::QualType a = fd->getParamDecl(0)->getType();
    clang::QualType b = fd->getParamDecl(1)->getType();
    auto isStr = [&](clang::QualType t) {
      const auto *r = t->getAs<clang::LValueReferenceType>();
      if (!r || !r->getPointeeType().isConstQualified())
        return false;
      const auto *rd = r->getPointeeType()->getAsCXXRecordDecl();
      return rd && recognizeRecord(rd, stage) == basicString;
    };
    auto isView = [&](clang::QualType t) {
      if (const auto *r = t->getAs<clang::LValueReferenceType>()) {
        if (!r->getPointeeType().isConstQualified())
          return false;
        t = r->getPointeeType();
      }
      const auto *rd = t->getAsCXXRecordDecl();
      return rd && recognizeRecord(rd, stage) == stringView;
    };
    using M = StdMember;
    static constexpr M strStr[] = {M::EqualStrStr,     M::LessStrStr,
                                   M::LessEqStrStr,    M::GreaterStrStr,
                                   M::GreaterEqStrStr, M::ThreeWayStrStr};
    static constexpr M strCStr[] = {M::EqualStrCStr,     M::LessStrCStr,
                                    M::LessEqStrCStr,    M::GreaterStrCStr,
                                    M::GreaterEqStrCStr, M::ThreeWayStrCStr};
    static constexpr M cstrStr[] = {M::EqualCStrStr,     M::LessCStrStr,
                                    M::LessEqCStrStr,    M::GreaterCStrStr,
                                    M::GreaterEqCStrStr, M::ThreeWayCStrStr};
    static constexpr M viewView[] = {M::EqualViewView,     M::LessViewView,
                                     M::LessEqViewView,    M::GreaterViewView,
                                     M::GreaterEqViewView, M::ThreeWayViewView};
    if (isStr(a) && isStr(b))
      return StdFnTag{basicString, strStr[op]};
    if (isStr(a) && isPointerToConstChar(b))
      return StdFnTag{basicString, strCStr[op]};
    if (isPointerToConstChar(a) && isStr(b))
      return StdFnTag{basicString, cstrStr[op]};
    if (isView(a) && isView(b))
      return StdFnTag{stringView, viewView[op]};
    return std::nullopt;
  }

  std::optional<StdFnTag> classify(const clang::FunctionDecl *fd,
                                   bool stage) const override {
    if (!fd)
      return std::nullopt;
    const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd);
    if (!md)
      return classifyNonMember(fd, stage);
    StdFamily family = recognizeRecord(md->getParent(), stage);
    if (family == StdFamily::None)
      return std::nullopt;
    if (family == charTraits) {
      if (stage && md->isStatic() && md->getIdentifier() &&
          md->getName() == "compare" && md->getNumParams() == 3)
        return StdFnTag{charTraits, StdMember::TraitsCompare};
      return std::nullopt;
    }
    if (md->isStatic())
      return std::nullopt;

    const clang::CXXRecordDecl *rd = md->getParent();
    unsigned n = md->getNumParams();
    auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };

    if (family == seqIter) {
      if (llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(md))
        return std::nullopt;
      StdMember m = StdMember::None;
      switch (md->getOverloadedOperator()) {
      case clang::OO_PlusPlus:
        m = StdMember::IterInc;
        break;
      case clang::OO_MinusMinus:
        m = StdMember::IterDec;
        break;
      case clang::OO_PlusEqual:
        m = StdMember::IterAdvance;
        break;
      case clang::OO_MinusEqual:
        m = StdMember::IterRetreat;
        break;
      case clang::OO_Star:
        m = n == 0 ? StdMember::IterDeref : StdMember::None;
        break;
      case clang::OO_Arrow:
        m = StdMember::IterArrow;
        break;
      case clang::OO_Subscript:
        m = StdMember::IterIndex;
        break;
      case clang::OO_Plus:
      case clang::OO_Minus:
        m = n == 1 ? StdMember::IterOffset : StdMember::None;
        break;
      case clang::OO_None:
        if (md->getIdentifier() && md->getName() == "base")
          m = StdMember::IterBase;
        break;
      default:
        break;
      }
      return m == StdMember::None ? std::nullopt
                                  : std::optional<StdFnTag>({seqIter, m});
    }

    if (isAssociativeFamily(family)) {
      if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
        if (ctor->isDefaultConstructor() && n == 0)
          return StdFnTag{family, StdMember::CtorDefault};
        if (ctor->isCopyConstructor() && n == 1)
          return StdFnTag{family, StdMember::CtorCopy};
        if (ctor->isMoveConstructor() && n == 1)
          return StdFnTag{family, StdMember::CtorMove};
        if (stage && n >= 1 && isInitList(param(0)))
          return StdFnTag{family, StdMember::CtorInitList};
        return StdFnTag{family, StdMember::CtorOther};
      }
      if (llvm::isa<clang::CXXDestructorDecl>(md))
        return StdFnTag{family, StdMember::Dtor};
      if (md->getOverloadedOperator() == clang::OO_None &&
          md->getIdentifier()) {
        bool isUnordered =
            family == unorderedMap || family == unorderedMultiMap ||
            family == unorderedSet || family == unorderedMultiSet;
        llvm::StringRef name = md->getName();
        if (md->isConst() && n == 0) {
          if (isUnordered && (name == "bucket_count" || name == "load_factor" ||
                              name == "max_load_factor"))
            return StdFnTag{family, StdMember::ObserveOther};
          if (!isUnordered && isConstReverseIterName(name))
            return StdFnTag{family, StdMember::ObserveOther};
        }
        StdMember m = llvm::StringSwitch<StdMember>(name)
                          .Case("size", StdMember::Size)
                          .Case("empty", StdMember::Empty)
                          .Cases("begin", "cbegin", StdMember::Begin)
                          .Cases("end", "cend", StdMember::End)
                          .Case("insert", StdMember::Insert)
                          .Cases("emplace", "emplace_hint", StdMember::Emplace)
                          .Case("try_emplace", StdMember::TryEmplace)
                          .Case("erase", StdMember::Erase)
                          .Case("clear", StdMember::Clear)
                          .Case("find", StdMember::Find)
                          .Case("count", StdMember::Count)
                          .Case("contains", StdMember::Contains)
                          .Case("lower_bound", StdMember::LowerBound)
                          .Case("upper_bound", StdMember::UpperBound)
                          .Case("equal_range", StdMember::EqualRange)
                          .Case("reserve", StdMember::Reserve)
                          .Case("rehash", StdMember::Rehash)
                          .Case("swap", StdMember::Swap)
                          .Default(StdMember::None);
        if (m == StdMember::Size || m == StdMember::Empty)
          return StdFnTag{family,
                          md->isConst() && n == 0 ? m : StdMember::MutateOther};
        if (m == StdMember::Begin || m == StdMember::End)
          return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
        if (m == StdMember::LowerBound || m == StdMember::UpperBound)
          return StdFnTag{family,
                          !isUnordered && n == 1 ? m : StdMember::MutateOther};
        if (m == StdMember::EqualRange)
          return StdFnTag{family, n == 1 ? m : StdMember::MutateOther};
        if (m == StdMember::Reserve || m == StdMember::Rehash)
          return StdFnTag{family, isUnordered && n == 1 && isSizeParam(param(0))
                                      ? m
                                      : StdMember::MutateOther};
        if (m == StdMember::Swap)
          return StdFnTag{family, n == 1 && param(0)->isReferenceType()
                                      ? m
                                      : StdMember::MutateOther};
        if (m != StdMember::None)
          return StdFnTag{family, m};
      }
      return StdFnTag{family, StdMember::MutateOther};
    }

    if (family == array || family == span || family == stringView) {
      if (family == stringView || family == span) {
        if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
          if (ctor->isDefaultConstructor() && n == 0)
            return StdFnTag{family, StdMember::CtorDefault};
          if (ctor->isCopyConstructor() && n == 1)
            return StdFnTag{family, StdMember::CtorCopy};
          if (family == stringView && n == 1 && isPointerToConstChar(param(0)))
            return StdFnTag{family, StdMember::CtorCStr};
          if (n == 2 && isSizeParam(param(1)) &&
              (family == stringView ? isPointerToConstChar(param(0))
                                    : param(0)->isPointerType()))
            return StdFnTag{family, StdMember::CtorCStrLen};
          return StdFnTag{family, StdMember::CtorOther};
        }
        if (llvm::isa<clang::CXXDestructorDecl>(md))
          return StdFnTag{family, StdMember::Dtor};
        if (md->getOverloadedOperator() == clang::OO_Equal) {
          if (md->isCopyAssignmentOperator())
            return StdFnTag{family, StdMember::CopyAssign};
          return StdFnTag{family, StdMember::AssignOther};
        }
      } else if (llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(
                     md)) {
        return std::nullopt;
      }
      if (md->getOverloadedOperator() == clang::OO_Subscript) {
        if (n == 1 && isSizeParam(param(0)))
          return StdFnTag{family, StdMember::Index};
        return StdFnTag{family, StdMember::MutateOther};
      }
      if (md->getOverloadedOperator() != clang::OO_None || !md->getIdentifier())
        return StdFnTag{family, StdMember::MutateOther};
      llvm::StringRef name = md->getName();
      if (md->isConst() && n == 0 && isConstReverseIterName(name))
        return StdFnTag{family, StdMember::ObserveOther};
      if (family == span && isSpanObserverOrSubspan(md))
        return StdFnTag{family, StdMember::ObserveOther};
      StdMember m = llvm::StringSwitch<StdMember>(name)
                        .Cases("size", "length", StdMember::Size)
                        .Case("empty", StdMember::Empty)
                        .Case("data", StdMember::Data)
                        .Cases("begin", "cbegin", StdMember::Begin)
                        .Cases("end", "cend", StdMember::End)
                        .Case("at", StdMember::At)
                        .Case("front", StdMember::Front)
                        .Case("back", StdMember::Back)
                        .Case("max_size", StdMember::MaxSize)
                        .Default(StdMember::None);
      if (name == "length" && family != stringView)
        m = StdMember::None;
      if (m == StdMember::Size || m == StdMember::Empty ||
          m == StdMember::MaxSize)
        return StdFnTag{family,
                        md->isConst() && n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::Data || m == StdMember::Begin ||
          m == StdMember::End || m == StdMember::Front || m == StdMember::Back)
        return StdFnTag{family, n == 0 && (family == array || md->isConst())
                                    ? m
                                    : StdMember::MutateOther};
      if (m == StdMember::At)
        return StdFnTag{family, StdMember::At};
      if (family == stringView && !md->isConst() && name == "swap" && n == 1) {
        if (const auto *r = param(0)->getAs<clang::LValueReferenceType>();
            r && !r->getPointeeType().isConstQualified() &&
            r->getPointeeType()->getAsCXXRecordDecl() &&
            r->getPointeeType()->getAsCXXRecordDecl()->getCanonicalDecl() ==
                rd->getCanonicalDecl())
          return StdFnTag{family, StdMember::Swap};
      }
      if (family == stringView && md->isConst()) {
        const auto *svSpec =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
        clang::QualType charTy =
            svSpec ? typeArg(svSpec, 0) : clang::QualType();
        if (name == "compare") {
          if (auto cm =
                  classifyGlibcxxCompare(md, rd, charTy, /*isString=*/false))
            return StdFnTag{family, *cm};
        } else if (isStringSearchObserverName(name) && n >= 1) {
          bool allSafe = true;
          for (unsigned i = 0; i < n; ++i)
            allSafe &= isSafeStringObserverParam(param(i), nullptr, charTy);
          if (allSafe)
            return StdFnTag{family, StdMember::ObserveOther};
        }
      }
      return StdFnTag{family, StdMember::MutateOther};
    }

    bool isString = family == basicString;

    if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
      unsigned effN = n;
      if (effN > 0 && isStdAllocatorRef(param(effN - 1)))
        --effN;
      if ((ctor->isDefaultConstructor() && n == 0) ||
          (effN == 0 && n == 1 && isStdAllocatorRef(param(0))))
        return StdFnTag{family, StdMember::CtorDefault};
      if (ctor->isCopyConstructor() && n == 1)
        return StdFnTag{family, StdMember::CtorCopy};
      if (ctor->isMoveConstructor() && n == 1)
        return StdFnTag{family, StdMember::CtorMove};
      if (isString && effN == 1 && isPointerToConstChar(param(0)))
        return StdFnTag{family, StdMember::CtorCStr};
      if (isString && effN == 2 && isPointerToConstChar(param(0)) &&
          isSizeParam(param(1)))
        return StdFnTag{family, StdMember::CtorCStrLen};
      if (isString && effN == 2 && isSizeParam(param(0)) &&
          isCharParam(param(1)))
        return StdFnTag{family, StdMember::CtorFill};
      if (!isString && effN == 1 && isSizeParam(param(0)))
        return StdFnTag{family, StdMember::CtorCount};
      if (!isString && effN == 2 && isSizeParam(param(0)) &&
          isConstRefToElement(param(1), rd))
        return StdFnTag{family, StdMember::CtorFill};
      if (stage && effN >= 1 && isInitList(param(0)))
        return StdFnTag{family, StdMember::CtorInitList};
      return StdFnTag{family, StdMember::CtorOther};
    }
    if (llvm::isa<clang::CXXDestructorDecl>(md))
      return StdFnTag{family, StdMember::Dtor};

    switch (md->getOverloadedOperator()) {
    case clang::OO_Equal:
      if (md->isCopyAssignmentOperator())
        return StdFnTag{family, StdMember::CopyAssign};
      if (md->isMoveAssignmentOperator())
        return StdFnTag{family, isString ? StdMember::AssignOther
                                         : StdMember::MoveAssign};
      if (isString && n == 1 && isPointerToConstChar(param(0)))
        return StdFnTag{family, StdMember::AssignCStr};
      return StdFnTag{family, StdMember::AssignOther};
    case clang::OO_Subscript:
      return StdFnTag{family, StdMember::Index};
    case clang::OO_PlusEqual:
      if (!isString)
        return StdFnTag{family, StdMember::MutateOther};
      if (n == 1 && isCharParam(param(0)))
        return StdFnTag{family, StdMember::AppendChar};
      if (n == 1 && isPointerToConstChar(param(0)))
        return StdFnTag{family, StdMember::AppendCStr};
      if (n == 1 && isConstRefTo(param(0), rd))
        return StdFnTag{family, StdMember::AppendStr};
      return StdFnTag{family, StdMember::AppendOther};
    case clang::OO_None:
      break;
    default:
      return StdFnTag{family, StdMember::MutateOther};
    }

    if (const auto *conv = llvm::dyn_cast<clang::CXXConversionDecl>(md)) {
      if (isString && md->isConst() && n == 0) {
        const auto *strSpec =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
        clang::QualType charTy =
            strSpec ? typeArg(strSpec, 0) : clang::QualType();
        if (isGlibcxxStringViewFor(conv->getConversionType(), charTy))
          return StdFnTag{family, StdMember::ToView};
      }
      return StdFnTag{family, StdMember::MutateOther};
    }
    if (!md->getIdentifier())
      return StdFnTag{family, StdMember::MutateOther};
    llvm::StringRef name = md->getName();
    if (isString && md->isConst()) {
      const auto *strSpec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
      clang::QualType charTy =
          strSpec ? typeArg(strSpec, 0) : clang::QualType();
      if (name == "compare") {
        if (auto cm = classifyGlibcxxCompare(md, rd, charTy, /*isString=*/true))
          return StdFnTag{family, *cm};
      } else if (isStringSearchObserverName(name) && n >= 1) {
        bool allSafe = true;
        for (unsigned i = 0; i < n; ++i)
          allSafe &= isSafeStringObserverParam(param(i), rd, charTy);
        if (allSafe)
          return StdFnTag{family, StdMember::ObserveOther};
      }
    }
    if (md->isConst() && n == 0 && isConstReverseIterName(name))
      return StdFnTag{family, StdMember::ObserveOther};
    StdMember m = llvm::StringSwitch<StdMember>(name)
                      .Cases("size", "length", StdMember::Size)
                      .Case("empty", StdMember::Empty)
                      .Case("capacity", StdMember::Capacity)
                      .Cases("data", "c_str", StdMember::Data)
                      .Cases("begin", "cbegin", StdMember::Begin)
                      .Cases("end", "cend", StdMember::End)
                      .Case("at", StdMember::At)
                      .Case("front", StdMember::Front)
                      .Case("back", StdMember::Back)
                      .Case("max_size", StdMember::MaxSize)
                      .Case("clear", StdMember::Clear)
                      .Case("resize", StdMember::Resize)
                      .Case("shrink_to_fit", StdMember::ShrinkToFit)
                      .Case("push_back", StdMember::PushBack)
                      .Case("emplace_back", StdMember::EmplaceBack)
                      .Case("pop_back", StdMember::PopBack)
                      .Case("insert", StdMember::Insert)
                      .Case("erase", StdMember::Erase)
                      .Case("swap", StdMember::Swap)
                      .Case("_M_is_local", StdMember::RepIsLocal)
                      .Cases("_M_realloc_insert", "_M_realloc_append",
                             StdMember::GrowSlowPath)
                      .Default(StdMember::None);
    if (m == StdMember::Size || m == StdMember::Empty ||
        m == StdMember::Capacity || m == StdMember::MaxSize ||
        m == StdMember::RepIsLocal) {
      if (!md->isConst() || n != 0)
        return StdFnTag{family, StdMember::MutateOther};
      if (m == StdMember::RepIsLocal && !isString)
        return StdFnTag{family, StdMember::MutateOther};
      return StdFnTag{family, m};
    }
    if (m == StdMember::GrowSlowPath)
      return StdFnTag{family, !isString && !md->isConst()
                                  ? StdMember::GrowSlowPath
                                  : StdMember::MutateOther};
    if (isString && name == "_M_mutate" && n == 4 && !md->isConst())
      return StdFnTag{family, StdMember::GrowSlowPath};
    if (m == StdMember::Data || m == StdMember::Begin || m == StdMember::End ||
        m == StdMember::Front || m == StdMember::Back)
      return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
    if (name == "reserve") {
      if (isString && n == 0)
        return StdFnTag{family, StdMember::ShrinkToFit};
      return StdFnTag{family, n == 1 && isSizeParam(param(0))
                                  ? StdMember::Reserve
                                  : StdMember::MutateOther};
    }
    if (name == "append" && isString) {
      if (n == 1 && isPointerToConstChar(param(0)))
        return StdFnTag{family, StdMember::AppendCStr};
      if (n == 1 && isConstRefTo(param(0), rd))
        return StdFnTag{family, StdMember::AppendStr};
      return StdFnTag{family, StdMember::AppendOther};
    }
    if (name == "assign") {
      if (isString && n == 1 && isPointerToConstChar(param(0)))
        return StdFnTag{family, StdMember::AssignCStr};
      return StdFnTag{family, StdMember::AssignOther};
    }
    if (m == StdMember::PushBack && isString &&
        !(n == 1 && isCharParam(param(0))))
      return StdFnTag{family, StdMember::MutateOther};
    if (m == StdMember::Swap && !(n == 1 && param(0)->isReferenceType()))
      return StdFnTag{family, StdMember::MutateOther};
    if (m != StdMember::None)
      return StdFnTag{family, m};
    return StdFnTag{family, StdMember::MutateOther};
  }

  StdMemberTraits traits(StdFamily, StdMember member) const override {
    return glibcxxTraits(member);
  }

  uint64_t inlineCapacity(StdFamily family,
                          const clang::CXXRecordDecl *rd) const override {
    return family == basicString ? readGlibcxxLocalCapacity(rd) : 0;
  }

  TierRule tierRule(StdFamily family) const override {
    return family == basicString ? TierRule::SizeThreshold : TierRule::None;
  }

  std::optional<bool> valueWhenInline(StdFamily family,
                                      StdMember member) const override {
    if (family == basicString && member == StdMember::RepIsLocal)
      return true;
    return std::nullopt;
  }

  bool runsNoProgramCode(const StdCallInfo &info) const override {
    // Check `stringView` before `mayCallAllocationFunctions`: a view never
    // allocates, whereas `CtorCopy`/`CtorCStr`/`CtorCStrLen` can allocate on
    // `basic_string`.
    if (info.family == stringView) {
      switch (info.member) {
      case StdMember::CtorDefault:
      case StdMember::CtorCopy:
      case StdMember::CtorCStr:
      case StdMember::CtorCStrLen:
      case StdMember::Dtor:
      case StdMember::CopyAssign:
      case StdMember::Swap:
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Data:
      case StdMember::Begin:
      case StdMember::End:
      case StdMember::Index:
      case StdMember::Front:
      case StdMember::Back:
      case StdMember::MaxSize:
      case StdMember::CompareStr:
      case StdMember::CompareCStr:
      case StdMember::CompareView:
      case StdMember::EqualViewView:
      case StdMember::LessViewView:
      case StdMember::LessEqViewView:
      case StdMember::GreaterViewView:
      case StdMember::GreaterEqViewView:
      case StdMember::ThreeWayViewView:
      case StdMember::ObserveOther:
        return true;
      case StdMember::MutateOther: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        return md && !md->isConst() && md->getIdentifier() &&
               (md->getName() == "remove_prefix" ||
                md->getName() == "remove_suffix") &&
               md->getNumParams() == 1 &&
               isSizeParam(md->getParamDecl(0)->getType());
      }
      default:
        return false;
      }
    }
    if (info.family == span) {
      // Check `span` before `mayCallAllocationFunctions`: a non-owning view
      // never allocates on default/copy/raw-pointer+count construction, copy
      // assignment, or destruction. Range/iterator constructors stay
      // `CtorOther`
      // (`false`) because user `begin()`/`size()`/`to_address()` may run code.
      switch (info.member) {
      case StdMember::CtorDefault:
      case StdMember::CtorCopy:
      case StdMember::CtorCStrLen:
      case StdMember::Dtor:
      case StdMember::CopyAssign:
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Data:
      case StdMember::Begin:
      case StdMember::End:
      case StdMember::Index:
      case StdMember::Front:
      case StdMember::Back:
      case StdMember::MaxSize:
        return true;
      case StdMember::ObserveOther: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || !md->isConst() || !md->getIdentifier())
          return false;
        if (md->getNumParams() == 0 && isConstReverseIterName(md->getName()))
          return true;
        return isSpanObserverOrSubspan(md);
      }
      default:
        return false;
      }
    }
    if (info.family == seqIter) {
      // `isGlibcxxSeqIterSpec` guarantees primary
      // `__gnu_cxx::__normal_iterator<T*, Container>` with raw pointer
      // `_M_current`: all iterator arithmetic/comparisons/dereferences run no
      // program code (mutating ops only write the local iterator slot).
      switch (info.member) {
      case StdMember::IterEq:
      case StdMember::IterNe:
      case StdMember::IterCmp:
      case StdMember::IterDeref:
      case StdMember::IterArrow:
      case StdMember::IterIndex:
      case StdMember::IterBase:
      case StdMember::IterDiff:
      case StdMember::IterOffset:
      case StdMember::IterInc:
      case StdMember::IterDec:
      case StdMember::IterAdvance:
      case StdMember::IterRetreat:
        return true;
      default:
        return false;
      }
    }
    if (mayCallAllocationFunctions(info.member))
      return false;
    if (info.family == basicString) {
      // `basic_string::erase(pos, n)` calls `_M_check` ->
      // `__throw_out_of_range` which constructs `std::out_of_range` and may
      // call replaceable
      // `::operator new`; iterator `erase` calls `_M_erase` directly.
      return !mayThrowOutOfRange(info);
    }
    if (isAssociativeFamily(info.family)) {
      switch (info.member) {
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Begin:
      case StdMember::End:
        return true;
      case StdMember::ObserveOther: {
        // Unordered header observers (`bucket_count`, `load_factor`, 0-arg
        // `max_load_factor`) and ordered const reverse-iterator getters run no
        // user hooks; `max_bucket_count()` may call custom allocator
        // `max_size()` and stays false.
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || !md->isConst() || md->getNumParams() != 0 ||
            !md->getIdentifier())
          return false;
        llvm::StringRef nm = md->getName();
        bool isUnordered =
            info.family == unorderedMap || info.family == unorderedMultiMap ||
            info.family == unorderedSet || info.family == unorderedMultiSet;
        if (isUnordered)
          return nm == "bucket_count" || nm == "load_factor" ||
                 nm == "max_load_factor";
        return isConstReverseIterName(nm);
      }
      case StdMember::Find:
      case StdMember::Count:
      case StdMember::Contains:
      case StdMember::LowerBound:
      case StdMember::UpperBound:
      case StdMember::EqualRange: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || md->getNumParams() != 1)
          return false;
        auto getStdStringCharType = [](clang::QualType qt) -> clang::QualType {
          if (qt.isNull())
            return {};
          const auto *sp =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  qt.getCanonicalType()->getAsCXXRecordDecl());
          if (!sp ||
              (!isGlibcxxBasicStringSpec(sp) && !isGlibcxxStringViewSpec(sp)))
            return {};
          return typeArg(sp, 0).getCanonicalType().getUnqualifiedType();
        };
        auto isStdTuple2Partial =
            [](const clang::ClassTemplatePartialSpecializationDecl *ps) {
              if (!ps || ps->getTemplateArgs().size() != 1 ||
                  ps->getTemplateArgs()[0].getKind() !=
                      clang::TemplateArgument::Pack)
                return false;
              auto pack = ps->getTemplateArgs()[0].getPackAsArray();
              if (pack.size() != 2)
                return false;
              for (const clang::TemplateArgument &a : pack) {
                if (a.getKind() != clang::TemplateArgument::Type)
                  return false;
                clang::QualType t = a.getAsType();
                if (t.hasQualifiers() ||
                    !llvm::isa<clang::TemplateTypeParmType>(t.getTypePtr()))
                  return false;
              }
              return true;
            };
        // Extracts element types of primary `std::pair<A, B>` or standard
        // `std::tuple<Ts...>` (1..8 non-reference elements; admits libstdc++'s
        // standard 2-element partial specialization `tuple<_T1, _T2>`).
        auto extractOrderedComposite =
            [&](clang::QualType qt,
                llvm::SmallVectorImpl<clang::QualType> &elems) -> int {
          // Returns 1 for `std::pair`, 2 for `std::tuple`, 0 otherwise.
          if (qt.isNull())
            return 0;
          const auto *sp =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  qt.getCanonicalType()->getAsCXXRecordDecl());
          if (!sp || !sp->getIdentifier() || !sp->isInStdNamespace() ||
              sp->isExplicitSpecialization())
            return 0;
          llvm::StringRef nm = sp->getName();
          if (nm == "pair") {
            if (!sp->getSpecializedTemplateOrPartial()
                     .is<clang::ClassTemplateDecl *>() ||
                sp->getTemplateArgs().size() != 2)
              return 0;
            clang::QualType a0 = typeArg(sp, 0), a1 = typeArg(sp, 1);
            if (a0.isNull() || a1.isNull() || a0->isReferenceType() ||
                a1->isReferenceType())
              return 0;
            elems.push_back(a0);
            elems.push_back(a1);
            return 1;
          }
          if (nm == "tuple") {
            if (auto *ps =
                    sp->getSpecializedTemplateOrPartial()
                        .dyn_cast<clang::ClassTemplatePartialSpecializationDecl
                                      *>()) {
              if (!isStdTuple2Partial(ps))
                return 0;
            } else if (!sp->getSpecializedTemplateOrPartial()
                            .is<clang::ClassTemplateDecl *>()) {
              return 0;
            }
            if (sp->getTemplateArgs().size() != 1 ||
                sp->getTemplateArgs()[0].getKind() !=
                    clang::TemplateArgument::Pack)
              return 0;
            auto pack = sp->getTemplateArgs()[0].getPackAsArray();
            if (pack.empty() || pack.size() > 8)
              return 0;
            for (const clang::TemplateArgument &a : pack) {
              if (a.getKind() != clang::TemplateArgument::Type)
                return 0;
              clang::QualType et = a.getAsType();
              if (et.isNull() || et->isReferenceType())
                return 0;
              elems.push_back(et);
            }
            return 2;
          }
          return 0;
        };
        auto matchOrderedCompositeElem = [&](auto &self, clang::QualType kt,
                                             clang::QualType lt,
                                             unsigned depth) -> bool {
          if (depth > 2 || kt.isNull() || lt.isNull())
            return false;
          clang::QualType ck = kt.getCanonicalType();
          clang::QualType cl = lt.getCanonicalType();
          if (ck->isArithmeticType() && !ck->isEnumeralType() &&
              cl->isArithmeticType() && !cl->isEnumeralType())
            return true;
          if (ck->isPointerType() && cl->isPointerType())
            return true;
          clang::QualType kc = getStdStringCharType(ck);
          clang::QualType lc = getStdStringCharType(cl);
          if (!kc.isNull() && !lc.isNull() && kc == lc)
            return true;
          if (depth < 2) {
            llvm::SmallVector<clang::QualType, 4> ke, le;
            int kk = extractOrderedComposite(ck, ke);
            int lk = extractOrderedComposite(cl, le);
            if (kk != 0 && kk == lk && ke.size() == le.size()) {
              for (size_t i = 0; i < ke.size(); ++i)
                if (!self(self, ke[i], le[i], depth + 1))
                  return false;
              return true;
            }
          }
          return false;
        };
        clang::QualType lookupArg = md->getParamDecl(0)
                                        ->getType()
                                        .getNonReferenceType()
                                        .getCanonicalType();
        bool lookupIsArith =
            lookupArg->isArithmeticType() && !lookupArg->isEnumeralType();
        bool lookupIsPtr = lookupArg->isPointerType();
        clang::QualType lookupStrChar = getStdStringCharType(lookupArg);
        llvm::SmallVector<clang::QualType, 4> tmpElems;
        bool lookupIsComposite =
            extractOrderedComposite(lookupArg, tmpElems) != 0;
        if (!lookupIsArith && !lookupIsPtr && lookupStrChar.isNull() &&
            !lookupIsComposite)
          return false;
        const auto *spec =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                md->getParent());
        if (!spec || spec->isExplicitSpecialization() ||
            !spec->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>())
          return false;
        clang::QualType keyTy = typeArg(spec, 0);
        if (keyTy.isNull())
          return false;
        clang::QualType canonKey = keyTy.getCanonicalType();
        bool keyIsArith =
            canonKey->isArithmeticType() && !canonKey->isEnumeralType();
        bool keyIsPtr = canonKey->isPointerType();
        clang::QualType keyStrChar = getStdStringCharType(keyTy);
        bool keyIsStr = !keyStrChar.isNull();
        tmpElems.clear();
        bool keyIsPair = extractOrderedComposite(canonKey, tmpElems) != 0 &&
                         lookupIsComposite &&
                         matchOrderedCompositeElem(matchOrderedCompositeElem,
                                                   canonKey, lookupArg, 0);
        bool kindMatch = (keyIsArith && lookupIsArith) ||
                         (keyIsPtr && lookupIsPtr) ||
                         (keyIsStr && !lookupStrChar.isNull() &&
                          keyStrChar == lookupStrChar) ||
                         keyIsPair;
        if (!kindMatch)
          return false;
        auto isStdKeyOrVoidFunctor = [&](clang::QualType ft,
                                         llvm::ArrayRef<llvm::StringRef> names,
                                         bool isHash) {
          const auto *fs =
              llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  ft->getAsCXXRecordDecl());
          if (!fs || !fs->getIdentifier() || !fs->isInStdNamespace() ||
              !llvm::is_contained(names, fs->getName()) ||
              fs->getTemplateArgs().size() != 1 ||
              fs->getTemplateArgs()[0].getKind() !=
                  clang::TemplateArgument::Type)
            return false;
          clang::QualType targ = fs->getTemplateArgs()[0].getAsType();
          if (targ.isNull())
            return false;
          if (targ->isVoidType())
            return !isHash;
          clang::QualType canonTarg = targ.getCanonicalType();
          if (keyIsPair) {
            if (isHash ||
                canonTarg.getUnqualifiedType() != canonKey.getUnqualifiedType())
              return false;
            if (fs->isExplicitSpecialization() ||
                !fs->getSpecializedTemplateOrPartial()
                     .is<clang::ClassTemplateDecl *>())
              return false;
            if (!fs->hasDefinition()) {
              if (const auto *ctd = fs->getSpecializedTemplate()) {
                llvm::SmallVector<
                    clang::ClassTemplatePartialSpecializationDecl *, 4>
                    partials;
                ctd->getPartialSpecializations(partials);
                for (const auto *ps : partials) {
                  if (ps->getTemplateArgs().size() != 1 ||
                      ps->getTemplateArgs()[0].getKind() !=
                          clang::TemplateArgument::Type)
                    return false;
                  clang::QualType pat = ps->getTemplateArgs()[0].getAsType();
                  auto *patPtr = pat->getAs<clang::PointerType>();
                  if (!patPtr || patPtr->getPointeeType().hasQualifiers() ||
                      !llvm::isa<clang::TemplateTypeParmType>(
                          patPtr->getPointeeType().getTypePtr()))
                    return false;
                }
              }
            }
            return true;
          }
          if (keyIsStr) {
            if (canonTarg.getUnqualifiedType() != canonKey.getUnqualifiedType())
              return false;
            if (!isHash && (fs->isExplicitSpecialization() ||
                            !fs->getSpecializedTemplateOrPartial()
                                 .is<clang::ClassTemplateDecl *>()))
              return false;
            return true;
          }
          if (keyIsPtr) {
            if (!canonTarg->isPointerType())
              return false;
            if (fs->isExplicitSpecialization())
              return false;
            // Standard `std::hash<_Tp *>`, `std::less<_Tp *>`, and
            // `std::greater<_Tp *>` in libstdc++ are partial specializations on
            // an unqualified pointer to a template type parameter, while
            // `std::equal_to<T *>` instantiates the primary template.
            auto isStdPtrPartial =
                [](const clang::ClassTemplatePartialSpecializationDecl *ps) {
                  if (!ps || ps->getTemplateArgs().size() != 1 ||
                      ps->getTemplateArgs()[0].getKind() !=
                          clang::TemplateArgument::Type)
                    return false;
                  clang::QualType pat = ps->getTemplateArgs()[0].getAsType();
                  auto *patPtr = pat->getAs<clang::PointerType>();
                  return patPtr && !patPtr->getPointeeType().hasQualifiers() &&
                         llvm::isa<clang::TemplateTypeParmType>(
                             patPtr->getPointeeType().getTypePtr());
                };
            if (auto *ps =
                    fs->getSpecializedTemplateOrPartial()
                        .dyn_cast<
                            clang::ClassTemplatePartialSpecializationDecl *>())
              return isStdPtrPartial(ps);
            if (!fs->getSpecializedTemplateOrPartial()
                     .is<clang::ClassTemplateDecl *>())
              return false;
            if (fs->hasDefinition())
              return !isHash;
            // Incomplete specialization (not yet instantiated): reject if any
            // custom pointer partial specialization exists; for `std::hash`,
            // also require the standard `hash<_Tp *>` partial specialization.
            const auto *ctd = fs->getSpecializedTemplate();
            if (!ctd)
              return false;
            llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *,
                              4>
                partials;
            ctd->getPartialSpecializations(partials);
            bool sawStdPtr = false;
            for (const auto *ps : partials) {
              if (isStdPtrPartial(ps)) {
                sawStdPtr = true;
                continue;
              }
              if (ps->getTemplateArgs().size() == 1 &&
                  ps->getTemplateArgs()[0].getKind() ==
                      clang::TemplateArgument::Type &&
                  ps->getTemplateArgs()[0].getAsType()->isPointerType())
                return false;
            }
            return !isHash || sawStdPtr;
          }
          if (!canonTarg->isArithmeticType() || canonTarg->isEnumeralType())
            return false;
          if (!isHash && (fs->isExplicitSpecialization() ||
                          !fs->getSpecializedTemplateOrPartial()
                               .is<clang::ClassTemplateDecl *>()))
            return false;
          return true;
        };
        bool isOrdered = info.family == map || info.family == multiMap ||
                         info.family == set || info.family == multiSet;
        bool isMap = info.family == map || info.family == multiMap ||
                     info.family == unorderedMap ||
                     info.family == unorderedMultiMap;
        // Reject custom / fancy-pointer allocators whose
        // `pointer::operator->()` can run arbitrary user code during node
        // traversal.
        unsigned allocIdx = isOrdered ? (isMap ? 3u : 2u) : (isMap ? 4u : 3u);
        clang::QualType allocTy = typeArg(spec, allocIdx);
        const auto *allocSpec =
            allocTy.isNull() ? nullptr
                             : llvm::dyn_cast_if_present<
                                   clang::ClassTemplateSpecializationDecl>(
                                   allocTy->getAsCXXRecordDecl());
        if (!allocSpec || !allocSpec->getIdentifier() ||
            allocSpec->getName() != "allocator" ||
            !allocSpec->isInStdNamespace() ||
            allocSpec->isExplicitSpecialization() ||
            !allocSpec->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>())
          return false;
        if (isOrdered) {
          clang::QualType compTy = typeArg(spec, isMap ? 2 : 1);
          return !compTy.isNull() &&
                 isStdKeyOrVoidFunctor(compTy, {"less", "greater"},
                                       /*isHash=*/false);
        }
        if (info.member == StdMember::LowerBound ||
            info.member == StdMember::UpperBound)
          return false;
        clang::QualType hashTy = typeArg(spec, isMap ? 2 : 1);
        clang::QualType eqTy = typeArg(spec, isMap ? 3 : 2);
        return !hashTy.isNull() && !eqTy.isNull() &&
               isStdKeyOrVoidFunctor(hashTy, {"hash"}, /*isHash=*/true) &&
               isStdKeyOrVoidFunctor(eqTy, {"equal_to"}, /*isHash=*/false);
      }
      default:
        return false;
      }
    }
    if (info.family == array) {
      switch (info.member) {
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Data:
      case StdMember::Begin:
      case StdMember::End:
      case StdMember::Index:
      case StdMember::Front:
      case StdMember::Back:
      case StdMember::MaxSize:
        return true;
      case StdMember::ObserveOther: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || !md->isConst() || !md->getIdentifier())
          return false;
        return md->getNumParams() == 0 && isConstReverseIterName(md->getName());
      }
      default:
        return false;
      }
    }
    if (info.family != vector)
      return false;
    // Pointer-only vector operations touch no elements.
    switch (info.member) {
    case StdMember::CtorDefault:
    case StdMember::CtorMove:
    case StdMember::Swap:
    case StdMember::Size:
    case StdMember::Empty:
    case StdMember::Capacity:
    case StdMember::Data:
    case StdMember::Begin:
    case StdMember::End:
    case StdMember::Index:
    case StdMember::Front:
    case StdMember::Back:
    case StdMember::MaxSize:
      return true;
    case StdMember::ObserveOther: {
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      return md && md->isConst() && md->getNumParams() == 0 &&
             md->getIdentifier() && isConstReverseIterName(md->getName());
    }
    default:
      break;
    }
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
    if (elem->isDependentType())
      return false;
    // `vector::erase` invokes `std::move`, which can select a user-defined
    // assignment template or using-declared `operator=`.
    if (info.member == StdMember::Erase)
      return elementMovesAsBytes(elem, md->getASTContext());
    // `Clear` and `PopBack` only destroy elements.
    return !elem.isDestructedType();
  }

  bool readsSourceOnly(const StdCallInfo &info) const override {
    switch (info.member) {
    case StdMember::AppendStr:
    case StdMember::EqualStrStr:
    case StdMember::CompareStr:
    case StdMember::LessStrStr:
    case StdMember::LessEqStrStr:
    case StdMember::GreaterStrStr:
    case StdMember::GreaterEqStrStr:
    case StdMember::ThreeWayStrStr:
      return info.family == basicString;
    case StdMember::CtorCopy:
    case StdMember::CopyAssign:
      break;
    default:
      return false;
    }
    if (info.family == basicString)
      return true;
    if (info.family != vector)
      return false;
    const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
        getFunctionDecl(info.callee));
    const auto *vec =
        md ? llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                 md->getParent())
           : nullptr;
    return vec && copyReadsSourceOnly(typeArg(vec, 0), vec->getASTContext());
  }

  std::optional<ElementCost>
  elementCost(clang::QualType elem, bool isMove,
              llvm::function_ref<ElementCost(clang::QualType)> nestedCopy)
      const override {
    if (const auto *up = plainStdSpecialization(
            elem, "unique_ptr", /*allowStandardArrayPartial=*/true)) {
      clang::ASTContext &ast = up->getASTContext();
      return isMove && isPrimaryStdDefaultDeleteOf(typeArg(up, 1),
                                                   typeArg(up, 0), ast)
                 ? ElementCost::NoUserCode
                 : ElementCost::UserCode;
    }
    if (plainStdSpecialization(elem, "shared_ptr"))
      return ElementCost::NoUserCode;
    const auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
            elem->getAsCXXRecordDecl());
    if (!spec)
      return std::nullopt;
    if (isGlibcxxArraySpec(spec)) {
      clang::QualType t = typeArg(spec, 0);
      if (!t.isNull())
        return nestedCopy(t);
    }
    if (isGlibcxxBasicStringSpec(spec))
      return isMove ? ElementCost::NoUserCode : ElementCost::Allocates;
    if (isGlibcxxVectorSpec(spec)) {
      if (isMove)
        return ElementCost::NoUserCode;
      clang::QualType t = typeArg(spec, 0);
      return nestedCopy(t) == ElementCost::UserCode ? ElementCost::UserCode
                                                    : ElementCost::Allocates;
    }
    return std::nullopt;
  }
};

} // namespace

std::unique_ptr<LibraryModel> createGlibcxxModel() {
  return std::make_unique<GlibcxxModel>();
}

} // namespace cir::stdlib
