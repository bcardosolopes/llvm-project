//===- FollyModel.cpp - The std-library layer's model of folly ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// What the raised std-library layer knows of folly containers:
// - folly::basic_fbstring<char, std::char_traits<char>, std::allocator<char>,
//   folly::fbstring_core<char>> (StdKind::String, 3-tier Small/Medium/Large
//   with COW large tier, so TierRule::None).
// - folly::fbvector<T, std::allocator<T>> (T != bool, StdKind::Sequence).
// - folly::small_vector<T, MaxInline, ...> (T != bool, StdKind::Sequence,
//   inlineCapacity = MaxInline, TierRule::None).
// - folly::F14{Fast,Value,Node,Vector}{Map,Set} (StdKind::HashTable).
// - folly::sorted_vector_{map,set} (StdKind::Ordered) with GrowthPolicy = void,
//   std::allocator, and a vetted contiguous backing container (std::vector,
//   folly::fbvector, or folly::small_vector).
// - folly::IOBuf (StdKind::Buffer).
//
// Soundness rules audited against folly headers:
// - fbstring large tier is reference-counted (COW): non-const operator[],
//   begin(), end(), front(), back(), data(), and at() call mutableData() which
//   may unshare and allocate, so only const overloads are classified as
//   observers while non-const overloads map to MutateOther. Copy ctor and copy
//   assignment increment the shared refcount reachable from the source and map
//   to CtorOther / AssignOther.
// - IOBuf shares buffers on copy (copy ctor/assign -> CtorOther/AssignOther);
//   writableData() and reserve(minHeadroom, minTailroom) map to MutateOther;
//   only const data() maps to Data.
// - small_vector::reserve(n) maps to Reserve only under the default
// heap-capable
//   policy; non-default policies (e.g. NoHeap / in_situ_only) map reserve to
//   MutateOther so a loop reserve hoist cannot throw earlier than push_back.
// - Every unrecognized member (const or non-const) maps to MutateOther so
//   StdQueries never assumes read-only on mutable/atomic fields without reading
//   the body.
//
//===----------------------------------------------------------------------===//

#include "LibraryVetting.h"
#include "StdLibraryModel.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/RecordLayout.h"
#include "clang/AST/Type.h"
#include "llvm/ADT/StringSwitch.h"

namespace cir::stdlib {

namespace {

static bool isTopLevelNamespace(const clang::DeclContext *dc,
                                llvm::StringRef name) {
  while (dc && dc->isInlineNamespace())
    dc = dc->getParent();
  const auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(dc);
  return ns && ns->getIdentifier() && ns->getName() == name &&
         ns->getParent()->getRedeclContext()->isTranslationUnit();
}

static bool isInFollyNamespace(const clang::Decl *d) {
  return d && isTopLevelNamespace(d->getDeclContext(), "folly");
}

static bool isInFollyDetailNamespace(const clang::Decl *d) {
  const clang::DeclContext *dc = d ? d->getDeclContext() : nullptr;
  while (dc && dc->isInlineNamespace())
    dc = dc->getParent();
  const auto *detailNs = llvm::dyn_cast_if_present<clang::NamespaceDecl>(dc);
  return detailNs && detailNs->getIdentifier() &&
         detailNs->getName() == "detail" &&
         isTopLevelNamespace(detailNs->getParent(), "folly");
}

static bool isInFollyF14DetailNamespace(const clang::Decl *d) {
  const clang::DeclContext *dc = d ? d->getDeclContext() : nullptr;
  while (dc && dc->isInlineNamespace())
    dc = dc->getParent();
  const auto *detailNs = llvm::dyn_cast_if_present<clang::NamespaceDecl>(dc);
  if (!detailNs || !detailNs->getIdentifier() ||
      detailNs->getName() != "detail")
    return false;
  dc = detailNs->getParent();
  while (dc && dc->isInlineNamespace())
    dc = dc->getParent();
  const auto *f14Ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(dc);
  return f14Ns && f14Ns->getIdentifier() && f14Ns->getName() == "f14" &&
         isTopLevelNamespace(f14Ns->getParent(), "folly");
}

static bool isStdNamed(const clang::NamedDecl *d, llvm::StringRef name) {
  return d && d->getIdentifier() && d->getName() == name &&
         d->getDeclContext()->isStdNamespace();
}

static clang::QualType
typeArg(const clang::ClassTemplateSpecializationDecl *spec, unsigned i) {
  const auto &args = spec->getTemplateArgs();
  if (i >= args.size() || args[i].getKind() != clang::TemplateArgument::Type)
    return {};
  return args[i].getAsType();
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
  clang::QualType arg = typeArg(spec, 0);
  return !arg.isNull() && arg.getCanonicalType() == elt.getCanonicalType();
}

static bool isStdCharTraitsOf(clang::QualType traits, clang::QualType c) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          traits->getAsCXXRecordDecl());
  if (!spec || !isStdNamed(spec, "char_traits"))
    return false;
  clang::QualType arg = typeArg(spec, 0);
  return !arg.isNull() && arg.getCanonicalType() == c.getCanonicalType();
}

static bool isCharType(clang::QualType c) {
  return !c.isNull() && (c.getCanonicalType()->isSpecificBuiltinType(
                             clang::BuiltinType::Char_S) ||
                         c.getCanonicalType()->isSpecificBuiltinType(
                             clang::BuiltinType::Char_U));
}

static bool isStdCharStringView(clang::QualType t) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl());
  if (!spec || !isStdNamed(spec, "basic_string_view") ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  clang::QualType ch = typeArg(spec, 0);
  clang::QualType tr = typeArg(spec, 1);
  if (ch.isNull() || !ch->isCharType() || tr.isNull())
    return false;
  const auto *trSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          tr->getAsCXXRecordDecl());
  if (!trSpec || !isStdNamed(trSpec, "char_traits"))
    return false;
  clang::QualType trCh = typeArg(trSpec, 0);
  return !trCh.isNull() && trCh->isCharType();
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

static bool isElementValueOrConstRefParam(clang::QualType t,
                                          const clang::CXXRecordDecl *rd) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || spec->getTemplateArgs().size() == 0)
    return false;
  const clang::TemplateArgument &elt = spec->getTemplateArgs()[0];
  if (elt.getKind() != clang::TemplateArgument::Type)
    return false;
  clang::ASTContext &ctx = rd->getASTContext();
  if (const auto *r = t->getAs<clang::LValueReferenceType>()) {
    clang::QualType pointee = r->getPointeeType();
    return pointee.isConstQualified() &&
           ctx.hasSameUnqualifiedType(pointee, elt.getAsType());
  }
  return ctx.hasSameUnqualifiedType(t, elt.getAsType());
}

static bool isInitList(clang::QualType t) {
  if (const auto *r = t->getAs<clang::ReferenceType>())
    t = r->getPointeeType();
  return isStdNamed(t->getAsCXXRecordDecl(), "initializer_list");
}

static bool
isFollyFBStringSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "basic_fbstring" ||
      !isInFollyNamespace(spec))
    return false;
  clang::QualType c = typeArg(spec, 0), traits = typeArg(spec, 1),
                  alloc = typeArg(spec, 2), storage = typeArg(spec, 3);
  if (!isCharType(c) || traits.isNull() || alloc.isNull() || storage.isNull())
    return false;
  if (!isStdCharTraitsOf(traits, c) || !isStdAllocatorOf(alloc, c))
    return false;
  const auto *stSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          storage->getAsCXXRecordDecl());
  return stSpec && stSpec->getIdentifier() &&
         stSpec->getName() == "fbstring_core" && isInFollyNamespace(stSpec);
}

static bool
isFollyFBVectorSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "fbvector" ||
      !isInFollyNamespace(spec))
    return false;
  clang::QualType t = typeArg(spec, 0), alloc = typeArg(spec, 1);
  return !t.isNull() && !alloc.isNull() && !t->isBooleanType() &&
         isStdAllocatorOf(alloc, t);
}

static bool
isFollyRangeSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "Range" ||
      !isInFollyNamespace(spec) || spec->isExplicitSpecialization() ||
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
  if (args.size() != 1 || args[0].getKind() != clang::TemplateArgument::Type ||
      !args[0].getAsType()->isPointerType())
    return false;
  const clang::CXXRecordDecl *def = spec->getDefinition();
  if (!def) {
    if (const auto *ctd = spec->getSpecializedTemplate())
      if (const auto *td = ctd->getTemplatedDecl())
        def = td->getDefinition();
  }
  if (!def || def->isPolymorphic() || def->getNumBases() != 0)
    return false;
  auto it = def->field_begin();
  if (it == def->field_end() || !it->getIdentifier() || it->getName() != "b_")
    return false;
  ++it;
  if (it == def->field_end() || !it->getIdentifier() || it->getName() != "e_")
    return false;
  return std::next(it) == def->field_end();
}

static bool
isConstCharRangeSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!isFollyRangeSpec(spec))
    return false;
  clang::QualType iter = spec->getTemplateArgs()[0].getAsType();
  const auto *pt = iter->getAs<clang::PointerType>();
  if (!pt)
    return false;
  clang::QualType pointee = pt->getPointeeType();
  return pointee.isConstQualified() && pointee->isCharType();
}

static bool isFollyConstCharRangeParam(clang::QualType t) {
  if (t.isNull())
    return false;
  if (const auto *r = t->getAs<clang::LValueReferenceType>()) {
    if (!r->getPointeeType().isConstQualified())
      return false;
    t = r->getPointeeType();
  }
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl());
  return isConstCharRangeSpec(spec);
}

/// True when `t` is `folly::Range<Elem *>` (or `const Range<Elem *> &`) whose
/// pointee element type is a built-in arithmetic/character type (so element
/// comparisons and searches cannot invoke user-defined operators).
static bool isScalarFollyRangeType(clang::QualType t) {
  if (t.isNull())
    return false;
  clang::QualType canon = t.getNonReferenceType().getCanonicalType();
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          canon->getAsCXXRecordDecl());
  if (!isFollyRangeSpec(spec))
    return false;
  clang::QualType elem =
      spec->getTemplateArgs()[0].getAsType()->getPointeeType();
  return !elem.isNull() && elem.getCanonicalType()->isArithmeticType() &&
         !elem.getCanonicalType()->isEnumeralType();
}

static bool isConstCharArrayRef(clang::QualType t) {
  const auto *rt = t.getCanonicalType()->getAs<clang::LValueReferenceType>();
  if (!rt || !rt->getPointeeType().isConstQualified())
    return false;
  const auto *cat = llvm::dyn_cast<clang::ConstantArrayType>(
      rt->getPointeeType().getTypePtr());
  return cat && cat->getElementType()->isCharType();
}

static bool isRangeObserverName(llvm::StringRef name) {
  return llvm::StringSwitch<bool>(name)
      .Cases("subpiece", "substr", "uncheckedSubpiece", "compare", "contains",
             true)
      .Cases("startsWith", "endsWith", "starts_with", "ends_with", true)
      .Cases("find", "rfind", "find_first_of", "find_last_of",
             "find_first_not_of", "find_last_not_of", true)
      .Default(false);
}

static bool isConstReverseIterName(llvm::StringRef name) {
  return name == "rbegin" || name == "crbegin" || name == "rend" ||
         name == "crend";
}

static bool isSafeScalarRangeParam(clang::QualType t) {
  if (t.isNull())
    return false;
  clang::QualType nr = t.getNonReferenceType().getCanonicalType();
  if (nr->isArithmeticType() && !nr->isEnumeralType())
    return true;
  if (const auto *p = nr->getAs<clang::PointerType>())
    return p->getPointeeType().getCanonicalType()->isArithmeticType() &&
           !p->getPointeeType().getCanonicalType()->isEnumeralType();
  return isScalarFollyRangeType(t);
}

static bool
isFollySmallVectorSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() || spec->getName() != "small_vector" ||
      !isInFollyNamespace(spec) || spec->isExplicitSpecialization() ||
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
  clang::QualType t = typeArg(spec, 0);
  if (t.isNull() || t->isBooleanType())
    return false;
  const auto &args = spec->getTemplateArgs();
  return args.size() >= 2 &&
         args[1].getKind() == clang::TemplateArgument::Integral;
}

/// True when `small_vector<Value, RequestedMaxInline, Policy>` uses the default
/// heap-capable `Policy = void` (giving `size_t` size type and heap fallback).
/// Rejects narrow `policy_size_type<uint8_t/uint16_t>` (whose `max_size()` is
/// below `isReserveDead`'s bound) and `policy_in_situ_only<true>` policies.
static bool smallVectorAllowsHeapReserve(const clang::CXXRecordDecl *rd) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec)
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args.size() <= 2)
    return true;
  if (args[2].getKind() == clang::TemplateArgument::Type)
    return args[2].getAsType()->isVoidType();
  return false;
}

static bool
hasNoPartialSpecsWhenUndef(const clang::ClassTemplateSpecializationDecl *spec) {
  if (spec->hasDefinition())
    return true;
  if (const auto *ctd = spec->getSpecializedTemplate()) {
    llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
        partials;
    ctd->getPartialSpecializations(partials);
    if (!partials.empty())
      return false;
  }
  return true;
}

static bool isStdVectorOf(clang::QualType cont, clang::QualType elem) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          cont->getAsCXXRecordDecl());
  if (!spec || !isStdNamed(spec, "vector") ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !hasNoPartialSpecsWhenUndef(spec))
    return false;
  clang::QualType t = typeArg(spec, 0), alloc = typeArg(spec, 1);
  return !t.isNull() && !alloc.isNull() && !t->isBooleanType() &&
         t.getCanonicalType() == elem.getCanonicalType() &&
         isStdAllocatorOf(alloc, t);
}

static bool isStdPairOf(clang::QualType pairTy, clang::QualType firstTy,
                        clang::QualType secondTy) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          pairTy->getAsCXXRecordDecl());
  if (!spec || !isStdNamed(spec, "pair") || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !hasNoPartialSpecsWhenUndef(spec))
    return false;
  clang::QualType a = typeArg(spec, 0), b = typeArg(spec, 1);
  return !a.isNull() && !b.isNull() &&
         a.getCanonicalType() == firstTy.getCanonicalType() &&
         b.getCanonicalType() == secondTy.getCanonicalType();
}

static bool
isStdPtrPartialSpec(const clang::ClassTemplatePartialSpecializationDecl *ps) {
  if (!ps)
    return false;
  const auto &args = ps->getTemplateArgs();
  if (args.size() != 1 && args.size() != 2)
    return false;
  if (args[0].getKind() != clang::TemplateArgument::Type)
    return false;
  if (args.size() == 2 && (args[1].getKind() != clang::TemplateArgument::Type ||
                           !args[1].getAsType()->isVoidType() ||
                           args[1].getAsType().hasQualifiers()))
    return false;
  clang::QualType pat = args[0].getAsType();
  auto *patPtr = pat->getAs<clang::PointerType>();
  return patPtr && !patPtr->getPointeeType().hasQualifiers() &&
         llvm::isa<clang::TemplateTypeParmType>(
             patPtr->getPointeeType().getTypePtr());
}

static bool
isStdPtrFunctorSpec(const clang::ClassTemplateSpecializationDecl *spec,
                    bool requirePartial) {
  if (!spec || spec->isExplicitSpecialization())
    return false;
  if (auto *ps =
          spec->getSpecializedTemplateOrPartial()
              .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>())
    return isStdPtrPartialSpec(ps);
  if (!spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (spec->hasDefinition())
    return !requirePartial;
  const auto *ctd = spec->getSpecializedTemplate();
  if (!ctd)
    return false;
  llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 4>
      partials;
  ctd->getPartialSpecializations(partials);
  bool sawStdPtr = false;
  for (const auto *ps : partials) {
    if (isStdPtrPartialSpec(ps)) {
      sawStdPtr = true;
      continue;
    }
    if (ps->getTemplateArgs().size() >= 1 &&
        ps->getTemplateArgs()[0].getKind() == clang::TemplateArgument::Type &&
        ps->getTemplateArgs()[0].getAsType()->isPointerType())
      return false;
  }
  return !requirePartial || sawStdPtr;
}

static bool isStdStatelessComparator(clang::QualType compTy) {
  if (compTy.isNull())
    return false;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          compTy->getAsCXXRecordDecl());
  if (!spec || (!isStdNamed(spec, "less") && !isStdNamed(spec, "greater")))
    return false;
  clang::QualType arg = typeArg(spec, 0);
  if (arg.isNull())
    return false;
  // Standard transparent `std::less<void>` / `std::greater<void>` is an
  // explicit specialization; reject cv-qualified `void` and all other explicit
  // specializations.
  if (spec->isExplicitSpecialization())
    return arg->isVoidType() && !arg.hasQualifiers();
  if (arg.getCanonicalType()->isPointerType())
    return isStdPtrFunctorSpec(spec, /*requirePartial=*/false);
  if (!spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  if (spec->hasDefinition())
    return true;
  // Allow libstdc++'s standard pointer partial specialization `less<_Tp *>` /
  // `greater<_Tp *>` to coexist when checking an incomplete non-pointer spec.
  const auto *ctd = spec->getSpecializedTemplate();
  if (!ctd)
    return false;
  llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 4>
      partials;
  ctd->getPartialSpecializations(partials);
  for (const auto *ps : partials)
    if (!isStdPtrPartialSpec(ps))
      return false;
  return true;
}

static const clang::ClassTemplateSpecializationDecl *
vettedSortedVectorBacking(clang::QualType cont, clang::QualType elem) {
  if (cont.isNull() || elem.isNull() || elem->isBooleanType())
    return nullptr;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          cont->getAsCXXRecordDecl());
  if (!spec)
    return nullptr;
  if (isStdVectorOf(cont, elem))
    return spec;
  if (isFollyFBVectorSpec(spec) &&
      typeArg(spec, 0).getCanonicalType() == elem.getCanonicalType())
    return spec;
  if (isFollySmallVectorSpec(spec) &&
      typeArg(spec, 0).getCanonicalType() == elem.getCanonicalType())
    return spec;
  return nullptr;
}

static bool
isFollySortedVectorSetSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() ||
      spec->getName() != "sorted_vector_set" || !isInFollyNamespace(spec) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !hasNoPartialSpecsWhenUndef(spec))
    return false;
  if (spec->getTemplateArgs().size() != 5)
    return false;
  clang::QualType elem = typeArg(spec, 0), alloc = typeArg(spec, 2),
                  growth = typeArg(spec, 3), cont = typeArg(spec, 4);
  if (elem.isNull() || elem->isBooleanType() || alloc.isNull() ||
      growth.isNull() || !growth->isVoidType() || cont.isNull())
    return false;
  return isStdAllocatorOf(alloc, elem) &&
         vettedSortedVectorBacking(cont, elem) != nullptr;
}

static bool
isFollySortedVectorMapSpec(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || !spec->getIdentifier() ||
      spec->getName() != "sorted_vector_map" || !isInFollyNamespace(spec) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !hasNoPartialSpecsWhenUndef(spec))
    return false;
  if (spec->getTemplateArgs().size() != 6)
    return false;
  clang::QualType key = typeArg(spec, 0), val = typeArg(spec, 1),
                  alloc = typeArg(spec, 3), growth = typeArg(spec, 4),
                  cont = typeArg(spec, 5);
  if (key.isNull() || val.isNull() || alloc.isNull() || growth.isNull() ||
      !growth->isVoidType() || cont.isNull())
    return false;
  const auto *allocSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          alloc->getAsCXXRecordDecl());
  if (!allocSpec || !isStdNamed(allocSpec, "allocator"))
    return false;
  clang::QualType pairTy = typeArg(allocSpec, 0);
  if (pairTy.isNull() || !isStdPairOf(pairTy, key, val))
    return false;
  return isStdAllocatorOf(alloc, pairTy) &&
         vettedSortedVectorBacking(cont, pairTy) != nullptr;
}

static bool isBuiltInCharType(clang::QualType c) {
  if (c.isNull())
    return false;
  clang::QualType canon = c.getCanonicalType();
  return canon->isSpecificBuiltinType(clang::BuiltinType::Char_S) ||
         canon->isSpecificBuiltinType(clang::BuiltinType::Char_U);
}

static bool isVettedCharStringish(clang::QualType qt,
                                  bool *isStdTypeOut = nullptr) {
  if (qt.isNull())
    return false;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          qt.getCanonicalType()->getAsCXXRecordDecl());
  if (!spec || !spec->getIdentifier())
    return false;
  if (isFollyFBStringSpec(spec)) {
    if (isStdTypeOut)
      *isStdTypeOut = false;
    return isBuiltInCharType(typeArg(spec, 0));
  }
  if (isFollyRangeSpec(spec)) {
    if (isStdTypeOut)
      *isStdTypeOut = false;
    clang::QualType it = typeArg(spec, 0);
    if (it.isNull())
      return false;
    const auto *pt = it.getCanonicalType()->getAs<clang::PointerType>();
    return pt && pt->getPointeeType().isConstQualified() &&
           !pt->getPointeeType().isVolatileQualified() &&
           isBuiltInCharType(pt->getPointeeType());
  }
  if (spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  const clang::DeclContext *dc = spec->getDeclContext();
  bool inStd = dc->isStdNamespace();
  if (!inStd) {
    if (const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc))
      inStd = ns->getIdentifier() && ns->getName() == "__cxx11" &&
              ns->getParent() && ns->getParent()->isStdNamespace();
  }
  if (!inStd)
    return false;
  llvm::StringRef nm = spec->getName();
  if (nm == "basic_string") {
    clang::QualType c = typeArg(spec, 0), tr = typeArg(spec, 1),
                    al = typeArg(spec, 2);
    if (!isBuiltInCharType(c) || tr.isNull() || al.isNull() ||
        !isStdCharTraitsOf(tr, c) || !isStdAllocatorOf(al, c))
      return false;
    if (isStdTypeOut)
      *isStdTypeOut = true;
    return true;
  }
  if (nm == "basic_string_view") {
    clang::QualType c = typeArg(spec, 0), tr = typeArg(spec, 1);
    if (!isBuiltInCharType(c) || tr.isNull() || !isStdCharTraitsOf(tr, c))
      return false;
    if (isStdTypeOut)
      *isStdTypeOut = true;
    return true;
  }
  return false;
}

static bool isEmptyWrapperDef(const clang::CXXRecordDecl *def) {
  if (!def || def->getNumBases() != 1 || !def->field_empty())
    return false;
  for (const clang::Decl *d : def->decls()) {
    if (d->isImplicit() ||
        llvm::isa<clang::TypedefNameDecl, clang::StaticAssertDecl>(d))
      continue;
    return false;
  }
  return true;
}

static int
extractFollyOrderedComposite(clang::QualType qt,
                             llvm::SmallVectorImpl<clang::QualType> &elems);

/// Non-enum builtin integers plus `float`/`double` (all specialized by
/// `folly/hash/Hash.h`; excludes enums whose `operator==` is ADL-
/// overloadable and `long double` which `Hash.h` leaves unspecialized).
static bool isVettedFollyScalarType(clang::QualType t) {
  if (t.isNull())
    return false;
  clang::QualType c = t.getCanonicalType();
  if (c->isEnumeralType())
    return false;
  if (c->isIntegerType())
    return true;
  if (const auto *bt = c->getAs<clang::BuiltinType>())
    return bt->getKind() == clang::BuiltinType::Float ||
           bt->getKind() == clang::BuiltinType::Double;
  return false;
}

static bool isVettedF14CompositeKey(clang::QualType keyTy, unsigned depth = 0) {
  if (depth >= 4)
    return false;
  llvm::SmallVector<clang::QualType, 4> elems;
  if (!extractFollyOrderedComposite(keyTy, elems))
    return false;
  for (clang::QualType e : elems) {
    clang::QualType ce = e.getCanonicalType();
    if (isVettedFollyScalarType(ce) || ce->isPointerType())
      continue;
    bool isStdStr = false;
    if (isVettedCharStringish(e, &isStdStr) && isStdStr)
      continue;
    if (isVettedF14CompositeKey(e, depth + 1))
      continue;
    return false;
  }
  return true;
}

static bool isFollyDetailScalarHasherBase(const clang::CXXRecordDecl *def,
                                          clang::QualType canonKey) {
  if (!isEmptyWrapperDef(def))
    return false;
  clang::QualType baseTy = def->bases_begin()->getType();
  const auto *baseSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          baseTy->getAsCXXRecordDecl());
  if (!baseSpec || !isInFollyDetailNamespace(baseSpec) ||
      !baseSpec->getIdentifier() || baseSpec->isExplicitSpecialization() ||
      !baseSpec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>())
    return false;
  llvm::StringRef bname = baseSpec->getName();
  if (bname != "integral_hasher" && bname != "float_hasher")
    return false;
  clang::QualType baseArg = typeArg(baseSpec, 0);
  return !baseArg.isNull() && baseArg.getCanonicalType().getUnqualifiedType() ==
                                  canonKey.getUnqualifiedType();
}

/// True when `def` matches `folly/hash/Hash.h`'s `hasher<bool>`:
/// stateless (`field_empty()`, no bases) with only `constexpr` `operator()`.
static bool isFollyPureBoolHasher(const clang::CXXRecordDecl *def) {
  if (!def || def->getNumBases() != 0 || !def->field_empty())
    return false;
  bool sawOp = false;
  for (const clang::Decl *d : def->decls()) {
    if (d->isImplicit() ||
        llvm::isa<clang::TypedefNameDecl, clang::StaticAssertDecl>(d))
      continue;
    const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(d);
    if (!md || md->getOverloadedOperator() != clang::OO_Call ||
        !md->isConstexpr())
      return false;
    sawOp = true;
  }
  return sawOp;
}

/// True when `def` matches `folly/hash/Hash.h`'s explicit
/// `hasher<std::string>` / `hasher<std::string_view>`: stateless, zero bases,
/// and its `operator()` body returns solely a
/// `folly::hash::SpookyHashV2::Hash64` call (with member `data()`/`size()`
/// calls on its parameter and literals).
static bool isFollySpookyStringHasher(const clang::CXXRecordDecl *def) {
  if (!def || def->getNumBases() != 0 || !def->field_empty())
    return false;
  const clang::CXXMethodDecl *callOp = nullptr;
  for (const clang::Decl *d : def->decls()) {
    if (d->isImplicit() ||
        llvm::isa<clang::TypedefNameDecl, clang::StaticAssertDecl>(d))
      continue;
    const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(d);
    if (!md || md->getOverloadedOperator() != clang::OO_Call || callOp)
      return false;
    callOp = md;
  }
  if (!callOp || !callOp->hasBody())
    return false;
  const auto *body = llvm::dyn_cast<clang::CompoundStmt>(callOp->getBody());
  if (!body || body->size() != 1)
    return false;
  const auto *ret = llvm::dyn_cast<clang::ReturnStmt>(body->body_front());
  if (!ret || !ret->getRetValue())
    return false;
  const clang::Expr *e = ret->getRetValue()->IgnoreParenCasts();
  const auto *ce = llvm::dyn_cast<clang::CallExpr>(e);
  if (!ce || ce->getNumArgs() != 3)
    return false;
  const auto *callee =
      llvm::dyn_cast_or_null<clang::CXXMethodDecl>(ce->getDirectCallee());
  if (!callee || !callee->isStatic() || !callee->getIdentifier() ||
      callee->getName() != "Hash64")
    return false;
  const clang::CXXRecordDecl *parent = callee->getParent();
  if (!parent || !parent->getIdentifier() ||
      parent->getName() != "SpookyHashV2")
    return false;
  const auto *ns = llvm::dyn_cast_or_null<clang::NamespaceDecl>(
      parent->getDeclContext()->getRedeclContext());
  if (!ns || !ns->getIdentifier() || ns->getName() != "hash" ||
      !isInFollyNamespace(ns))
    return false;
  auto isParamMemberCall = [&](const clang::Expr *arg, llvm::StringRef name) {
    const auto *mc =
        llvm::dyn_cast<clang::CXXMemberCallExpr>(arg->IgnoreParenCasts());
    if (!mc)
      return false;
    const clang::CXXMethodDecl *m = mc->getMethodDecl();
    const auto *obj = llvm::dyn_cast<clang::DeclRefExpr>(
        mc->getImplicitObjectArgument()->IgnoreParenCasts());
    return m && m->getIdentifier() && m->getName() == name && obj &&
           obj->getDecl() == callOp->getParamDecl(0);
  };
  return isParamMemberCall(ce->getArg(0), "data") &&
         isParamMemberCall(ce->getArg(1), "size") &&
         llvm::isa<clang::IntegerLiteral>(ce->getArg(2)->IgnoreParenCasts());
}

static bool isFollyHasherCompositePartialSpec(
    const clang::ClassTemplatePartialSpecializationDecl *ps,
    int compositeKind) {
  if (!ps)
    return false;
  const auto &pArgs = ps->getTemplateArgs();
  if (pArgs.size() != 1 && pArgs.size() != 2)
    return false;
  if (pArgs.size() == 2) {
    if (pArgs[1].getKind() != clang::TemplateArgument::Type)
      return false;
    clang::QualType en = pArgs[1].getAsType();
    if (!en->isVoidType() || en.hasQualifiers())
      return false;
  }
  if (pArgs[0].getKind() != clang::TemplateArgument::Type)
    return false;
  const auto *tst =
      pArgs[0].getAsType()->getAs<clang::TemplateSpecializationType>();
  if (!tst)
    return false;
  const clang::TemplateDecl *td = tst->getTemplateName().getAsTemplateDecl();
  if (!td || !td->getIdentifier() || !td->isInStdNamespace())
    return false;
  llvm::ArrayRef<clang::TemplateArgument> args = tst->template_arguments();
  if (compositeKind == 1) {
    if (td->getName() != "pair" || args.size() != 2)
      return false;
    const clang::TemplateTypeParmType *parms[2] = {nullptr, nullptr};
    for (unsigned i = 0; i < 2; ++i) {
      if (args[i].getKind() != clang::TemplateArgument::Type)
        return false;
      clang::QualType t = args[i].getAsType();
      if (t.hasQualifiers())
        return false;
      parms[i] = llvm::dyn_cast<clang::TemplateTypeParmType>(t.getTypePtr());
      if (!parms[i])
        return false;
    }
    return parms[0]->getDepth() == parms[1]->getDepth() &&
           parms[0]->getIndex() != parms[1]->getIndex();
  }
  if (compositeKind == 2) {
    if (td->getName() != "tuple" || args.size() != 1)
      return false;
    clang::QualType argTy;
    if (args[0].getKind() == clang::TemplateArgument::Pack) {
      auto pack = args[0].getPackAsArray();
      if (pack.size() != 1 ||
          pack[0].getKind() != clang::TemplateArgument::Type)
        return false;
      argTy = pack[0].getAsType();
    } else if (args[0].getKind() == clang::TemplateArgument::Type) {
      argTy = args[0].getAsType();
    } else {
      return false;
    }
    const auto *pe =
        llvm::dyn_cast<clang::PackExpansionType>(argTy.getTypePtr());
    if (!pe)
      return false;
    clang::QualType pat = pe->getPattern();
    return !pat.hasQualifiers() &&
           llvm::isa<clang::TemplateTypeParmType>(pat.getTypePtr());
  }
  return false;
}

/// Recursively verifies that `folly::hasher` has no custom user explicit or
/// non-standard partial specialization for `keyTy` or any nested composite
/// element inside `keyTy`.
static bool verifyFollyHasherTree(const clang::DeclContext *follyNs,
                                  clang::QualType keyTy, unsigned depth = 0) {
  if (!follyNs || keyTy.isNull() || depth >= 5)
    return false;
  clang::QualType canonKey = keyTy.getCanonicalType().getUnqualifiedType();
  bool isScalar = isVettedFollyScalarType(canonKey);
  bool isPtr = canonKey->isPointerType();
  bool isStdStr = false;
  bool isStr = !isScalar && !isPtr && isVettedCharStringish(keyTy, &isStdStr) &&
               isStdStr;
  llvm::SmallVector<clang::QualType, 4> elems;
  int compKind = (!isScalar && !isPtr && !isStr)
                     ? extractFollyOrderedComposite(keyTy, elems)
                     : 0;
  if (!isScalar && !isPtr && !isStr && !compKind)
    return false;

  const clang::IdentifierInfo &hasherId =
      follyNs->getParentASTContext().Idents.get("hasher");
  for (const clang::NamedDecl *nd : follyNs->lookup(&hasherId)) {
    const auto *htd = llvm::dyn_cast<clang::ClassTemplateDecl>(nd);
    if (!htd)
      continue;
    for (const clang::ClassTemplateSpecializationDecl *hsp :
         htd->specializations()) {
      clang::QualType harg = typeArg(hsp, 0);
      if (harg.isNull() ||
          harg.getCanonicalType().getUnqualifiedType() != canonKey)
        continue;
      if (compKind) {
        if (hsp->isExplicitSpecialization())
          return false;
        auto *ps =
            hsp->getSpecializedTemplateOrPartial()
                .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>();
        if (!isFollyHasherCompositePartialSpec(ps, compKind))
          return false;
      } else if (isPtr) {
        if (!isStdPtrFunctorSpec(hsp, /*requirePartial=*/true))
          return false;
      } else if (isScalar) {
        if (hsp->isExplicitSpecialization()) {
          if (!hsp->hasDefinition())
            return false;
          const auto *def = hsp->getDefinition();
          if (!isFollyDetailScalarHasherBase(def, canonKey) &&
              !(canonKey->isBooleanType() && isFollyPureBoolHasher(def)))
            return false;
        } else if (!hsp->getSpecializedTemplateOrPartial()
                        .is<clang::ClassTemplateDecl *>()) {
          return false;
        }
      } else if (isStr) {
        if (hsp->isExplicitSpecialization()) {
          if (!hsp->hasDefinition() ||
              !isFollySpookyStringHasher(hsp->getDefinition()))
            return false;
        } else if (!hsp->getSpecializedTemplateOrPartial()
                        .is<clang::ClassTemplateDecl *>()) {
          return false;
        }
      }
    }
  }
  for (clang::QualType elem : elems)
    if (!verifyFollyHasherTree(follyNs, elem, depth + 1))
      return false;
  return true;
}

static bool isStatelessArithHasher(clang::QualType hashTy,
                                   clang::QualType keyTy) {
  if (hashTy.isNull() || keyTy.isNull())
    return false;
  clang::QualType canonKey = keyTy.getCanonicalType();
  bool keyIsEnum = canonKey->isEnumeralType();
  bool keyIsArith = !keyIsEnum && canonKey->isArithmeticType();
  bool keyIsPtr = canonKey->isPointerType();
  bool keyIsStdStr = false;
  bool keyIsStr = !keyIsArith && !keyIsEnum && !keyIsPtr &&
                  isVettedCharStringish(keyTy, &keyIsStdStr);
  bool keyIsComposite = !keyIsArith && !keyIsEnum && !keyIsPtr && !keyIsStr &&
                        isVettedF14CompositeKey(keyTy);
  if (!keyIsArith && !keyIsEnum && !keyIsPtr && !keyIsStr && !keyIsComposite)
    return false;
  clang::QualType canon = hashTy.getCanonicalType();
  if (canon->isVoidType())
    return keyIsArith;
  const auto *rd = canon->getAsCXXRecordDecl();
  if (!rd || !rd->getIdentifier())
    return false;
  if ((isVettedFollyScalarType(canonKey) || keyIsPtr || keyIsStdStr ||
       keyIsComposite) &&
      isInFollyNamespace(rd) && rd->getName() == "Hash" &&
      !llvm::isa<clang::ClassTemplateSpecializationDecl>(rd))
    return verifyFollyHasherTree(rd->getDeclContext()->getRedeclContext(),
                                 keyTy);
  const auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec)
    return false;
  clang::QualType arg = typeArg(spec, 0);
  if (arg.isNull() || arg.getCanonicalType().getUnqualifiedType() !=
                          canonKey.getUnqualifiedType())
    return false;
  if (keyIsComposite) {
    if (!isInFollyNamespace(spec) || spec->getName() != "hasher" ||
        spec->isExplicitSpecialization())
      return false;
    llvm::SmallVector<clang::QualType, 4> elems;
    int kind = extractFollyOrderedComposite(keyTy, elems);
    auto *ps = spec->getSpecializedTemplateOrPartial()
                   .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>();
    return isFollyHasherCompositePartialSpec(ps, kind) &&
           verifyFollyHasherTree(spec->getDeclContext()->getRedeclContext(),
                                 keyTy);
  }
  if (keyIsStr) {
    if (keyIsStdStr && isStdNamed(spec, "hash"))
      return true;
    if (isInFollyNamespace(spec) &&
        spec->getName() == "HeterogeneousAccessHash" &&
        !spec->isExplicitSpecialization() && spec->hasDefinition()) {
      const auto *def = spec->getDefinition();
      if (isEmptyWrapperDef(def)) {
        clang::QualType baseTy = def->bases_begin()->getType();
        const auto *baseSpec =
            llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                baseTy->getAsCXXRecordDecl());
        if (baseSpec && isInFollyDetailNamespace(baseSpec) &&
            baseSpec->getIdentifier() &&
            baseSpec->getName() == "TransparentRangeHash" &&
            isBuiltInCharType(typeArg(baseSpec, 0)))
          return true;
        if (keyIsStdStr && baseSpec && isStdNamed(baseSpec, "hash")) {
          clang::QualType baseArg = typeArg(baseSpec, 0);
          return !baseArg.isNull() &&
                 baseArg.getCanonicalType().getUnqualifiedType() ==
                     canonKey.getUnqualifiedType();
        }
      }
    }
    return false;
  }
  if (keyIsPtr) {
    if (isStdNamed(spec, "hash"))
      return isStdPtrFunctorSpec(spec, /*requirePartial=*/true);
    if (isInFollyNamespace(spec) && spec->getName() == "hasher")
      return isStdPtrFunctorSpec(spec, /*requirePartial=*/true);
    if (isInFollyNamespace(spec) &&
        spec->getName() == "HeterogeneousAccessHash" &&
        !spec->isExplicitSpecialization() &&
        spec->getSpecializedTemplateOrPartial()
            .is<clang::ClassTemplateDecl *>() &&
        spec->hasDefinition()) {
      const auto *def = spec->getDefinition();
      if (def->getNumBases() == 1) {
        clang::QualType baseTy = def->bases_begin()->getType();
        const auto *baseSpec =
            llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                baseTy->getAsCXXRecordDecl());
        if (baseSpec && isStdNamed(baseSpec, "hash") &&
            isStdPtrFunctorSpec(baseSpec, /*requirePartial=*/true)) {
          clang::QualType baseArg = typeArg(baseSpec, 0);
          return !baseArg.isNull() &&
                 baseArg.getCanonicalType().getUnqualifiedType() ==
                     canonKey.getUnqualifiedType();
        }
      }
    }
    return false;
  }
  if (isStdNamed(spec, "hash")) {
    if (keyIsEnum)
      return !spec->isExplicitSpecialization() &&
             spec->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>();
    return true;
  }
  if (keyIsEnum) {
    // Reject any user explicit specialization of
    // `folly::HeterogeneousAccessHash` or `folly::hasher` for this enum, and
    // verify `folly::hasher<E>` has no user explicit specialization in
    // `namespace folly`!
    if (isInFollyNamespace(spec) &&
        (spec->getName() == "HeterogeneousAccessHash" ||
         spec->getName() == "hasher") &&
        !spec->isExplicitSpecialization()) {
      // Check no explicit specialization `folly::hasher<E>` exists in `folly`.
      const clang::DeclContext *follyNs =
          spec->getDeclContext()->getRedeclContext();
      const clang::IdentifierInfo &hasherId =
          follyNs->getParentASTContext().Idents.get("hasher");
      for (const clang::NamedDecl *nd : follyNs->lookup(&hasherId)) {
        if (const auto *htd = llvm::dyn_cast<clang::ClassTemplateDecl>(nd)) {
          for (const clang::ClassTemplateSpecializationDecl *hsp :
               htd->specializations()) {
            clang::QualType harg = typeArg(hsp, 0);
            if (!harg.isNull() &&
                harg.getCanonicalType().getUnqualifiedType() ==
                    canonKey.getUnqualifiedType() &&
                hsp->isExplicitSpecialization())
              return false;
          }
        }
      }
      // Also reject if `std::hash<E>` has an explicit specialization in `std`
      // (`folly::HeterogeneousAccessHash<E>` / `folly::hasher<E>` can route to
      // `std::hash<E>` for enum types!).
      const clang::ASTContext &ast = spec->getASTContext();
      const clang::IdentifierInfo &stdId = ast.Idents.get("std");
      const clang::IdentifierInfo &stdHashId = ast.Idents.get("hash");
      for (const clang::NamedDecl *stdNd :
           ast.getTranslationUnitDecl()->lookup(&stdId)) {
        const auto *stdNs = llvm::dyn_cast<clang::NamespaceDecl>(stdNd);
        if (!stdNs)
          continue;
        for (const clang::NamedDecl *nd :
             stdNs->getRedeclContext()->lookup(&stdHashId)) {
          if (const auto *htd = llvm::dyn_cast<clang::ClassTemplateDecl>(nd)) {
            for (const clang::ClassTemplateSpecializationDecl *hsp :
                 htd->specializations()) {
              clang::QualType harg = typeArg(hsp, 0);
              if (!harg.isNull() &&
                  harg.getCanonicalType().getUnqualifiedType() ==
                      canonKey.getUnqualifiedType() &&
                  hsp->isExplicitSpecialization())
                return false;
            }
          }
        }
      }
      // For `HeterogeneousAccessHash<E>`, also verify it is the primary
      // template (or empty wrapper around `folly::hasher<E>` / `std::hash<E>`).
      if (spec->getName() == "HeterogeneousAccessHash")
        return spec->getSpecializedTemplateOrPartial()
                   .is<clang::ClassTemplateDecl *>() ||
               (spec->hasDefinition() &&
                isEmptyWrapperDef(spec->getDefinition()));
      return true;
    }
    return false;
  }
  if (isInFollyNamespace(spec) && spec->getName() == "hasher" &&
      spec->isExplicitSpecialization() && spec->hasDefinition() &&
      isFollyDetailScalarHasherBase(spec->getDefinition(), canonKey))
    return true;
  if (isInFollyNamespace(spec) &&
      (spec->getName() == "HeterogeneousAccessHash" ||
       spec->getName() == "hasher") &&
      !spec->isExplicitSpecialization() &&
      spec->getSpecializedTemplateOrPartial()
          .is<clang::ClassTemplateDecl *>() &&
      hasNoPartialSpecsWhenUndef(spec))
    return true;
  return false;
}

static bool isStatelessArithKeyEqual(clang::QualType eqTy,
                                     clang::QualType keyTy) {
  if (eqTy.isNull() || keyTy.isNull())
    return false;
  clang::QualType canonKey = keyTy.getCanonicalType();
  bool keyIsEnum = canonKey->isEnumeralType();
  bool keyIsArith = !keyIsEnum && canonKey->isArithmeticType();
  bool keyIsPtr = canonKey->isPointerType();
  bool keyIsStr =
      !keyIsArith && !keyIsEnum && !keyIsPtr && isVettedCharStringish(keyTy);
  bool keyIsComposite = !keyIsArith && !keyIsEnum && !keyIsPtr && !keyIsStr &&
                        isVettedF14CompositeKey(keyTy);
  if (!keyIsArith && !keyIsEnum && !keyIsPtr && !keyIsStr && !keyIsComposite)
    return false;
  clang::QualType canon = eqTy.getCanonicalType();
  if (canon->isVoidType())
    return keyIsArith;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          canon->getAsCXXRecordDecl());
  if (!spec)
    return false;
  clang::QualType arg = typeArg(spec, 0);
  if (arg.isNull())
    return false;
  if (isStdNamed(spec, "equal_to")) {
    if (keyIsEnum &&
        !cir::stdlib::isStatelessEnumComparison(
            canonKey, canon, spec->getASTContext(), clang::OO_EqualEqual))
      return false;
    if (spec->isExplicitSpecialization())
      return arg->isVoidType() && !arg.hasQualifiers();
    return spec->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>() &&
           hasNoPartialSpecsWhenUndef(spec) &&
           arg.getCanonicalType().getUnqualifiedType() ==
               canonKey.getUnqualifiedType();
  }
  if (isInFollyNamespace(spec) &&
      spec->getName() == "HeterogeneousAccessEqualTo" &&
      !spec->isExplicitSpecialization() &&
      arg.getCanonicalType().getUnqualifiedType() ==
          canonKey.getUnqualifiedType()) {
    if (keyIsArith)
      return spec->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>() &&
             hasNoPartialSpecsWhenUndef(spec);
    if (keyIsEnum && !spec->hasDefinition()) {
      if (!spec->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>() ||
          !hasNoPartialSpecsWhenUndef(spec))
        return false;
      // Reject if `std::equal_to<E>` has any explicit specialization in `std`.
      const clang::ASTContext &ast = spec->getASTContext();
      const clang::IdentifierInfo &stdId = ast.Idents.get("std");
      const clang::IdentifierInfo &eqId = ast.Idents.get("equal_to");
      for (const clang::NamedDecl *stdNd :
           ast.getTranslationUnitDecl()->lookup(&stdId)) {
        const auto *stdNs = llvm::dyn_cast<clang::NamespaceDecl>(stdNd);
        if (!stdNs)
          continue;
        for (const clang::NamedDecl *nd :
             stdNs->getRedeclContext()->lookup(&eqId)) {
          if (const auto *etd = llvm::dyn_cast<clang::ClassTemplateDecl>(nd)) {
            for (const clang::ClassTemplateSpecializationDecl *esp :
                 etd->specializations()) {
              clang::QualType earg = typeArg(esp, 0);
              if (!earg.isNull() &&
                  earg.getCanonicalType().getUnqualifiedType() ==
                      canonKey.getUnqualifiedType() &&
                  esp->isExplicitSpecialization())
                return false;
            }
          }
        }
      }
      // Fail closed when `HeterogeneousAccessEqualTo<E>` has no definition
      // (cannot run Step 3 instantiated `operator()` body verification).
      return false;
    }
    if (!spec->hasDefinition())
      return false;
    const auto *def = spec->getDefinition();
    if (!isEmptyWrapperDef(def))
      return false;
    clang::QualType baseTy = def->bases_begin()->getType();
    const auto *baseSpec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
            baseTy->getAsCXXRecordDecl());
    if (keyIsStr && baseSpec && isInFollyDetailNamespace(baseSpec) &&
        baseSpec->getIdentifier() &&
        baseSpec->getName() == "TransparentRangeEqualTo" &&
        isBuiltInCharType(typeArg(baseSpec, 0)))
      return true;
    if (!spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>())
      return false;
    if (!baseSpec || !isStdNamed(baseSpec, "equal_to") ||
        baseSpec->isExplicitSpecialization() ||
        !baseSpec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() ||
        !hasNoPartialSpecsWhenUndef(baseSpec))
      return false;
    clang::QualType baseArg = typeArg(baseSpec, 0);
    if (baseArg.isNull() || baseArg.getCanonicalType().getUnqualifiedType() !=
                                canonKey.getUnqualifiedType())
      return false;
    if (keyIsEnum)
      return cir::stdlib::isStatelessEnumComparison(
          canonKey, baseTy, baseSpec->getASTContext(), clang::OO_EqualEqual);
    return true;
  }
  return false;
}

static bool isVettedCStringLookupType(clang::QualType qt) {
  if (qt.isNull())
    return false;
  clang::QualType c = qt.getCanonicalType();
  if (const auto *pt = c->getAs<clang::PointerType>()) {
    clang::QualType elem = pt->getPointeeType();
    return !elem.isVolatileQualified() && elem->isCharType();
  }
  if (const auto *at =
          llvm::dyn_cast<clang::ConstantArrayType>(c.getTypePtr())) {
    clang::QualType elem = at->getElementType();
    return !elem.isVolatileQualified() && elem->isCharType();
  }
  return false;
}

static bool isStatelessArithF14Lookup(const clang::CXXMethodDecl *md,
                                      bool isBasic, bool isMap) {
  if (!md || md->getNumParams() != 1)
    return false;
  clang::QualType lookupArg =
      md->getParamDecl(0)->getType().getNonReferenceType().getCanonicalType();
  bool lookupIsEnum = lookupArg->isEnumeralType();
  bool lookupIsArith = !lookupIsEnum && lookupArg->isArithmeticType();
  bool lookupIsCStr = isVettedCStringLookupType(lookupArg);
  bool lookupIsPtr = lookupArg->isPointerType();
  bool lookupIsStr =
      !lookupIsArith && !lookupIsEnum &&
      (lookupIsCStr || (!lookupIsPtr && isVettedCharStringish(lookupArg)));
  bool lookupIsComposite = !lookupIsArith && !lookupIsEnum && !lookupIsPtr &&
                           !lookupIsStr && isVettedF14CompositeKey(lookupArg);
  if (!lookupIsArith && !lookupIsEnum && !lookupIsPtr && !lookupIsStr &&
      !lookupIsComposite)
    return false;
  const auto *spec =
      llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(md->getParent());
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  auto isDefaultF14Alloc = [](clang::QualType allocTy) {
    if (allocTy.isNull())
      return false;
    if (allocTy->isVoidType() && !allocTy.hasQualifiers())
      return true;
    const auto *as =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
            allocTy->getAsCXXRecordDecl());
    return as && isStdNamed(as, "allocator") &&
           !as->isExplicitSpecialization() &&
           as->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>();
  };
  clang::QualType keyTy, hashTy, eqTy, allocTy;
  if (isBasic &&
      (spec->getName() == "F14BasicMap" || spec->getName() == "F14BasicSet")) {
    clang::QualType polTy = typeArg(spec, 0);
    const auto *polSpec =
        polTy.isNull()
            ? nullptr
            : llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                  polTy->getAsCXXRecordDecl());
    if (!polSpec || !isInFollyF14DetailNamespace(polSpec) ||
        polSpec->isExplicitSpecialization() ||
        !polSpec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() ||
        polSpec->getTemplateArgs().size() < 5)
      return false;
    llvm::StringRef pname = polSpec->getName();
    if (pname != "ValueContainerPolicy" && pname != "NodeContainerPolicy" &&
        pname != "VectorContainerPolicy")
      return false;
    keyTy = typeArg(polSpec, 0);
    hashTy = typeArg(polSpec, 2);
    eqTy = typeArg(polSpec, 3);
    allocTy = typeArg(polSpec, 4);
    // Real F14 `MapPolicyWithDefaults`/`SetPolicyWithDefaults` erase
    // `DefaultHasher<K>`/`DefaultKeyEqual<K>` to `void` in the policy template
    // arguments, then restore them via `using Hasher = ...` / `using KeyEqual =
    // ...` in `BasePolicy`. Resolve those member typedefs so pointer-key
    // validation inspects the actual `HeterogeneousAccess*` base classes.
    auto lookupPolicyType = [&](const clang::CXXRecordDecl *rd,
                                llvm::StringRef name) -> clang::QualType {
      auto self = [&](auto &&self, const clang::CXXRecordDecl *cur,
                      unsigned depth) -> clang::QualType {
        if (!cur || !cur->hasDefinition() || depth > 4)
          return {};
        const auto *def = cur->getDefinition();
        for (const clang::Decl *d : def->decls())
          if (const auto *td = llvm::dyn_cast<clang::TypedefNameDecl>(d))
            if (td->getIdentifier() && td->getName() == name)
              return td->getUnderlyingType();
        for (const clang::CXXBaseSpecifier &b : def->bases())
          if (auto found =
                  self(self, b.getType()->getAsCXXRecordDecl(), depth + 1);
              !found.isNull())
            return found;
        return {};
      };
      return self(self, rd, 0);
    };
    if (!hashTy.isNull() && hashTy->isVoidType())
      if (clang::QualType resolved = lookupPolicyType(polSpec, "Hasher");
          !resolved.isNull())
        hashTy = resolved;
    if (!eqTy.isNull() && eqTy->isVoidType())
      if (clang::QualType resolved = lookupPolicyType(polSpec, "KeyEqual");
          !resolved.isNull())
        eqTy = resolved;
  } else if (isMap) {
    if (spec->getTemplateArgs().size() < 5)
      return false;
    keyTy = typeArg(spec, 0);
    hashTy = typeArg(spec, 2);
    eqTy = typeArg(spec, 3);
    allocTy = typeArg(spec, 4);
  } else {
    if (spec->getTemplateArgs().size() < 4)
      return false;
    keyTy = typeArg(spec, 0);
    hashTy = typeArg(spec, 1);
    eqTy = typeArg(spec, 2);
    allocTy = typeArg(spec, 3);
  }
  if (keyTy.isNull())
    return false;
  clang::QualType canonKey = keyTy.getCanonicalType();
  bool keyIsEnum = canonKey->isEnumeralType();
  bool keyIsArith = !keyIsEnum && canonKey->isArithmeticType();
  bool keyIsPtr = canonKey->isPointerType();
  bool keyIsStr =
      !keyIsArith && !keyIsEnum && !keyIsPtr && isVettedCharStringish(keyTy);
  bool keyIsComposite = !keyIsArith && !keyIsEnum && !keyIsPtr && !keyIsStr &&
                        isVettedF14CompositeKey(keyTy);
  bool kindMatch =
      (keyIsArith && lookupIsArith) ||
      (keyIsEnum && lookupIsEnum &&
       lookupArg.getUnqualifiedType() == canonKey.getUnqualifiedType()) ||
      (keyIsPtr && lookupIsPtr) || (keyIsStr && lookupIsStr) ||
      (keyIsComposite && lookupIsComposite &&
       lookupArg.getUnqualifiedType() == canonKey.getUnqualifiedType());
  if (!kindMatch)
    return false;
  return isDefaultF14Alloc(allocTy) && isStatelessArithHasher(hashTy, keyTy) &&
         isStatelessArithKeyEqual(eqTy, keyTy);
}

static clang::QualType
sortedVectorCompareType(const clang::ClassTemplateSpecializationDecl *spec,
                        bool isMap) {
  return typeArg(spec, isMap ? 2 : 1);
}

static bool isStdTuple2PartialSpec(
    const clang::ClassTemplatePartialSpecializationDecl *ps) {
  if (!ps || ps->getTemplateArgs().size() != 1 ||
      ps->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Pack)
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
}

// Extracts element types of primary `std::pair<A, B>` or standard
// `std::tuple<Ts...>` (1..8 non-reference elements; admits libstdc++'s standard
// 2-element partial specialization `tuple<_T1, _T2>`).
// Returns 1 for `std::pair`, 2 for `std::tuple`, 0 otherwise.
static int
extractFollyOrderedComposite(clang::QualType qt,
                             llvm::SmallVectorImpl<clang::QualType> &elems) {
  if (qt.isNull())
    return 0;
  const auto *sp =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          qt.getCanonicalType()->getAsCXXRecordDecl());
  if (!sp || sp->isExplicitSpecialization())
    return 0;
  if (isStdNamed(sp, "pair")) {
    if (!sp->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() ||
        !hasNoPartialSpecsWhenUndef(sp) || sp->getTemplateArgs().size() != 2)
      return 0;
    clang::QualType a0 = typeArg(sp, 0), a1 = typeArg(sp, 1);
    if (a0.isNull() || a1.isNull() || a0->isReferenceType() ||
        a1->isReferenceType())
      return 0;
    elems.push_back(a0);
    elems.push_back(a1);
    return 1;
  }
  if (isStdNamed(sp, "tuple")) {
    if (auto *ps =
            sp->getSpecializedTemplateOrPartial()
                .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>()) {
      if (!isStdTuple2PartialSpec(ps))
        return 0;
    } else if (!sp->getSpecializedTemplateOrPartial()
                    .is<clang::ClassTemplateDecl *>()) {
      return 0;
    } else if (!sp->hasDefinition()) {
      if (const auto *ctd = sp->getSpecializedTemplate()) {
        llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 4>
            partials;
        ctd->getPartialSpecializations(partials);
        for (const auto *ps : partials)
          if (!isStdTuple2PartialSpec(ps))
            return 0;
      }
    }
    if (sp->getTemplateArgs().size() != 1 ||
        sp->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Pack)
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
}

static bool matchFollyOrderedCompositeElem(clang::QualType kt,
                                           clang::QualType lt,
                                           unsigned depth = 0) {
  if (depth > 2 || kt.isNull() || lt.isNull())
    return false;
  clang::QualType ck = kt.getCanonicalType();
  clang::QualType cl = lt.getCanonicalType();
  if (ck->isArithmeticType() && !ck->isEnumeralType() &&
      cl->isArithmeticType() && !cl->isEnumeralType())
    return true;
  if (ck->isPointerType() && cl->isPointerType())
    return true;
  if (isVettedCharStringish(ck) && isVettedCharStringish(cl))
    return true;
  if (depth < 2) {
    llvm::SmallVector<clang::QualType, 4> ke, le;
    int kk = extractFollyOrderedComposite(ck, ke);
    int lk = extractFollyOrderedComposite(cl, le);
    if (kk != 0 && kk == lk && ke.size() == le.size()) {
      for (size_t i = 0; i < ke.size(); ++i)
        if (!matchFollyOrderedCompositeElem(ke[i], le[i], depth + 1))
          return false;
      return true;
    }
  }
  return false;
}

static bool isStatelessArithSortedVectorLookup(const clang::CXXMethodDecl *md,
                                               bool isMap) {
  if (!md || md->getNumParams() != 1)
    return false;
  clang::QualType lookupArg =
      md->getParamDecl(0)->getType().getNonReferenceType().getCanonicalType();
  bool lookupIsArith =
      lookupArg->isArithmeticType() && !lookupArg->isEnumeralType();
  bool lookupIsPtr = lookupArg->isPointerType();
  bool lookupIsStr =
      !lookupIsArith && !lookupIsPtr && isVettedCharStringish(lookupArg);
  llvm::SmallVector<clang::QualType, 4> tmpElems;
  bool lookupIsComposite =
      !lookupIsArith && !lookupIsPtr && !lookupIsStr &&
      extractFollyOrderedComposite(lookupArg, tmpElems) != 0;
  if (!lookupIsArith && !lookupIsPtr && !lookupIsStr && !lookupIsComposite)
    return false;
  const auto *spec =
      llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(md->getParent());
  if (!spec || !(isMap ? isFollySortedVectorMapSpec(spec)
                       : isFollySortedVectorSetSpec(spec)))
    return false;
  clang::QualType keyTy = typeArg(spec, 0);
  if (keyTy.isNull())
    return false;
  clang::QualType canonKey = keyTy.getCanonicalType();
  bool keyIsArith = canonKey->isArithmeticType() && !canonKey->isEnumeralType();
  bool keyIsPtr = canonKey->isPointerType();
  bool keyIsStr = !keyIsArith && !keyIsPtr && isVettedCharStringish(keyTy);
  tmpElems.clear();
  bool keyIsPair = !keyIsArith && !keyIsPtr && !keyIsStr && lookupIsComposite &&
                   extractFollyOrderedComposite(canonKey, tmpElems) != 0 &&
                   matchFollyOrderedCompositeElem(canonKey, lookupArg);
  bool kindMatch = (keyIsArith && lookupIsArith) || (keyIsPtr && lookupIsPtr) ||
                   (keyIsStr && lookupIsStr) || keyIsPair;
  if (!kindMatch)
    return false;
  clang::QualType compTy = sortedVectorCompareType(spec, isMap);
  if (!isStdStatelessComparator(compTy))
    return false;
  const auto *compSpec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          compTy->getAsCXXRecordDecl());
  if (!compSpec)
    return false;
  clang::QualType compArg = typeArg(compSpec, 0);
  if (compArg.isNull())
    return false;
  if (compArg->isVoidType())
    return true;
  if (keyIsStr || keyIsPair)
    return compArg.getCanonicalType().getUnqualifiedType() ==
           canonKey.getUnqualifiedType();
  return keyIsPtr ? compArg.getCanonicalType()->isPointerType()
                  : (compArg.getCanonicalType()->isArithmeticType() &&
                     !compArg.getCanonicalType()->isEnumeralType());
}

static const clang::ClassTemplateSpecializationDecl *
sortedVectorBackingSpec(const clang::ClassTemplateSpecializationDecl *spec,
                        bool isMap) {
  clang::QualType cont = typeArg(spec, isMap ? 5 : 4);
  if (cont.isNull())
    return nullptr;
  return llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
      cont->getAsCXXRecordDecl());
}

static bool sortedVectorAllowsHeapReserve(
    const clang::ClassTemplateSpecializationDecl *spec, bool isMap) {
  const auto *backing = sortedVectorBackingSpec(spec, isMap);
  if (!backing)
    return false;
  if (isFollySmallVectorSpec(backing))
    return smallVectorAllowsHeapReserve(backing);
  return true;
}

static bool isFollyFBStringRef(clang::QualType t) {
  const auto *r = t->getAs<clang::LValueReferenceType>();
  if (!r || !r->getPointeeType().isConstQualified())
    return false;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          r->getPointeeType()->getAsCXXRecordDecl());
  return spec && isFollyFBStringSpec(spec);
}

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
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  // Never `basic_fbstring` (Large COW tier writes shared refcount and captures
  // the buffer pointer) or `IOBuf` (shared refcount + chain).
  if (isFollyFBVectorSpec(spec) ||
      (isFollySmallVectorSpec(spec) && smallVectorAllowsHeapReserve(spec)))
    return copyReadsSourceOnly(typeArg(spec, 0), ast, depth + 1);
  return false;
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
  case StdMember::EqualStrStr:
  case StdMember::CompareStr:
  case StdMember::LessStrStr:
  case StdMember::LessEqStrStr:
  case StdMember::GreaterStrStr:
  case StdMember::GreaterEqStrStr:
  case StdMember::ThreeWayStrStr:
  case StdMember::EqualViewView:
  case StdMember::LessViewView:
  case StdMember::LessEqViewView:
  case StdMember::GreaterViewView:
  case StdMember::GreaterEqViewView:
  case StdMember::ThreeWayViewView:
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

static StdMemberTraits follyTraits(StdMember member) {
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
  case StdMember::EqualStrStr:
  case StdMember::CompareStr:
    return {true, false, false, false};
  // `EqualStrCStr` / `EqualCStrStr` / `CompareCStr` call `traitsLength(rhs)`,
  // which throws `std::logic_error` (calling replaceable `::operator new`) on
  // a runtime null `const char*` pointer, and `CompareSub` throws
  // `std::out_of_range`, so they cannot be `observer = true` (like `At`).
  case StdMember::EqualStrCStr:
  case StdMember::EqualCStrStr:
  case StdMember::CompareCStr:
  case StdMember::CompareSub:
  case StdMember::LessStrStr:
  case StdMember::LessEqStrStr:
  case StdMember::GreaterStrStr:
  case StdMember::GreaterEqStrStr:
  case StdMember::ThreeWayStrStr:
  case StdMember::LessStrCStr:
  case StdMember::LessEqStrCStr:
  case StdMember::GreaterStrCStr:
  case StdMember::GreaterEqStrCStr:
  case StdMember::ThreeWayStrCStr:
  case StdMember::LessCStrStr:
  case StdMember::LessEqCStrStr:
  case StdMember::GreaterCStrStr:
  case StdMember::GreaterEqCStrStr:
  case StdMember::ThreeWayCStrStr:
  case StdMember::EqualViewView:
  case StdMember::LessViewView:
  case StdMember::LessEqViewView:
  case StdMember::GreaterViewView:
  case StdMember::GreaterEqViewView:
  case StdMember::ThreeWayViewView:
  case StdMember::CompareView:
  case StdMember::ToView:
  case StdMember::At:
  case StdMember::ObserveOther:
  case StdMember::None:
    return {false, false, false, false};
  // F14 and sorted_vector lookups invoke user `Hasher`/`KeyEqual`/`Compare`,
  // which may mutate mutable fields inside the container or capture `this`, so
  // mark `mutatesHeader = true` to require callee-body inspection in
  // `StdQueries`.
  case StdMember::Find:
  case StdMember::Count:
  case StdMember::Contains:
  case StdMember::LowerBound:
  case StdMember::UpperBound:
  case StdMember::EqualRange:
  default:
    return {false, true, false, false};
  }
}

class FollyModel final : public LibraryModel {
  StdFamily fbstring = StdFamily::None;
  StdFamily fbvector = StdFamily::None;
  StdFamily smallVector = StdFamily::None;
  StdFamily smallVectorSizePolicy = StdFamily::None;
  StdFamily f14FastMap = StdFamily::None;
  StdFamily f14ValueMap = StdFamily::None;
  StdFamily f14NodeMap = StdFamily::None;
  StdFamily f14VectorMap = StdFamily::None;
  StdFamily f14BasicMap = StdFamily::None;
  StdFamily f14FastSet = StdFamily::None;
  StdFamily f14ValueSet = StdFamily::None;
  StdFamily f14NodeSet = StdFamily::None;
  StdFamily f14VectorSet = StdFamily::None;
  StdFamily f14BasicSet = StdFamily::None;
  StdFamily iobuf = StdFamily::None;
  StdFamily range = StdFamily::None;
  StdFamily sortedVectorMap = StdFamily::None;
  StdFamily sortedVectorSet = StdFamily::None;

  bool isF14(StdFamily f) const {
    return f == f14FastMap || f == f14ValueMap || f == f14NodeMap ||
           f == f14VectorMap || f == f14BasicMap || f == f14FastSet ||
           f == f14ValueSet || f == f14NodeSet || f == f14VectorSet ||
           f == f14BasicSet;
  }

  bool isSortedVector(StdFamily f) const {
    return f == sortedVectorMap || f == sortedVectorSet;
  }

public:
  llvm::StringRef id() const override { return "folly"; }

  void registerFamilies(FamilyRegistrar &registrar) override {
    fbstring = registrar.add("folly.fbstring", StdKind::String);
    fbvector = registrar.add("folly.fbvector", StdKind::Sequence);
    smallVector = registrar.add("folly.small_vector", StdKind::Sequence);
    smallVectorSizePolicy =
        registrar.add("folly.small_vector_size_policy", StdKind::Helper);
    f14FastMap = registrar.add("folly.f14_fast_map", StdKind::HashTable);
    f14ValueMap = registrar.add("folly.f14_value_map", StdKind::HashTable);
    f14NodeMap = registrar.add("folly.f14_node_map", StdKind::HashTable);
    f14VectorMap = registrar.add("folly.f14_vector_map", StdKind::HashTable);
    f14BasicMap = registrar.add("folly.f14_basic_map", StdKind::HashTable);
    f14FastSet = registrar.add("folly.f14_fast_set", StdKind::HashTable);
    f14ValueSet = registrar.add("folly.f14_value_set", StdKind::HashTable);
    f14NodeSet = registrar.add("folly.f14_node_set", StdKind::HashTable);
    f14VectorSet = registrar.add("folly.f14_vector_set", StdKind::HashTable);
    f14BasicSet = registrar.add("folly.f14_basic_set", StdKind::HashTable);
    iobuf = registrar.add("folly.iobuf", StdKind::Buffer);
    range = registrar.add("folly.range", StdKind::View);
    sortedVectorMap =
        registrar.add("folly.sorted_vector_map", StdKind::Ordered);
    sortedVectorSet =
        registrar.add("folly.sorted_vector_set", StdKind::Ordered);
  }

  StdFamily recognizeRecord(const clang::RecordDecl *rd, bool) const override {
    if (!rd || !rd->getIdentifier())
      return StdFamily::None;
    if (isInFollyF14DetailNamespace(rd)) {
      const auto *spec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
      if (!spec || spec->isExplicitSpecialization() ||
          !spec->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>())
        return StdFamily::None;
      return llvm::StringSwitch<StdFamily>(spec->getName())
          .Cases("F14BasicMap", "F14VectorMapImpl", f14BasicMap)
          .Cases("F14BasicSet", "F14VectorSetImpl", f14BasicSet)
          .Default(StdFamily::None);
    }
    if (isInFollyDetailNamespace(rd)) {
      const auto *spec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
      if (spec && !spec->isExplicitSpecialization() &&
          spec->getSpecializedTemplateOrPartial()
              .is<clang::ClassTemplateDecl *>() &&
          spec->getName() == "IntegralSizePolicyBase" &&
          spec->getTemplateArgs().size() == 3 &&
          spec->getTemplateArgs()[2].getKind() ==
              clang::TemplateArgument::Integral &&
          spec->getTemplateArgs()[2].getAsIntegral().isZero())
        return smallVectorSizePolicy;
      return StdFamily::None;
    }
    if (!isInFollyNamespace(rd))
      return StdFamily::None;
    if (rd->getName() == "IOBuf" &&
        !llvm::isa<clang::ClassTemplateSpecializationDecl>(rd))
      return iobuf;
    const auto *spec =
        llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
    if (!spec)
      return StdFamily::None;
    if (isFollyFBStringSpec(spec))
      return fbstring;
    if (isFollyFBVectorSpec(spec))
      return fbvector;
    if (isFollySmallVectorSpec(spec))
      return smallVector;
    if (isFollyRangeSpec(spec))
      return range;
    if (isFollySortedVectorMapSpec(spec))
      return sortedVectorMap;
    if (isFollySortedVectorSetSpec(spec))
      return sortedVectorSet;
    if (spec->isExplicitSpecialization() ||
        !spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>())
      return StdFamily::None;
    return llvm::StringSwitch<StdFamily>(spec->getName())
        .Case("F14FastMap", f14FastMap)
        .Case("F14ValueMap", f14ValueMap)
        .Case("F14NodeMap", f14NodeMap)
        .Case("F14VectorMap", f14VectorMap)
        .Case("F14FastSet", f14FastSet)
        .Case("F14ValueSet", f14ValueSet)
        .Case("F14NodeSet", f14NodeSet)
        .Case("F14VectorSet", f14VectorSet)
        .Default(StdFamily::None);
  }

  std::optional<StdFnTag> classify(const clang::FunctionDecl *fd,
                                   bool stage) const override {
    const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd);
    if (!md) {
      if (!fd || fd->getNumParams() != 2 || !isInFollyNamespace(fd))
        return std::nullopt;
      if (fd->getTemplateSpecializationKind() ==
          clang::TSK_ExplicitSpecialization)
        return std::nullopt;
      if (const auto *defFD = fd->getDefinition();
          defFD && defFD->getTemplateSpecializationKind() ==
                       clang::TSK_ExplicitSpecialization)
        return std::nullopt;
      int op = -1;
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
      if (op < 0)
        return std::nullopt;
      clang::QualType p0 = fd->getParamDecl(0)->getType();
      clang::QualType p1 = fd->getParamDecl(1)->getType();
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
      static constexpr M viewView[] = {
          M::EqualViewView,   M::LessViewView,      M::LessEqViewView,
          M::GreaterViewView, M::GreaterEqViewView, M::ThreeWayViewView};
      if (isFollyConstCharRangeParam(p0) && isFollyConstCharRangeParam(p1))
        return StdFnTag{range, viewView[op]};
      if (isFollyConstCharRangeParam(p0) &&
          (isConstCharArrayRef(p1) || isPointerToConstChar(p1)))
        return StdFnTag{range, strCStr[op]};
      if ((isConstCharArrayRef(p0) || isPointerToConstChar(p0)) &&
          isFollyConstCharRangeParam(p1))
        return StdFnTag{range, cstrStr[op]};
      bool s0 = isFollyFBStringRef(p0);
      bool s1 = isFollyFBStringRef(p1);
      if (s0 && s1)
        return StdFnTag{fbstring, strStr[op]};
      if (s0 && isPointerToConstChar(p1))
        return StdFnTag{fbstring, strCStr[op]};
      if (isPointerToConstChar(p0) && s1)
        return StdFnTag{fbstring, cstrStr[op]};
      return std::nullopt;
    }
    if (md->isStatic())
      return std::nullopt;
    StdFamily family = recognizeRecord(md->getParent(), stage);
    if (family == StdFamily::None)
      return std::nullopt;

    const clang::CXXRecordDecl *rd = md->getParent();
    if (!cir::stdlib::isVettedLibraryMember(fd, rd))
      return std::nullopt;
    unsigned n = md->getNumParams();
    auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };

    if (family == smallVectorSizePolicy) {
      if (md->getIdentifier() && md->getName() == "isExtern" && md->isConst() &&
          n == 0)
        return StdFnTag{family, StdMember::RepIsLong};
      return std::nullopt;
    }

    if (family == range) {
      const auto *spec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
      bool isCharRange = spec && isConstCharRangeSpec(spec);
      if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
        if (ctor->isDefaultConstructor() && n == 0)
          return StdFnTag{family, StdMember::CtorDefault};
        if (ctor->isCopyConstructor() && n == 1)
          return StdFnTag{family, StdMember::CtorCopy};
        if (isCharRange && n == 1 && isPointerToConstChar(param(0)))
          return StdFnTag{family, StdMember::CtorCStr};
        if (n == 2 && isSizeParam(param(1)) &&
            ((isCharRange && isPointerToConstChar(param(0))) ||
             (!isCharRange && param(0)->isPointerType())))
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
      if (md->getOverloadedOperator() == clang::OO_Subscript) {
        if (n == 1 && isSizeParam(param(0)))
          return StdFnTag{family, StdMember::Index};
        return StdFnTag{family, StdMember::MutateOther};
      }
      if (const auto *conv = llvm::dyn_cast<clang::CXXConversionDecl>(md)) {
        if (isCharRange && md->isConst() && n == 0 &&
            isStdCharStringView(conv->getConversionType()))
          return StdFnTag{family, StdMember::ToView};
        return StdFnTag{family, StdMember::MutateOther};
      }
      if (md->getOverloadedOperator() != clang::OO_None || !md->getIdentifier())
        return StdFnTag{family, StdMember::MutateOther};
      llvm::StringRef name = md->getName();
      if (name == "clear" && !md->isConst() && n == 0)
        return StdFnTag{family, StdMember::Clear};
      if (name == "pop_back" && !md->isConst() && n == 0)
        return StdFnTag{family, StdMember::PopBack};
      if (name == "swap" && !md->isConst() && n == 1) {
        if (const auto *ref = param(0)->getAs<clang::LValueReferenceType>();
            ref && !ref->getPointeeType().isConstQualified() &&
            ref->getPointeeType()->getAsCXXRecordDecl() &&
            ref->getPointeeType()->getAsCXXRecordDecl()->getCanonicalDecl() ==
                rd->getCanonicalDecl())
          return StdFnTag{family, StdMember::Swap};
      }
      if (isCharRange && md->isConst() && name == "compare" && n == 1 &&
          isFollyConstCharRangeParam(param(0)))
        return StdFnTag{family, StdMember::CompareView};
      StdMember m = llvm::StringSwitch<StdMember>(name)
                        .Cases("size", "walk_size", StdMember::Size)
                        .Case("empty", StdMember::Empty)
                        .Case("data", StdMember::Data)
                        .Cases("begin", "cbegin", "start", StdMember::Begin)
                        .Cases("end", "cend", StdMember::End)
                        .Case("at", StdMember::At)
                        .Case("front", StdMember::Front)
                        .Case("back", StdMember::Back)
                        .Default(StdMember::None);
      if (m == StdMember::Size || m == StdMember::Empty ||
          m == StdMember::Data || m == StdMember::Begin || m == StdMember::End)
        return StdFnTag{family,
                        md->isConst() && n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::Front || m == StdMember::Back)
        return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::At)
        return StdFnTag{family, StdMember::At};
      if (md->isConst() && n == 0 && name == "castToConst")
        return StdFnTag{family, StdMember::ObserveOther};
      if (md->isConst() && isRangeObserverName(name) && n >= 1) {
        const auto *spec =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
        clang::QualType elem =
            spec ? spec->getTemplateArgs()[0].getAsType()->getPointeeType()
                 : clang::QualType();
        if (!elem.isNull() && elem.getCanonicalType()->isArithmeticType() &&
            !elem.getCanonicalType()->isEnumeralType()) {
          bool allSafe = true;
          for (unsigned i = 0; i < n; ++i)
            allSafe &= isSafeScalarRangeParam(param(i));
          if (allSafe)
            return StdFnTag{family, StdMember::ObserveOther};
        }
      }
      return StdFnTag{family, StdMember::MutateOther};
    }

    if (family == iobuf) {
      if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
        if (ctor->isDefaultConstructor() && n == 0)
          return StdFnTag{family, StdMember::CtorDefault};
        // Copy shares buffer refcount; move re-links adjacent chain nodes
        // (`next_->prev_`, `prev_->next_`), mutating memory outside `this`.
        return StdFnTag{family, StdMember::CtorOther};
      }
      if (llvm::isa<clang::CXXDestructorDecl>(md))
        return StdFnTag{family, StdMember::Dtor};
      if (md->getOverloadedOperator() == clang::OO_Equal)
        return StdFnTag{family, StdMember::AssignOther};
      if (!md->getIdentifier())
        return StdFnTag{family, StdMember::MutateOther};
      llvm::StringRef name = md->getName();
      if (md->isConst() && n == 0) {
        if (name == "length")
          return StdFnTag{family, StdMember::Size};
        if (name == "capacity")
          return StdFnTag{family, StdMember::Capacity};
        if (name == "data")
          return StdFnTag{family, StdMember::Data};
        if (llvm::StringSwitch<bool>(name)
                .Cases("tail", "headroom", "tailroom", "buffer", "bufferEnd",
                       true)
                .Cases("next", "prev", "isChained", "isManaged", "isManagedOne",
                       "getUserData", "getFreeFn", true)
                .Cases("countChainElements", "computeChainDataLength",
                       "computeChainCapacity", true)
                .Default(false))
          return StdFnTag{family, StdMember::ObserveOther};
      }
      if (name == "clear" && n == 0)
        return StdFnTag{family, StdMember::Clear};
      // `empty()` walks the entire circular chain (unlike head-only `length()`
      // and `clear()`), `isShared()`/`isSharedOne()` do atomic refcount loads,
      // and `writableData()` / `reserve(headroom, tailroom)` do not match
      // container observer / reserve contracts.
      return StdFnTag{family, StdMember::MutateOther};
    }

    if (isF14(family)) {
      if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
        if (ctor->isDefaultConstructor() && n == 0)
          return StdFnTag{family, StdMember::CtorDefault};
        if (ctor->isMoveConstructor() && n == 1)
          return StdFnTag{family, StdMember::CtorMove};
        if (stage && n >= 1 && isInitList(param(0)))
          return StdFnTag{family, StdMember::CtorInitList};
        // Copy construction runs user Hasher/KeyEqual/Allocator copy ctors
        // that may mutate or capture the source object.
        return StdFnTag{family, StdMember::CtorOther};
      }
      if (llvm::isa<clang::CXXDestructorDecl>(md))
        return StdFnTag{family, StdMember::Dtor};
      if (!md->getIdentifier())
        return StdFnTag{family, StdMember::MutateOther};
      StdMember m = llvm::StringSwitch<StdMember>(md->getName())
                        .Case("size", StdMember::Size)
                        .Case("empty", StdMember::Empty)
                        // max_size() and max_bucket_count() invoke
                        // AllocTraits::max_size() on F14's arbitrary allocator;
                        // bucket_count / load_factor / max_load_factor() /
                        // getAllocatedMemorySize / const reverse-iterators are
                        // 0-arg const observers.
                        .Cases("max_size", "bucket_count", "max_bucket_count",
                               "load_factor", "max_load_factor",
                               "getAllocatedMemorySize", "rbegin", "crbegin",
                               "rend", "crend", StdMember::ObserveOther)
                        .Cases("begin", "cbegin", StdMember::Begin)
                        .Cases("end", "cend", StdMember::End)
                        .Case("clear", StdMember::Clear)
                        .Case("reserve", StdMember::Reserve)
                        .Case("rehash", StdMember::Rehash)
                        .Case("find", StdMember::Find)
                        .Case("count", StdMember::Count)
                        .Case("contains", StdMember::Contains)
                        .Case("equal_range", StdMember::EqualRange)
                        .Case("insert", StdMember::Insert)
                        .Cases("emplace", "emplace_hint", StdMember::Emplace)
                        .Case("try_emplace", StdMember::TryEmplace)
                        .Case("erase", StdMember::Erase)
                        .Case("swap", StdMember::Swap)
                        .Default(StdMember::None);
      if (m == StdMember::Size || m == StdMember::Empty ||
          m == StdMember::ObserveOther)
        return StdFnTag{family,
                        md->isConst() && n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::Begin || m == StdMember::End)
        return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::EqualRange)
        return StdFnTag{family, n == 1 ? m : StdMember::MutateOther};
      if (m != StdMember::None)
        return StdFnTag{family, m};
      return StdFnTag{family, StdMember::MutateOther};
    }

    if (isSortedVector(family)) {
      const auto *spec =
          llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(rd);
      bool isMap = family == sortedVectorMap;
      bool statelessComp = spec && isStdStatelessComparator(
                                       sortedVectorCompareType(spec, isMap));
      bool allowsHeap = spec && sortedVectorAllowsHeapReserve(spec, isMap);
      if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
        if (ctor->isDefaultConstructor() && n == 0 && statelessComp)
          return StdFnTag{family, StdMember::CtorDefault};
        if (ctor->isMoveConstructor() && n == 1 && statelessComp)
          return StdFnTag{family, StdMember::CtorMove};
        if (stage && n >= 1 && isInitList(param(0)))
          return StdFnTag{family, StdMember::CtorInitList};
        return StdFnTag{family, StdMember::CtorOther};
      }
      if (llvm::isa<clang::CXXDestructorDecl>(md))
        return StdFnTag{family, StdMember::Dtor};
      if (md->getOverloadedOperator() == clang::OO_Equal)
        return StdFnTag{family, StdMember::AssignOther};
      if (md->getOverloadedOperator() != clang::OO_None || !md->getIdentifier())
        return StdFnTag{family, StdMember::MutateOther};
      StdMember m = llvm::StringSwitch<StdMember>(md->getName())
                        .Case("size", StdMember::Size)
                        .Case("empty", StdMember::Empty)
                        .Case("capacity", StdMember::Capacity)
                        .Case("max_size", StdMember::MaxSize)
                        .Cases("begin", "cbegin", StdMember::Begin)
                        .Cases("end", "cend", StdMember::End)
                        .Cases("rbegin", "crbegin", "rend", "crend",
                               StdMember::ObserveOther)
                        .Case("clear", StdMember::Clear)
                        .Case("reserve", StdMember::Reserve)
                        .Case("shrink_to_fit", StdMember::ShrinkToFit)
                        .Case("find", StdMember::Find)
                        .Case("count", StdMember::Count)
                        .Case("contains", StdMember::Contains)
                        .Case("lower_bound", StdMember::LowerBound)
                        .Case("upper_bound", StdMember::UpperBound)
                        .Case("equal_range", StdMember::EqualRange)
                        .Case("insert", StdMember::Insert)
                        .Cases("emplace", "emplace_hint", StdMember::Emplace)
                        .Case("try_emplace", StdMember::TryEmplace)
                        .Case("erase", StdMember::Erase)
                        .Case("swap", StdMember::Swap)
                        .Default(StdMember::None);
      if (m == StdMember::Size || m == StdMember::Empty ||
          m == StdMember::Capacity || m == StdMember::ObserveOther)
        return StdFnTag{family,
                        md->isConst() && n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::MaxSize)
        return StdFnTag{family, md->isConst() && n == 0
                                    ? (allowsHeap ? StdMember::MaxSize
                                                  : StdMember::ObserveOther)
                                    : StdMember::MutateOther};
      if (m == StdMember::Begin || m == StdMember::End)
        return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::Clear)
        return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::Reserve)
        return StdFnTag{family, allowsHeap && n == 1 && isSizeParam(param(0))
                                    ? m
                                    : StdMember::MutateOther};
      if (m == StdMember::ShrinkToFit)
        return StdFnTag{family,
                        allowsHeap && n == 0 ? m : StdMember::MutateOther};
      if (m == StdMember::Find || m == StdMember::Count ||
          m == StdMember::Contains || m == StdMember::LowerBound ||
          m == StdMember::UpperBound || m == StdMember::EqualRange)
        // Guard n == 1: sorted_vector_{map,set} also provide a 2-arg
        // `find(key1, key2)` overload returning `std::pair<iterator,
        // iterator>`.
        return StdFnTag{family, n == 1 ? m : StdMember::MutateOther};
      if (m == StdMember::Swap)
        return StdFnTag{family,
                        statelessComp && n == 1 && param(0)->isReferenceType()
                            ? m
                            : StdMember::MutateOther};
      if (m != StdMember::None)
        return StdFnTag{family, m};
      return StdFnTag{family, StdMember::MutateOther};
    }

    // fbstring, fbvector, small_vector.
    bool isString = family == fbstring;
    if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
      unsigned effN = n;
      if (effN > 0 && isStdAllocatorRef(param(effN - 1)))
        --effN;
      if ((ctor->isDefaultConstructor() && n == 0) ||
          (effN == 0 && n == 1 && isStdAllocatorRef(param(0))))
        return StdFnTag{family, StdMember::CtorDefault};
      if (ctor->isCopyConstructor() && n == 1)
        // fbstring copy shares large-tier refcount (writes source memory).
        return StdFnTag{family,
                        isString ? StdMember::CtorOther : StdMember::CtorCopy};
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
          isElementValueOrConstRefParam(param(1), rd))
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
        return StdFnTag{family, isString ? StdMember::AssignOther
                                         : StdMember::CopyAssign};
      if (md->isMoveAssignmentOperator()) {
        // `fbstring` is COW and `fbvector::moveFrom` swaps buffers into `rhs`
        // (so `rhs.capacity()` can observe `this`'s prior reservation).
        if (isString || family == fbvector)
          return StdFnTag{family, StdMember::AssignOther};
        return StdFnTag{family, StdMember::MoveAssign};
      }
      if (isString && n == 1 && isPointerToConstChar(param(0)))
        return StdFnTag{family, StdMember::AssignCStr};
      return StdFnTag{family, StdMember::AssignOther};
    case clang::OO_Subscript:
      // fbstring non-const operator[] calls mutableData() (may unshare/alloc).
      if (isString && !md->isConst())
        return StdFnTag{family, StdMember::MutateOther};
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
      if (isString && md->isConst() && n == 0 &&
          isStdCharStringView(conv->getConversionType()))
        return StdFnTag{family, StdMember::ToView};
      return StdFnTag{family, StdMember::MutateOther};
    }
    if (!md->getIdentifier())
      return StdFnTag{family, StdMember::MutateOther};
    llvm::StringRef name = md->getName();
    if (isString && md->isConst()) {
      if (name == "compare") {
        if (n == 1 && isConstRefTo(param(0), rd))
          return StdFnTag{family, StdMember::CompareStr};
        if (n == 1 && isPointerToConstChar(param(0)))
          return StdFnTag{family, StdMember::CompareCStr};
        if (n >= 2) {
          bool allSafe = true;
          for (unsigned i = 0; i < n; ++i)
            allSafe &= isSizeParam(param(i)) ||
                       isPointerToConstChar(param(i)) ||
                       isConstRefTo(param(i), rd);
          if (allSafe)
            return StdFnTag{family, StdMember::CompareSub};
        }
      } else if (llvm::StringSwitch<bool>(name)
                     .Cases("find", "rfind", "find_first_of", "find_last_of",
                            "find_first_not_of", "find_last_not_of", true)
                     .Default(false)) {
        if ((n == 2 && isSizeParam(param(1)) &&
             (isConstRefTo(param(0), rd) || isPointerToConstChar(param(0)) ||
              isCharParam(param(0)))) ||
            (n == 3 && isPointerToConstChar(param(0)) &&
             isSizeParam(param(1)) && isSizeParam(param(2))))
          return StdFnTag{family, StdMember::ObserveOther};
      }
    }
    if (md->isConst() && n == 0 && isConstReverseIterName(name))
      return StdFnTag{family, StdMember::ObserveOther};
    StdMember m =
        llvm::StringSwitch<StdMember>(name)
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
            .Cases("emplace_back_aux", "makeSize", StdMember::GrowSlowPath)
            .Default(StdMember::None);
    if (m == StdMember::GrowSlowPath) {
      if (family == fbvector && name == "emplace_back_aux")
        return StdFnTag{family, StdMember::GrowSlowPath};
      if (family == smallVector && name == "makeSize" &&
          smallVectorAllowsHeapReserve(rd))
        return StdFnTag{family, StdMember::GrowSlowPath};
      return StdFnTag{family, StdMember::MutateOther};
    }
    if (m == StdMember::Capacity && isString) {
      // `fbstring::capacity()` runs `refCount_.load(memory_order_acquire)`
      // (synchronizing), so it must not receive `observer = true`.
      return StdFnTag{family, StdMember::MutateOther};
    }
    if (m == StdMember::Size || m == StdMember::Empty ||
        m == StdMember::Capacity || m == StdMember::MaxSize)
      return StdFnTag{family,
                      md->isConst() && n == 0 ? m : StdMember::MutateOther};
    if (m == StdMember::At) {
      if (isString && !md->isConst())
        return StdFnTag{family, StdMember::MutateOther};
      return StdFnTag{family, StdMember::At};
    }
    if (m == StdMember::Data || m == StdMember::Begin || m == StdMember::End ||
        m == StdMember::Front || m == StdMember::Back) {
      // fbstring non-const accessors call mutableData() and may unshare/alloc.
      if (isString && !md->isConst())
        return StdFnTag{family, StdMember::MutateOther};
      return StdFnTag{family, n == 0 ? m : StdMember::MutateOther};
    }
    if (name == "reserve") {
      // `fbstring::reserve(0)` unshares COW Large buffers, so deleting a
      // covered reserve is unsound until COW uniqueness is modeled.
      if (isString)
        return StdFnTag{family, StdMember::MutateOther};
      if (family == smallVector && !smallVectorAllowsHeapReserve(rd))
        return StdFnTag{family, StdMember::MutateOther};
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
    return follyTraits(member);
  }

  uint64_t inlineCapacity(StdFamily family,
                          const clang::CXXRecordDecl *rd) const override {
    if (family == fbstring) {
      const clang::CXXRecordDecl *def = rd ? rd->getDefinition() : nullptr;
      if (!def)
        return 0;
      uint64_t bytes =
          def->getASTContext().getASTRecordLayout(def).getSize().getQuantity();
      return bytes > 1 ? bytes - 1 : 0;
    }
    if (family == smallVector) {
      if (const clang::CXXRecordDecl *def =
              rd ? rd->getDefinition() : nullptr) {
        for (const clang::Decl *d : def->decls()) {
          const auto *vd = llvm::dyn_cast<clang::VarDecl>(d);
          if (!vd || !vd->isStaticDataMember() || !vd->getIdentifier() ||
              vd->getName() != "MaxInline")
            continue;
          if (const clang::APValue *val = vd->evaluateValue();
              val && val->isInt()) {
            const llvm::APSInt &v = val->getInt();
            return v.isNonNegative() ? v.getZExtValue() : 0;
          }
        }
      }
      const auto *spec =
          llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
      if (!spec || spec->getTemplateArgs().size() < 2 ||
          spec->getTemplateArgs()[1].getKind() !=
              clang::TemplateArgument::Integral)
        return 0;
      llvm::APSInt n = spec->getTemplateArgs()[1].getAsIntegral();
      uint64_t requested = n.isNonNegative() ? n.getZExtValue() : 0;
      if (requested == 0)
        return 0;
      // Match `small_vector.h`: MaxInline = max(sizeof(Value*)/sizeof(Value),
      // RequestedMaxInline) when RequestedMaxInline > 0.
      clang::QualType elem = typeArg(spec, 0);
      if (!elem.isNull() && !elem->isIncompleteType() &&
          !elem->isDependentType()) {
        clang::ASTContext &ctx = spec->getASTContext();
        uint64_t ptrBytes = ctx.getTypeSizeInChars(ctx.VoidPtrTy).getQuantity();
        uint64_t elemBytes = ctx.getTypeSizeInChars(elem).getQuantity();
        if (elemBytes > 0)
          requested = std::max<uint64_t>(requested, ptrBytes / elemBytes);
      }
      return requested;
    }
    return 0;
  }

  TierRule tierRule(StdFamily family) const override {
    return family == smallVector ? TierRule::SizeThreshold : TierRule::None;
  }

  std::optional<bool> valueWhenInline(StdFamily family,
                                      StdMember member) const override {
    if ((family == smallVector || family == smallVectorSizePolicy) &&
        member == StdMember::RepIsLong)
      return false;
    return std::nullopt;
  }

  bool runsNoProgramCode(const StdCallInfo &info) const override {
    // Check `range` before `mayCallAllocationFunctions`: `folly::Range` is a
    // non-owning pointer pair that never allocates.
    if (info.family == range) {
      switch (info.member) {
      case StdMember::CtorDefault:
      case StdMember::CtorCopy:
      case StdMember::CtorCStr:
      case StdMember::CtorCStrLen:
      case StdMember::Dtor:
      case StdMember::CopyAssign:
      case StdMember::Swap:
      case StdMember::Clear:
      case StdMember::PopBack:
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Data:
      case StdMember::Begin:
      case StdMember::End:
      case StdMember::Index:
      case StdMember::Front:
      case StdMember::Back:
      case StdMember::CompareView:
      case StdMember::EqualViewView:
      case StdMember::LessViewView:
      case StdMember::LessEqViewView:
      case StdMember::GreaterViewView:
      case StdMember::GreaterEqViewView:
      case StdMember::ThreeWayViewView:
      case StdMember::EqualStrCStr:
      case StdMember::LessStrCStr:
      case StdMember::LessEqStrCStr:
      case StdMember::GreaterStrCStr:
      case StdMember::GreaterEqStrCStr:
      case StdMember::ThreeWayStrCStr:
      case StdMember::EqualCStrStr:
      case StdMember::LessCStrStr:
      case StdMember::LessEqCStrStr:
      case StdMember::GreaterCStrStr:
      case StdMember::GreaterEqCStrStr:
      case StdMember::ThreeWayCStrStr:
      case StdMember::ToView:
        return true;
      case StdMember::ObserveOther: {
        // `subpiece()` and `substr()` can throw `std::out_of_range`; all other
        // classified scalar-range observers (`uncheckedSubpiece`, `compare`,
        // `contains`, `startsWith`, `endsWith`, `find*`, `rfind`) operate on
        // raw arithmetic pointers.
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        return md && md->getIdentifier() && md->getName() != "subpiece" &&
               md->getName() != "substr";
      }
      case StdMember::MutateOther: {
        // Non-throwing pointer-pair mutators on arithmetic `folly::Range`
        // (`pop_front`, `uncheckedAdvance`, `uncheckedSubtract`,
        // `removePrefix`, `removeSuffix`, 2-arg `reset(Iter, size_t)`).
        // Throwing `advance` / `subtract` and custom-comparator overloads stay
        // false.
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || md->isConst() || !md->getIdentifier())
          return false;
        const auto *spec =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                md->getParent());
        if (!spec || !isFollyRangeSpec(spec))
          return false;
        clang::QualType elem =
            spec->getTemplateArgs()[0].getAsType()->getPointeeType();
        if (elem.isNull() || !elem.getCanonicalType()->isArithmeticType() ||
            elem.getCanonicalType()->isEnumeralType())
          return false;
        llvm::StringRef name = md->getName();
        unsigned np = md->getNumParams();
        if (name == "pop_front" && np == 0)
          return true;
        if ((name == "uncheckedAdvance" || name == "uncheckedSubtract") &&
            np == 1 && isSizeParam(md->getParamDecl(0)->getType()))
          return true;
        if ((name == "removePrefix" || name == "removeSuffix") && np == 1 &&
            isSafeScalarRangeParam(md->getParamDecl(0)->getType()))
          return true;
        if (name == "reset" && np == 2 &&
            md->getParamDecl(0)->getType()->isPointerType() &&
            isSizeParam(md->getParamDecl(1)->getType()))
          return true;
        return false;
      }
      default:
        return false;
      }
    }
    if (mayCallAllocationFunctions(info.member))
      return false;
    if (info.family == iobuf) {
      switch (info.member) {
      case StdMember::CtorDefault:
      case StdMember::Clear:
      case StdMember::Size:
      case StdMember::Capacity:
      case StdMember::Data:
      case StdMember::ObserveOther:
        return true;
      default:
        return false;
      }
    }
    if (isF14(info.family)) {
      switch (info.member) {
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Begin:
      case StdMember::End:
        return true;
      case StdMember::ObserveOther: {
        // Pure table-header and const reverse-iterator observers never invoke
        // user allocator/hasher/equality hooks; `max_size()` and
        // `max_bucket_count()` can call `AllocTraits::max_size()` and stay
        // false.
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || !md->isConst() || md->getNumParams() != 0 ||
            !md->getIdentifier())
          return false;
        llvm::StringRef nm = md->getName();
        return nm == "bucket_count" || nm == "load_factor" ||
               nm == "max_load_factor" || nm == "getAllocatedMemorySize" ||
               isConstReverseIterName(nm);
      }
      case StdMember::Find:
      case StdMember::Count:
      case StdMember::Contains:
      case StdMember::EqualRange: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        bool isBasic = info.family == f14BasicMap || info.family == f14BasicSet;
        bool isMap = info.family == f14FastMap || info.family == f14ValueMap ||
                     info.family == f14NodeMap || info.family == f14VectorMap ||
                     info.family == f14BasicMap;
        return isStatelessArithF14Lookup(md, isBasic, isMap);
      }
      default:
        return false;
      }
    }
    if (isSortedVector(info.family)) {
      // Default construction (stateless standard comparator + vetted backing
      // container), header/pointer observers, and arithmetic-key lookups with
      // stateless `std::less`/`std::greater` run no user code. `Swap` performs
      // unqualified ADL `swap(Compare&, Compare&)`, and `Clear`/`CtorMove` may
      // invoke element destructors or inline moves.
      switch (info.member) {
      case StdMember::CtorDefault:
      case StdMember::Size:
      case StdMember::Empty:
      case StdMember::Capacity:
      case StdMember::MaxSize:
      case StdMember::Begin:
      case StdMember::End:
        return true;
      case StdMember::ObserveOther: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        return md && md->isConst() && md->getNumParams() == 0 &&
               md->getIdentifier() && isConstReverseIterName(md->getName());
      }
      case StdMember::Find:
      case StdMember::Count:
      case StdMember::Contains:
      case StdMember::LowerBound:
      case StdMember::UpperBound:
      case StdMember::EqualRange: {
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        return isStatelessArithSortedVectorLookup(md, info.family ==
                                                          sortedVectorMap);
      }
      default:
        return false;
      }
    }
    if (info.family == fbstring) {
      // On a shared COW Large fbstring, `clear`, `pop_back`, and `erase` can
      // allocate (`checkedMalloc`), synchronize (`fetch_sub`), free, or throw.
      switch (info.member) {
      case StdMember::CtorDefault:
      case StdMember::CtorMove:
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
      case StdMember::ToView:
      case StdMember::EqualStrStr:
      case StdMember::CompareStr:
      case StdMember::LessStrStr:
      case StdMember::LessEqStrStr:
      case StdMember::GreaterStrStr:
      case StdMember::GreaterEqStrStr:
      case StdMember::ThreeWayStrStr:
        // `*CStr` comparisons call `traitsLength(s)`, which throws
        // `std::logic_error` (calling replaceable `::operator new`) on null,
        // so only `fbstring`-vs-`fbstring` comparisons return `true`.
        return true;
      case StdMember::ObserveOther: {
        // 2-arg `(const char *, size_type)` calls `traitsLength(s)` which can
        // throw `std::logic_error` (calling replaceable `::operator new`) on
        // null; all other classified search overloads (`(fbstring, pos)`,
        // `(char, pos)`, and 3-arg `(const char *, pos, n)`) run no user code.
        const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
            getFunctionDecl(info.callee));
        if (!md || !md->isConst())
          return false;
        unsigned np = md->getNumParams();
        if (np == 0 && md->getIdentifier() &&
            isConstReverseIterName(md->getName()))
          return true;
        if (np == 3)
          return true;
        return np == 2 && !isPointerToConstChar(md->getParamDecl(0)->getType());
      }
      default:
        return false;
      }
    }
    if (info.family != fbvector && info.family != smallVector)
      return false;
    switch (info.member) {
    case StdMember::CtorDefault:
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
    case StdMember::CtorMove:
    case StdMember::Swap:
      // `fbvector` swaps/steals pointers; `small_vector::swap` invokes user ADL
      // `swap(T&, T&)` and `small_vector(small_vector&&)` moves inline
      // elements.
      return info.family == fbvector;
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
    if (info.member == StdMember::Erase)
      return info.family == fbvector &&
             elementMovesAsBytes(elem, md->getASTContext());
    // `Clear` and `PopBack` only destroy elements.
    if (info.member == StdMember::Clear || info.member == StdMember::PopBack)
      return !elem.isDestructedType();
    return false;
  }

  bool readsSourceOnly(const StdCallInfo &info) const override {
    if (info.family == fbstring) {
      switch (info.member) {
      case StdMember::EqualStrStr:
      case StdMember::CompareStr:
      case StdMember::LessStrStr:
      case StdMember::LessEqStrStr:
      case StdMember::GreaterStrStr:
      case StdMember::GreaterEqStrStr:
      case StdMember::ThreeWayStrStr:
        return true;
      default:
        return false;
      }
    }
    if (info.family != fbvector && info.family != smallVector)
      return false;
    if (info.member != StdMember::CtorCopy &&
        info.member != StdMember::CopyAssign)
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
    if (info.family == smallVector && !smallVectorAllowsHeapReserve(spec))
      return false;
    return copyReadsSourceOnly(spec->getTemplateArgs()[0].getAsType(),
                               md->getASTContext());
  }

  std::optional<ElementCost>
  elementCost(clang::QualType elem, bool isMove,
              llvm::function_ref<ElementCost(clang::QualType)> nestedCopy)
      const override {
    const auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
            elem->getAsCXXRecordDecl());
    if (!spec)
      return std::nullopt;
    if (isFollyRangeSpec(spec))
      return (!spec->hasDefinition() || spec->isTriviallyCopyable())
                 ? ElementCost::NoUserCode
                 : ElementCost::UserCode;
    if (isFollyFBStringSpec(spec))
      return isMove ? ElementCost::NoUserCode : ElementCost::Allocates;
    if (isFollyFBVectorSpec(spec)) {
      if (isMove)
        return ElementCost::NoUserCode;
      clang::QualType t = typeArg(spec, 0);
      return nestedCopy(t) == ElementCost::UserCode ? ElementCost::UserCode
                                                    : ElementCost::Allocates;
    }
    if (isFollySmallVectorSpec(spec)) {
      clang::QualType t = typeArg(spec, 0);
      if (t.isNull())
        return ElementCost::UserCode;
      if (isMove)
        return elementMovesAsBytes(t, spec->getASTContext())
                   ? ElementCost::NoUserCode
                   : ElementCost::UserCode;
      return nestedCopy(t) == ElementCost::UserCode ? ElementCost::UserCode
                                                    : ElementCost::Allocates;
    }
    return std::nullopt;
  }
};

} // namespace

std::unique_ptr<LibraryModel> createFollyModel() {
  return std::make_unique<FollyModel>();
}

} // namespace cir::stdlib
