//===- LibcxxModel.cpp - The std-library layer's model of libc++ ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// What the raised std-library layer knows of libc++ (StdLibraryModel.h):
// which records and functions are libc++'s, what each member does, and how
// many characters basic_string's inline buffer holds.
//
// The model recognizes a record by its template's name in namespace std,
// through any inline namespace, with the template arguments the passes
// understand: basic_string<char> with std::char_traits and std::allocator,
// vector<T> with std::allocator and T not bool, and so on. Some records of
// other standard libraries have the same names and arguments (libstdc++'s
// std::vector, for one). A model of such a library that claims them too
// leaves them to neither model, as the registry gives a record to one model
// only.
//
//===----------------------------------------------------------------------===//

#include "StdHelpers.h"
#include "StdLibraryModel.h"

#include "mlir/IR/SymbolTable.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/Type.h"
#include "llvm/ADT/StringSwitch.h"

namespace cir::stdlib {

//===----------------------------------------------------------------------===//
// Members
//===----------------------------------------------------------------------===//

// clang-format off
// observer, mutatesHeader, constructs, destroys
static constexpr StdMemberTraits memberTraits[] = {
    {false, false, false, false}, // none
    {false, true,  true,  false}, // ctor_default
    {false, true,  true,  false}, // ctor_copy
    {false, true,  true,  false}, // ctor_move
    {false, true,  true,  false}, // ctor_cstr
    {false, true,  true,  false}, // ctor_cstr_len
    {false, true,  true,  false}, // ctor_fill
    {false, true,  true,  false}, // ctor_count
    {false, true,  true,  false}, // ctor_other
    {false, true,  false, true}, // dtor
    {false, true,  false, false}, // copy_assign
    {false, true,  false, false}, // move_assign
    {false, true,  false, false}, // assign_cstr
    {false, true,  false, false}, // assign_other
    {true,  false, false, false}, // size
    {true,  false, false, false}, // empty
    {true,  false, false, false}, // capacity
    {true,  false, false, false}, // data
    {true,  false, false, false}, // begin
    {true,  false, false, false}, // end
    {true,  false, false, false}, // index
    {false, false, false, false}, // at (throws out_of_range)
    {true,  false, false, false}, // front
    {true,  false, false, false}, // back
    {true,  false, false, false}, // max_size
    {false, true,  false, false}, // clear
    {false, true,  false, false}, // reserve
    {false, true,  false, false}, // resize
    {false, true,  false, false}, // shrink_to_fit
    {false, true,  false, false}, // push_back
    {false, true,  false, false}, // emplace_back
    {false, true,  false, false}, // pop_back
    {false, true,  false, false}, // append_cstr
    {false, true,  false, false}, // append_str
    {false, true,  false, false}, // append_char
    {false, true,  false, false}, // append_other
    {false, true,  false, false}, // insert
    {false, true,  false, false}, // erase
    {false, true,  false, false}, // swap
    {false, true,  false, false}, // mutate_other
    {true,  false, false, false}, // equal_str_str
    {true,  false, false, false}, // equal_str_cstr
    {true,  false, false, false}, // equal_cstr_str
    {false, false, false, false}, // observe_other
    {true,  false, false, false}, // rep_is_long
    {true,  false, false, false}, // rep_is_local
    {false, true,  false, false}, // grow_slow_path
    {false, false, false, false}, // find
    {false, false, false, false}, // count
    {false, false, false, false}, // contains
    {false, true,  false, false}, // try_emplace
    {false, true,  false, false}, // emplace
    {false, true,  false, false}, // erase_key
    {false, true,  false, false}, // erase_iter
    {false, false, false, false}, // lower_bound
    {false, false, false, false}, // upper_bound
    {false, false, false, false}, // equal_range
    {false, true,  false, false}, // extract
    {false, true,  false, false}, // merge
    {false, true,  false, false}, // rehash
    {false, false, false, false}, // iter_eq
    {false, false, false, false}, // iter_inc
    {false, false, false, false}, // iter_deref
    {false, false, false, false}, // iter_ne
    {false, false, false, false}, // iter_dec
    {false, false, false, false}, // iter_arrow
    {false, false, false, false}, // iter_advance
    {false, false, false, false}, // iter_retreat
    {false, false, false, false}, // iter_index
    {false, false, false, false}, // iter_offset
    {false, false, false, false}, // iter_diff
    {false, false, false, false}, // iter_cmp
    {false, false, false, false}, // iter_base
    {false, false, false, false}, // identity
    {false, true,  true,  false}, // ctor_init_list
    {false, false, false, false}, // to_view
    {false, false, false, false}, // compare_str
    {false, false, false, false}, // compare_cstr
    {false, false, false, false}, // compare_view
    {false, false, false, false}, // compare_sub
    {false, false, false, false}, // less_str_str
    {false, false, false, false}, // less_str_cstr
    {false, false, false, false}, // less_cstr_str
    {false, false, false, false}, // less_eq_str_str
    {false, false, false, false}, // less_eq_str_cstr
    {false, false, false, false}, // less_eq_cstr_str
    {false, false, false, false}, // greater_str_str
    {false, false, false, false}, // greater_str_cstr
    {false, false, false, false}, // greater_cstr_str
    {false, false, false, false}, // greater_eq_str_str
    {false, false, false, false}, // greater_eq_str_cstr
    {false, false, false, false}, // greater_eq_cstr_str
    {false, false, false, false}, // three_way_str_str
    {false, false, false, false}, // three_way_str_cstr
    {false, false, false, false}, // three_way_cstr_str
    {false, false, false, false}, // equal_view_view
    {false, false, false, false}, // less_view_view
    {false, false, false, false}, // less_eq_view_view
    {false, false, false, false}, // greater_view_view
    {false, false, false, false}, // greater_eq_view_view
    {false, false, false, false}, // three_way_view_view
    {false, false, false, false}, // traits_compare
    {false, false, false, false}, // traits_memcmp
};
// clang-format on
static_assert(std::size(memberTraits) == unsigned(StdMember::Last) + 1,
              "every StdMember needs a row");

static MemberClassifier associativeClassifier = nullptr;
void registerAssociativeMembers(MemberClassifier classifier) {
  associativeClassifier = classifier;
}

//===----------------------------------------------------------------------===//
// AST classification
//===----------------------------------------------------------------------===//

/// Is `dc` libc++'s ABI namespace in std, such as __1, __ndk1 or __ndk2?
/// libc++ declares its classes and functions there. libstdc++ declares
/// them in plain std, and its strings in std::__cxx11, with other layouts
/// and other code, so none of this model's claims hold for them.
static bool isLibcxxNamespace(const clang::DeclContext *dc) {
  const auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(dc);
  if (!ns || !ns->isInline() || !ns->getIdentifier() ||
      !ns->getParent()->isStdNamespace())
    return false;
  return cir::isLibcxxInlineNamespaceName(ns->getName());
}

static bool isStdNamed(const clang::NamedDecl *d, llvm::StringRef name) {
  if (!d || !d->getIdentifier() || d->getName() != name)
    return false;
  return isLibcxxNamespace(d->getDeclContext());
}

static bool
isPrimaryStdAllocator(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec || spec->isExplicitSpecialization() ||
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

static bool isStdAllocatorOf(clang::QualType alloc, clang::QualType elt) {
  const auto *rd = alloc->getAsCXXRecordDecl();
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !isStdNamed(spec, "allocator") || !isPrimaryStdAllocator(spec))
    return false;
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

/// The family of a record declaration, restricted to the instantiations whose
/// representation the passes understand: basic_string<char> with
/// std::allocator, vector<T> with std::allocator and T != bool. With `stage`,
/// also basic_string_view<char> and char_traits<char>, which only the fat
/// object's stamps classify.
static bool
isStandardArrayOrSpanSpec(const clang::ClassTemplateSpecializationDecl *spec,
                          bool isSpan) {
  if (!spec || spec->isExplicitSpecialization())
    return false;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Integral)
    return false;
  if (spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return true;
  auto *partial =
      spec->getSpecializedTemplateOrPartial()
          .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>();
  if (!partial)
    return false;
  const auto &pArgs = partial->getTemplateArgs();
  if (pArgs.size() != 2 ||
      pArgs[0].getKind() != clang::TemplateArgument::Type ||
      pArgs[1].getKind() != clang::TemplateArgument::Integral)
    return false;
  // Accept only the standard library's `array<T, 0>` and
  // `span<T, dynamic_extent>` partial specializations (bare template type
  // parameter as arg 0, never a user pattern like `array<UserBox<T>, 4>`).
  if (!llvm::isa<clang::TemplateTypeParmType>(
          pArgs[0].getAsType().getCanonicalType()))
    return false;
  llvm::APSInt ext = pArgs[1].getAsIntegral();
  return isSpan ? ext.isAllOnes() : ext.isZero();
}

static StdFamily classifyRecordDecl(const clang::RecordDecl *rd,
                                    bool stage = false) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !isLibcxxNamespace(spec->getDeclContext()) ||
      !spec->getIdentifier())
    return StdFamily::None;
  const auto &args = spec->getTemplateArgs();
  llvm::StringRef name = spec->getName();
  auto typeArg = [&](unsigned i) -> clang::QualType {
    if (i >= args.size() || args[i].getKind() != clang::TemplateArgument::Type)
      return {};
    return args[i].getAsType();
  };
  auto isChar = [](clang::QualType c) {
    return !c.isNull() && (c.getCanonicalType()->isSpecificBuiltinType(
                               clang::BuiltinType::Char_S) ||
                           c.getCanonicalType()->isSpecificBuiltinType(
                               clang::BuiltinType::Char_U));
  };
  // `std::char_traits<char>` is a standard explicit specialization.
  if (stage && name == "char_traits")
    return isChar(typeArg(0)) ? StdFamily::CharTraits : StdFamily::None;
  if (spec->isExplicitSpecialization())
    return StdFamily::None;
  if (name == "array")
    return isStandardArrayOrSpanSpec(spec, /*isSpan=*/false) ? StdFamily::Array
                                                             : StdFamily::None;
  if (name == "span")
    return isStandardArrayOrSpanSpec(spec, /*isSpan=*/true) ? StdFamily::Span
                                                            : StdFamily::None;
  if (!spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return StdFamily::None;
  if (name == "basic_string") {
    clang::QualType c = typeArg(0), traits = typeArg(1), alloc = typeArg(2);
    if (c.isNull() || traits.isNull() || alloc.isNull() || !isChar(c))
      return StdFamily::None;
    if (!isStdCharTraitsOf(traits, c) || !isStdAllocatorOf(alloc, c))
      return StdFamily::None;
    return StdFamily::BasicString;
  }
  if (name == "vector") {
    clang::QualType t = typeArg(0), alloc = typeArg(1);
    if (t.isNull() || alloc.isNull() || t->isBooleanType())
      return StdFamily::None;
    if (!isStdAllocatorOf(alloc, t))
      return StdFamily::None;
    return StdFamily::Vector;
  }
  if (name == "__wrap_iter")
    return StdFamily::SeqIter;
  if (name == "basic_string_view") {
    clang::QualType c = typeArg(0), traits = typeArg(1);
    if (!isChar(c) || traits.isNull() || !isStdCharTraitsOf(traits, c))
      return StdFamily::None;
    return StdFamily::StringView;
  }
  return llvm::StringSwitch<StdFamily>(name)
      .Case("map", StdFamily::Map)
      .Case("multimap", StdFamily::MultiMap)
      .Case("set", StdFamily::Set)
      .Case("multiset", StdFamily::MultiSet)
      .Case("unordered_map", StdFamily::UnorderedMap)
      .Case("unordered_multimap", StdFamily::UnorderedMultiMap)
      .Case("unordered_set", StdFamily::UnorderedSet)
      .Case("unordered_multiset", StdFamily::UnorderedMultiSet)
      .Default(StdFamily::None);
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

static bool isConstRefTo(clang::QualType t, const clang::CXXRecordDecl *rd) {
  const auto *r = t->getAs<clang::LValueReferenceType>();
  if (!r)
    return false;
  clang::QualType pointee = r->getPointeeType();
  return pointee.isConstQualified() && pointee->getAsCXXRecordDecl() &&
         pointee->getAsCXXRecordDecl()->getCanonicalDecl() ==
             rd->getCanonicalDecl();
}

/// True when `t` is `const T &` for the element type T of the container
/// specialization `rd`. vector(size_type, const allocator_type &) has the
/// same shape as the fill constructor and must not match.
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

/// `std::initializer_list<...>`, by value or by reference.
static bool isInitList(clang::QualType t) {
  if (const auto *r = t->getAs<clang::ReferenceType>())
    t = r->getPointeeType();
  // libc++ declares initializer_list in plain std: the compiler knows it.
  const clang::CXXRecordDecl *rd = t->getAsCXXRecordDecl();
  return rd && rd->getIdentifier() && rd->getName() == "initializer_list" &&
         rd->getDeclContext()->isStdNamespace();
}

/// `basic_string_view<char>`, by value or by const reference.
static bool isStringView(clang::QualType t) {
  if (const auto *r = t->getAs<clang::LValueReferenceType>()) {
    if (!r->getPointeeType().isConstQualified())
      return false;
    t = r->getPointeeType();
  }
  return classifyRecordDecl(t->getAsCXXRecordDecl(), /*stage=*/true) ==
         StdFamily::StringView;
}

/// The compare overloads of basic_string and basic_string_view (stage only).
static StdMember classifyCompare(const clang::CXXMethodDecl *md) {
  if (md->getNumParams() != 1)
    return StdMember::CompareSub;
  clang::QualType t = md->getParamDecl(0)->getType();
  if (isConstRefTo(t, md->getParent()) &&
      classifyRecordDecl(md->getParent()) == StdFamily::BasicString)
    return StdMember::CompareStr;
  if (isPointerToConstChar(t))
    return StdMember::CompareCStr;
  if (isStringView(t))
    return StdMember::CompareView;
  return StdMember::ObserveOther;
}

/// basic_string_view<char>'s members (stage only).
static StdMember classifyStringViewMember(const clang::CXXMethodDecl *md) {
  unsigned n = md->getNumParams();
  auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };
  if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
    if (ctor->isDefaultConstructor() && n == 0)
      return StdMember::CtorDefault;
    if (ctor->isCopyConstructor() && n == 1)
      return StdMember::CtorCopy;
    if (n == 1 && isPointerToConstChar(param(0)))
      return StdMember::CtorCStr;
    if (n == 2 && isPointerToConstChar(param(0)) && isSizeParam(param(1)))
      return StdMember::CtorCStrLen;
    return StdMember::CtorOther;
  }
  if (llvm::isa<clang::CXXDestructorDecl>(md))
    return StdMember::Dtor;
  if (md->getOverloadedOperator() == clang::OO_Equal &&
      md->isCopyAssignmentOperator())
    return StdMember::CopyAssign;
  if (md->getOverloadedOperator() == clang::OO_Subscript)
    return StdMember::Index;
  if (md->getOverloadedOperator() != clang::OO_None || !md->getIdentifier())
    return md->isConst() ? StdMember::ObserveOther : StdMember::MutateOther;
  llvm::StringRef name = md->getName();
  if (!md->isConst() && name == "swap" && n == 1) {
    if (const auto *r = param(0)->getAs<clang::LValueReferenceType>();
        r && !r->getPointeeType().isConstQualified() &&
        r->getPointeeType()->getAsCXXRecordDecl() &&
        r->getPointeeType()->getAsCXXRecordDecl()->getCanonicalDecl() ==
            md->getParent()->getCanonicalDecl())
      return StdMember::Swap;
  }
  if (name == "compare")
    return classifyCompare(md);
  if (md->isConst() && n == 1 && name == "at" && isSizeParam(param(0)))
    return StdMember::At;
  if (md->isConst() && n == 0) {
    if (name == "size" || name == "length")
      return StdMember::Size;
    if (name == "empty")
      return StdMember::Empty;
    if (name == "data")
      return StdMember::Data;
    if (name == "begin" || name == "cbegin")
      return StdMember::Begin;
    if (name == "end" || name == "cend")
      return StdMember::End;
    if (name == "front")
      return StdMember::Front;
    if (name == "back")
      return StdMember::Back;
    if (name == "max_size")
      return StdMember::MaxSize;
  }
  return md->isConst() ? StdMember::ObserveOther : StdMember::MutateOther;
}

static bool isConstReverseIterName(llvm::StringRef name) {
  return name == "rbegin" || name == "crbegin" || name == "rend" ||
         name == "crend";
}

static bool
hasStdAllocatorArg(const clang::ClassTemplateSpecializationDecl *spec,
                   unsigned allocIdx) {
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      allocIdx >= spec->getTemplateArgs().size() ||
      spec->getTemplateArgs()[allocIdx].getKind() !=
          clang::TemplateArgument::Type)
    return false;
  clang::QualType allocTy = spec->getTemplateArgs()[allocIdx].getAsType();
  const auto *allocSpec =
      allocTy.isNull()
          ? nullptr
          : llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                allocTy->getAsCXXRecordDecl());
  return allocSpec && allocSpec->getIdentifier() &&
         allocSpec->getName() == "allocator" && allocSpec->isInStdNamespace() &&
         !allocSpec->isExplicitSpecialization() &&
         allocSpec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>();
}

/// The members of map, set and their unordered and multi forms (when no
/// external associative classifier is registered).
static StdMember classifyAssociativeMember(const clang::CXXMethodDecl *md,
                                           StdFamily family, bool stage) {
  const auto *spec =
      llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(md->getParent());
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return StdMember::None;
  unsigned n = md->getNumParams();
  auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };
  if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
    if (ctor->isDefaultConstructor() && n == 0)
      return StdMember::CtorDefault;
    if (ctor->isCopyConstructor() && n == 1)
      return StdMember::CtorCopy;
    if (ctor->isMoveConstructor() && n == 1)
      return StdMember::CtorMove;
    if (stage && n >= 1 && isInitList(param(0)))
      return StdMember::CtorInitList;
    return StdMember::CtorOther;
  }
  if (llvm::isa<clang::CXXDestructorDecl>(md))
    return StdMember::Dtor;
  if (md->getOverloadedOperator() == clang::OO_None && md->getIdentifier()) {
    bool isUnordered = family == StdFamily::UnorderedMap ||
                       family == StdFamily::UnorderedMultiMap ||
                       family == StdFamily::UnorderedSet ||
                       family == StdFamily::UnorderedMultiSet;
    llvm::StringRef name = md->getName();
    if (md->isConst() && n == 0) {
      if (isUnordered && (name == "bucket_count" || name == "load_factor" ||
                          name == "max_load_factor"))
        return StdMember::ObserveOther;
      if (!isUnordered && isConstReverseIterName(name)) {
        bool isMap = family == StdFamily::Map || family == StdFamily::MultiMap;
        if (hasStdAllocatorArg(spec, isMap ? 3u : 2u))
          return StdMember::ObserveOther;
      }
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
      return md->isConst() && n == 0 ? m : StdMember::MutateOther;
    if (m == StdMember::Begin || m == StdMember::End)
      return n == 0 ? m : StdMember::MutateOther;
    if (m == StdMember::Reserve || m == StdMember::Rehash)
      return isUnordered && n == 1 && isSizeParam(param(0))
                 ? m
                 : StdMember::MutateOther;
    if (m == StdMember::Swap)
      return n == 1 && param(0)->isReferenceType() ? m : StdMember::MutateOther;
    if (m != StdMember::None)
      return m;
  }
  return StdMember::MutateOther;
}

static StdMember classifySeqIterMember(const clang::CXXMethodDecl *md) {
  if (llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(md))
    return StdMember::None;
  unsigned n = md->getNumParams();
  switch (md->getOverloadedOperator()) {
  case clang::OO_PlusPlus:
    return StdMember::IterInc;
  case clang::OO_MinusMinus:
    return StdMember::IterDec;
  case clang::OO_PlusEqual:
    return StdMember::IterAdvance;
  case clang::OO_MinusEqual:
    return StdMember::IterRetreat;
  case clang::OO_Star:
    return n == 0 ? StdMember::IterDeref : StdMember::None;
  case clang::OO_Arrow:
    return StdMember::IterArrow;
  case clang::OO_Subscript:
    return StdMember::IterIndex;
  case clang::OO_Plus:
  case clang::OO_Minus:
    return n == 1 ? StdMember::IterOffset : StdMember::None;
  case clang::OO_None:
    if (md->getIdentifier() && md->getName() == "base")
      return StdMember::IterBase;
    return StdMember::None;
  default:
    return StdMember::None;
  }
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

/// std::array and std::span: observers and element access. Their iterators
/// are raw pointers (array) or __wrap_iter (span); begin()/end() feed the
/// iterator origin trace either way.
static StdMember classifyArrayOrSpanMember(const clang::CXXMethodDecl *md,
                                           bool isSpan) {
  unsigned n = md->getNumParams();
  auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };
  if (isSpan) {
    if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
      if (ctor->isDefaultConstructor() && n == 0)
        return StdMember::CtorDefault;
      if (ctor->isCopyConstructor() && n == 1)
        return StdMember::CtorCopy;
      if (n == 2 && param(0)->isPointerType() && isSizeParam(param(1)))
        return StdMember::CtorCStrLen;
      return StdMember::CtorOther;
    }
    if (llvm::isa<clang::CXXDestructorDecl>(md))
      return StdMember::Dtor;
    if (md->getOverloadedOperator() == clang::OO_Equal) {
      if (md->isCopyAssignmentOperator())
        return StdMember::CopyAssign;
      return StdMember::AssignOther;
    }
  } else if (llvm::isa<clang::CXXConstructorDecl, clang::CXXDestructorDecl>(
                 md)) {
    return StdMember::None;
  }
  if (md->getOverloadedOperator() == clang::OO_Subscript)
    return n == 1 && isSizeParam(param(0)) ? StdMember::Index
                                           : StdMember::MutateOther;
  if (md->getOverloadedOperator() != clang::OO_None || !md->getIdentifier())
    return StdMember::MutateOther;
  llvm::StringRef name = md->getName();
  if (md->isConst() && n == 0 && isConstReverseIterName(name))
    return StdMember::ObserveOther;
  if (isSpan && isSpanObserverOrSubspan(md))
    return StdMember::ObserveOther;
  StdMember m = llvm::StringSwitch<StdMember>(name)
                    .Case("size", StdMember::Size)
                    .Case("empty", StdMember::Empty)
                    .Case("data", StdMember::Data)
                    .Cases("begin", "cbegin", StdMember::Begin)
                    .Cases("end", "cend", StdMember::End)
                    .Case("at", StdMember::At)
                    .Case("front", StdMember::Front)
                    .Case("back", StdMember::Back)
                    .Case("max_size", StdMember::MaxSize)
                    .Default(StdMember::None);
  if (m == StdMember::Size || m == StdMember::Empty || m == StdMember::MaxSize)
    return md->isConst() && n == 0 ? m : StdMember::MutateOther;
  if (m == StdMember::Data || m == StdMember::Begin || m == StdMember::End ||
      m == StdMember::Front || m == StdMember::Back)
    return n == 0 ? m : StdMember::MutateOther;
  if (m == StdMember::At)
    return n == 1 && isSizeParam(param(0)) ? StdMember::At
                                           : StdMember::MutateOther;
  return StdMember::MutateOther;
}

/// Pre-P0966 libc++ `basic_string::reserve(size_type)` (e.g. NDK r17c/r18b
/// `reserve(size_type = 0)` and NDK r23c/r25c `reserve() { reserve(0); }`
/// without `__fits_in_sso`) can shrink a heap string back to inline storage,
/// violating `ContainerDataFlow`'s monotonic capacity lower bound. Accept
/// `Reserve` / `GrowSlowPath` only when `reserve(size_type)` has no default
/// argument and any 0-argument `reserve()` overload coexists with P0966's
/// `__fits_in_sso` helper.
static bool hasNonShrinkingBasicStringReserve(const clang::CXXRecordDecl *rd) {
  const clang::CXXRecordDecl *def = rd ? rd->getDefinition() : nullptr;
  if (!def)
    return false;
  bool hasZeroArgReserve = false;
  bool hasFitsInSSO = false;
  for (const clang::CXXMethodDecl *m : def->methods()) {
    if (!m->getIdentifier())
      continue;
    llvm::StringRef mname = m->getName();
    if (mname == "reserve") {
      if (m->getNumParams() == 0)
        hasZeroArgReserve = true;
      else if (m->getNumParams() == 1 && m->getParamDecl(0)->hasDefaultArg())
        return false;
    } else if (mname == "__fits_in_sso") {
      hasFitsInSSO = true;
    }
  }
  return !hasZeroArgReserve || hasFitsInSSO;
}

static StdMember classifyStringOrVectorMember(StdFamily family,
                                              const clang::CXXMethodDecl *md,
                                              bool stage) {
  const clang::CXXRecordDecl *rd = md->getParent();
  unsigned n = md->getNumParams();
  auto param = [&](unsigned i) { return md->getParamDecl(i)->getType(); };
  bool isString = family == StdFamily::BasicString;

  if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md)) {
    if (ctor->isDefaultConstructor() && n == 0)
      return StdMember::CtorDefault;
    if (ctor->isCopyConstructor() && n == 1)
      return StdMember::CtorCopy;
    if (ctor->isMoveConstructor() && n == 1)
      return StdMember::CtorMove;
    if (isString && n == 1 && isPointerToConstChar(param(0)))
      return StdMember::CtorCStr;
    if (isString && n == 2 && isPointerToConstChar(param(0)) &&
        isSizeParam(param(1)))
      return StdMember::CtorCStrLen;
    if (isString && n == 2 && isSizeParam(param(0)) && isCharParam(param(1)))
      return StdMember::CtorFill;
    if (!isString && n == 1 && isSizeParam(param(0)))
      return StdMember::CtorCount;
    if (!isString && n == 2 && isSizeParam(param(0)) &&
        isConstRefToElement(param(1), rd))
      return StdMember::CtorFill;
    if (n == 1 && param(0)->isReferenceType() && refRecord(param(0)) &&
        isStdNamed(refRecord(param(0)), "allocator"))
      return StdMember::CtorDefault;
    if (stage && n >= 1 && isInitList(param(0)))
      return StdMember::CtorInitList;
    return StdMember::CtorOther;
  }
  if (llvm::isa<clang::CXXDestructorDecl>(md))
    return StdMember::Dtor;

  switch (md->getOverloadedOperator()) {
  case clang::OO_Equal:
    if (md->isCopyAssignmentOperator())
      return StdMember::CopyAssign;
    if (md->isMoveAssignmentOperator())
      return StdMember::MoveAssign;
    if (isString && n == 1 && isPointerToConstChar(param(0)))
      return StdMember::AssignCStr;
    return StdMember::AssignOther;
  case clang::OO_Subscript:
    return StdMember::Index;
  case clang::OO_PlusEqual:
    if (!isString)
      return StdMember::MutateOther;
    if (n == 1 && isCharParam(param(0)))
      return StdMember::AppendChar;
    if (n == 1 && isPointerToConstChar(param(0)))
      return StdMember::AppendCStr;
    if (n == 1 && isConstRefTo(param(0), rd))
      return StdMember::AppendStr;
    return StdMember::AppendOther;
  case clang::OO_None:
    break;
  default:
    return md->isConst() ? StdMember::ObserveOther : StdMember::MutateOther;
  }

  if (const auto *conv = llvm::dyn_cast<clang::CXXConversionDecl>(md))
    if (isString && isStringView(conv->getConversionType()))
      return StdMember::ToView;
  if (!md->getIdentifier())
    return md->isConst() ? StdMember::ObserveOther : StdMember::MutateOther;
  llvm::StringRef name = md->getName();
  if (isString && name == "compare" && md->isConst())
    return classifyCompare(md);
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
                    .Case("__is_long", StdMember::RepIsLong)
                    .Cases("__push_back_slow_path", "__emplace_back_slow_path",
                           StdMember::GrowSlowPath)
                    .Default(StdMember::None);
  if (m == StdMember::Size || m == StdMember::Empty ||
      m == StdMember::Capacity || m == StdMember::MaxSize ||
      m == StdMember::RepIsLong) {
    if (!md->isConst() || n != 0)
      return StdMember::ObserveOther;
    return m;
  }
  if (m == StdMember::GrowSlowPath)
    return !isString && !md->isConst() ? StdMember::GrowSlowPath
                                       : StdMember::MutateOther;
  if (isString && !md->isConst() &&
      (name == "__grow_by_without_replace" || name == "__grow_by"))
    return hasNonShrinkingBasicStringReserve(rd) ? StdMember::GrowSlowPath
                                                 : StdMember::MutateOther;
  if (m == StdMember::Data || m == StdMember::Begin || m == StdMember::End ||
      m == StdMember::Front || m == StdMember::Back) {
    // The non-const overloads hand out mutable access but do not change the
    // header themselves.
    return n == 0 ? m : StdMember::ObserveOther;
  }
  if (name == "reserve") {
    if (isString && !hasNonShrinkingBasicStringReserve(rd))
      return StdMember::MutateOther;
    return n == 1 && isSizeParam(param(0)) ? StdMember::Reserve
                                           : StdMember::MutateOther;
  }
  if (name == "append" && isString) {
    if (n == 1 && isPointerToConstChar(param(0)))
      return StdMember::AppendCStr;
    if (n == 1 && isConstRefTo(param(0), rd))
      return StdMember::AppendStr;
    return StdMember::AppendOther;
  }
  if (name == "assign") {
    if (isString && n == 1 && isPointerToConstChar(param(0)))
      return StdMember::AssignCStr;
    // assign(basic_string&&) takes over the other string's buffer.
    if (n == 1 && param(0)->isRValueReferenceType() && refRecord(param(0)) &&
        refRecord(param(0))->getCanonicalDecl() == rd->getCanonicalDecl())
      return StdMember::MoveAssign;
    return StdMember::AssignOther;
  }
  if (m == StdMember::PushBack && isString &&
      !(n == 1 && isCharParam(param(0))))
    return StdMember::MutateOther;
  if (m == StdMember::Swap && !(n == 1 && param(0)->isReferenceType()))
    return StdMember::MutateOther;
  if (m != StdMember::None)
    return m;
  return md->isConst() ? StdMember::ObserveOther : StdMember::MutateOther;
}

/// Non-member operators on libc++'s __wrap_iter.
static std::optional<StdFnTag>
classifySeqIterNonMember(const clang::FunctionDecl *fd) {
  if (!isLibcxxNamespace(fd->getDeclContext()) || fd->getNumParams() != 2)
    return std::nullopt;
  auto isIter = [](clang::QualType t) {
    if (const auto *r = t->getAs<clang::ReferenceType>())
      t = r->getPointeeType();
    return classifyRecordDecl(t->getAsCXXRecordDecl()) == StdFamily::SeqIter;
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
  return StdFnTag{StdFamily::SeqIter, m};
}

/// Non-member operator== on basic_string. With `stage`, also <, <=, >, >= and
/// <=> on basic_string and C strings, and the comparisons of two
/// basic_string_views.
static std::optional<StdFnTag>
classifyStringNonMember(const clang::FunctionDecl *fd, bool stage) {
  if (fd->getNumParams() != 2 || !isLibcxxNamespace(fd->getDeclContext()))
    return std::nullopt;
  // The row of each operator: ==, <, <=, >, >=, <=>.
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
  auto isStr = [](clang::QualType t) {
    const auto *rd = refRecord(t);
    return rd && classifyRecordDecl(rd) == StdFamily::BasicString &&
           t->getPointeeType().isConstQualified();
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
    return StdFnTag{StdFamily::BasicString, strStr[op]};
  if (isStr(a) && isPointerToConstChar(b))
    return StdFnTag{StdFamily::BasicString, strCStr[op]};
  if (isPointerToConstChar(a) && isStr(b))
    return StdFnTag{StdFamily::BasicString, cstrStr[op]};
  if (isStringView(a) && isStringView(b))
    return StdFnTag{StdFamily::StringView, viewView[op]};
  return std::nullopt;
}

/// The semantic identity of a declaration. With `stage`, the finer
/// classification of the fat object's stamps (stampStdTagsForStage); without
/// it, the layer's own, which its passes and audits rely on.
static std::optional<StdFnTag> classifyLibcxxDecl(const clang::FunctionDecl *fd,
                                                  bool stage) {
  if (!fd)
    return std::nullopt;
  if (const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd)) {
    StdFamily family = classifyRecordDecl(md->getParent(), stage);
    if (md->isStatic()) {
      if (family == StdFamily::CharTraits && md->getIdentifier() &&
          md->getName() == "compare")
        return StdFnTag{family, StdMember::TraitsCompare};
      return std::nullopt;
    }
    if (family == StdFamily::None || family == StdFamily::CharTraits)
      return std::nullopt;
    StdMember member = StdMember::None;
    if (family == StdFamily::BasicString || family == StdFamily::Vector)
      member = classifyStringOrVectorMember(family, md, stage);
    else if (family == StdFamily::SeqIter)
      member = classifySeqIterMember(md);
    else if (family == StdFamily::Array || family == StdFamily::Span)
      member = classifyArrayOrSpanMember(md, family == StdFamily::Span);
    else if (family == StdFamily::StringView)
      member = classifyStringViewMember(md);
    else if (associativeClassifier)
      member = associativeClassifier(family, fd);
    else
      member = classifyAssociativeMember(md, family, stage);
    if (member == StdMember::None)
      return std::nullopt;
    return StdFnTag{family, member};
  }
  if (auto tag = classifyStringNonMember(fd, stage))
    return tag;
  // libc++'s __constexpr_memcmp, which char_traits<char>::compare calls.
  if (stage && isLibcxxNamespace(fd->getDeclContext()) && fd->getIdentifier() &&
      fd->getName() == "__constexpr_memcmp" && fd->getNumParams() >= 2 &&
      isPointerToConstChar(fd->getParamDecl(0)->getType()) &&
      isPointerToConstChar(fd->getParamDecl(1)->getType()))
    return StdFnTag{StdFamily::CharTraits, StdMember::TraitsMemcmp};
  if (auto tag = classifySeqIterNonMember(fd))
    return tag;
  if (isLibcxxNamespace(fd->getDeclContext()) && fd->getIdentifier() &&
      fd->getNumParams() == 1) {
    llvm::StringRef name = fd->getName();
    clang::QualType ret = fd->getReturnType();
    bool refOrPtr = ret->isReferenceType() || ret->isPointerType();
    if (refOrPtr && (name == "move" || name == "forward" ||
                     name == "addressof" || name == "as_const"))
      return StdFnTag{StdFamily::None, StdMember::Identity};
  }
  if (associativeClassifier) {
    StdMember member = associativeClassifier(StdFamily::None, fd);
    if (member != StdMember::None)
      return StdFnTag{StdFamily::None, member};
  }
  return std::nullopt;
}

//===----------------------------------------------------------------------===//
// Records
//===----------------------------------------------------------------------===//

/// Does the short representation's character array `__short::__data_` hold
/// exactly `minCap` characters? That is what __min_cap means in libc++ 19 and
/// 22. A libc++ that changed what __min_cap counts would fail this check.
static bool shortBufferHolds(const clang::CXXRecordDecl *rd, int64_t minCap) {
  clang::ASTContext &ctx = rd->getASTContext();
  clang::IdentifierInfo &shortName = ctx.Idents.get("__short");
  for (clang::NamedDecl *nd : rd->lookup(clang::DeclarationName(&shortName))) {
    const auto *srd = llvm::dyn_cast<clang::CXXRecordDecl>(nd);
    if (!srd || !srd->hasDefinition())
      continue;
    for (const clang::FieldDecl *f : srd->getDefinition()->fields()) {
      if (!f->getIdentifier() || f->getName() != "__data_")
        continue;
      const clang::ConstantArrayType *at =
          ctx.getAsConstantArrayType(f->getType());
      return at && at->getSize() == uint64_t(minCap);
    }
  }
  return false;
}

/// libc++'s inline capacity, read from the class itself: the enumerator
/// __min_cap counts the terminator, so the short capacity is one less. Zero,
/// and so no short tier, unless __short::__data_ holds __min_cap characters.
static uint64_t readShortCapacity(const clang::CXXRecordDecl *rd) {
  if (!rd)
    return 0;
  clang::ASTContext &ctx = rd->getASTContext();
  clang::IdentifierInfo &ii = ctx.Idents.get("__min_cap");
  auto capacity = [&](int64_t v) -> uint64_t {
    return v > 1 && shortBufferHolds(rd, v) ? uint64_t(v - 1) : 0;
  };
  for (clang::NamedDecl *nd : rd->lookup(clang::DeclarationName(&ii))) {
    if (const auto *ec = llvm::dyn_cast<clang::EnumConstantDecl>(nd))
      return capacity(ec->getInitVal().getSExtValue());
    if (const auto *vd = llvm::dyn_cast<clang::VarDecl>(nd)) {
      if (const clang::APValue *val = vd->evaluateValue())
        if (val->isInt())
          return capacity(val->getInt().getSExtValue());
    }
  }
  return 0;
}

//===----------------------------------------------------------------------===//
// Program code
//===----------------------------------------------------------------------===//

/// True for the members that may call the global allocation or
/// deallocation functions, which a program may replace with its own code.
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
  case StdMember::RepIsLong:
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

/// Does libc++ copy, move, assign and destroy the elements of the vector
/// that `info`'s callee belongs to as bytes (elementMovesAsBytes)?
static bool hasTrivialElements(const StdCallInfo &info) {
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
  return !elem->isDependentType() &&
         elementMovesAsBytes(elem, md->getASTContext());
}

/// basic_string::erase(size_type pos, size_type n) checks `pos` and throws
/// out_of_range, whose message libc++ allocates with ::operator new. The
/// iterator overloads check nothing and cannot throw.
static bool mayThrowOutOfRange(const StdCallInfo &info) {
  if (info.member != StdMember::Erase)
    return false;
  const clang::FunctionDecl *fd = getFunctionDecl(info.callee);
  return !fd || fd->getNumParams() == 0 ||
         fd->getParamDecl(0)->getType()->isIntegerType();
}

/// True when `t` is exact `std::basic_string_view<char,
/// std::char_traits<char>>` (by value or reference), rejecting arbitrary
/// `StringViewLike` user types whose implicit conversion operator can run
/// arbitrary program code.
static bool isExactLibcxxStringViewParam(clang::QualType t) {
  if (t.isNull())
    return false;
  clang::QualType nr = t.getNonReferenceType().getCanonicalType();
  return classifyRecordDecl(nr->getAsCXXRecordDecl(), /*stage=*/true) ==
         StdFamily::StringView;
}

/// True when `info` is an audited non-throwing search observer on libc++
/// `basic_string<char>` or `basic_string_view<char>` (`starts_with`,
/// `ends_with`, `contains`, `find`, `rfind`, `find_*_of`) taking only
/// built-in `char`, `size_type`, `const char *`, `const basic_string &`, or
/// exact `basic_string_view<char>` parameters (never `substr`, `copy`, `at`,
/// or arbitrary `StringViewLike` template parameters).
static bool isSafeLibcxxStringSearchObserver(const StdCallInfo &info) {
  const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(info.callee));
  if (!md || !md->isConst() || !md->getIdentifier())
    return false;
  unsigned n = md->getNumParams();
  if (n < 1 || n > 3)
    return false;
  bool isSearch = llvm::StringSwitch<bool>(md->getName())
                      .Cases("starts_with", "ends_with", "contains", true)
                      .Cases("find", "rfind", "find_first_of", "find_last_of",
                             "find_first_not_of", "find_last_not_of", true)
                      .Default(false);
  if (!isSearch)
    return false;
  for (unsigned i = 0; i < n; ++i) {
    clang::QualType p = md->getParamDecl(i)->getType();
    bool ok = isCharParam(p) || isSizeParam(p) || isPointerToConstChar(p) ||
              isExactLibcxxStringViewParam(p) ||
              (info.family == StdFamily::BasicString &&
               isConstRefTo(p, md->getParent()));
    if (!ok)
      return false;
  }
  return true;
}

/// True when a library call cannot run code of the program: it calls no
/// allocation function (a replaced ::operator new or delete is program
/// code), and it is a string/string_view member that cannot throw or invoke
/// user conversions, a pointer-only vector/array/span/associative observer,
/// or a vector member whose elements libc++ moves as bytes.
static bool runsNoProgramCode(const StdCallInfo &info) {
  // Check `StringView` before `mayCallAllocationFunctions`: a view never
  // allocates, whereas `CtorCopy`/`CtorCStr`/`CtorCStrLen`/`CopyAssign`/`Dtor`
  // can allocate or free on `basic_string`.
  if (info.family == StdFamily::StringView) {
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
    case StdMember::CompareCStr:
    case StdMember::EqualViewView:
    case StdMember::LessViewView:
    case StdMember::LessEqViewView:
    case StdMember::GreaterViewView:
    case StdMember::GreaterEqViewView:
    case StdMember::ThreeWayViewView:
      return true;
    case StdMember::CompareView: {
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      return md && md->isConst() && md->getNumParams() == 1 &&
             isExactLibcxxStringViewParam(md->getParamDecl(0)->getType());
    }
    case StdMember::ObserveOther: {
      if (isSafeLibcxxStringSearchObserver(info))
        return true;
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      return md && md->isConst() && md->getNumParams() == 0 &&
             md->getIdentifier() && isConstReverseIterName(md->getName());
    }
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
  if (info.family == StdFamily::Span) {
    // Check `Span` before `mayCallAllocationFunctions`: a non-owning view
    // never allocates on default/copy/raw-pointer+count construction, copy
    // assignment, or destruction. Range/iterator constructors stay `CtorOther`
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
  if (info.family == StdFamily::SeqIter) {
    // Only raw-pointer-backed `std::__wrap_iter<T*>` runs no program code.
    auto isRawPtrWrapIter = [](const clang::CXXRecordDecl *rd) {
      auto *spec =
          llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
      return spec && !spec->isExplicitSpecialization() &&
             spec->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>() &&
             spec->getTemplateArgs().size() == 1 &&
             spec->getTemplateArgs()[0].getKind() ==
                 clang::TemplateArgument::Type &&
             spec->getTemplateArgs()[0].getAsType()->isPointerType();
    };
    const auto *fd = getFunctionDecl(info.callee);
    if (const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(fd)) {
      if (!isRawPtrWrapIter(md->getParent()))
        return false;
    } else if (fd) {
      bool anyPtrWrap = false;
      for (const clang::ParmVarDecl *p : fd->parameters()) {
        clang::QualType qt = p->getType().getNonReferenceType();
        if (const auto *rd = qt->getAsCXXRecordDecl()) {
          if (!isRawPtrWrapIter(rd))
            return false;
          anyPtrWrap = true;
        }
      }
      if (!anyPtrWrap)
        return false;
    } else {
      return false;
    }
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
  if (info.family == StdFamily::BasicString) {
    if (info.member == StdMember::ObserveOther) {
      if (isSafeLibcxxStringSearchObserver(info))
        return true;
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      return md && md->isConst() && md->getNumParams() == 0 &&
             md->getIdentifier() && isConstReverseIterName(md->getName());
    }
    if (info.member == StdMember::CompareView) {
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      return md && md->isConst() && md->getNumParams() == 1 &&
             isExactLibcxxStringViewParam(md->getParamDecl(0)->getType());
    }
    return !mayThrowOutOfRange(info);
  }
  if (info.family == StdFamily::Array) {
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
  if (info.family == StdFamily::Map || info.family == StdFamily::MultiMap ||
      info.family == StdFamily::Set || info.family == StdFamily::MultiSet ||
      info.family == StdFamily::UnorderedMap ||
      info.family == StdFamily::UnorderedMultiMap ||
      info.family == StdFamily::UnorderedSet ||
      info.family == StdFamily::UnorderedMultiSet) {
    switch (info.member) {
    case StdMember::Size:
    case StdMember::Empty:
    case StdMember::Begin:
    case StdMember::End:
      return true;
    case StdMember::ObserveOther: {
      const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
          getFunctionDecl(info.callee));
      if (!md || !md->isConst() || md->getNumParams() != 0 ||
          !md->getIdentifier())
        return false;
      llvm::StringRef nm = md->getName();
      bool isOrdered =
          info.family == StdFamily::Map || info.family == StdFamily::MultiMap ||
          info.family == StdFamily::Set || info.family == StdFamily::MultiSet;
      if (!isOrdered)
        return nm == "bucket_count" || nm == "load_factor" ||
               nm == "max_load_factor";
      if (!isConstReverseIterName(nm))
        return false;
      const auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
          md->getParent());
      bool isMap =
          info.family == StdFamily::Map || info.family == StdFamily::MultiMap;
      return hasStdAllocatorArg(spec, isMap ? 3u : 2u);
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
      auto getStdStringCharType = [&](clang::QualType qt) -> clang::QualType {
        if (qt.isNull())
          return {};
        const auto *sp =
            llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                qt.getCanonicalType()->getAsCXXRecordDecl());
        if (!sp)
          return {};
        StdFamily fam = classifyRecordDecl(sp);
        if ((fam != StdFamily::BasicString && fam != StdFamily::StringView) ||
            sp->getTemplateArgs().size() < 1 ||
            sp->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type)
          return {};
        return sp->getTemplateArgs()[0]
            .getAsType()
            .getCanonicalType()
            .getUnqualifiedType();
      };
      // Extracts element types of primary `std::pair<A, B>` or primary
      // `std::tuple<Ts...>` (1..8 non-reference elements).
      auto extractOrderedComposite =
          [&](clang::QualType qt,
              llvm::SmallVectorImpl<clang::QualType> &elems) -> int {
        // Returns 1 for `std::pair`, 2 for `std::tuple`, 0 otherwise.
        if (qt.isNull())
          return 0;
        const auto *sp =
            llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
                qt.getCanonicalType()->getAsCXXRecordDecl());
        if (!sp || !sp->getIdentifier() ||
            !isLibcxxNamespace(sp->getDeclContext()) ||
            sp->isExplicitSpecialization() ||
            !sp->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>())
          return 0;
        llvm::StringRef nm = sp->getName();
        if (nm == "pair") {
          if (sp->getTemplateArgs().size() != 2 ||
              sp->getTemplateArgs()[0].getKind() !=
                  clang::TemplateArgument::Type ||
              sp->getTemplateArgs()[1].getKind() !=
                  clang::TemplateArgument::Type)
            return 0;
          clang::QualType a0 = sp->getTemplateArgs()[0].getAsType();
          clang::QualType a1 = sp->getTemplateArgs()[1].getAsType();
          if (a0.isNull() || a1.isNull() || a0->isReferenceType() ||
              a1->isReferenceType())
            return 0;
          elems.push_back(a0);
          elems.push_back(a1);
          return 1;
        }
        if (nm == "tuple") {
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
      const auto *spec = llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
          md->getParent());
      if (!spec || spec->isExplicitSpecialization() ||
          !spec->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>())
        return false;
      auto argTy = [&](unsigned idx) -> clang::QualType {
        if (idx >= spec->getTemplateArgs().size() ||
            spec->getTemplateArgs()[idx].getKind() !=
                clang::TemplateArgument::Type)
          return {};
        return spec->getTemplateArgs()[idx].getAsType();
      };
      clang::QualType keyTy = argTy(0);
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
        if (!fs || !fs->getIdentifier() ||
            !isLibcxxNamespace(fs->getDeclContext()) ||
            !llvm::is_contained(names, fs->getName()) ||
            fs->getTemplateArgs().size() != 1 ||
            fs->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type)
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
              llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *,
                                4>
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
          if (!isHash)
            return fs->getSpecializedTemplateOrPartial()
                .is<clang::ClassTemplateDecl *>();
          // Standard `std::hash<_Tp *>` is the partial specialization on an
          // unqualified pointer to a template type parameter.
          auto isStdPtrHashPartial =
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
            return isStdPtrHashPartial(ps);
          if (fs->hasDefinition())
            return false;
          const auto *ctd = fs->getSpecializedTemplate();
          if (!ctd)
            return false;
          llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 4>
              partials;
          ctd->getPartialSpecializations(partials);
          bool sawStdPtr = false;
          for (const auto *ps : partials) {
            if (isStdPtrHashPartial(ps)) {
              sawStdPtr = true;
              continue;
            }
            if (ps->getTemplateArgs().size() == 1 &&
                ps->getTemplateArgs()[0].getKind() ==
                    clang::TemplateArgument::Type &&
                ps->getTemplateArgs()[0].getAsType()->isPointerType())
              return false;
          }
          return sawStdPtr;
        }
        if (!canonTarg->isArithmeticType() || canonTarg->isEnumeralType())
          return false;
        if (!isHash && (fs->isExplicitSpecialization() ||
                        !fs->getSpecializedTemplateOrPartial()
                             .is<clang::ClassTemplateDecl *>()))
          return false;
        return true;
      };
      bool isOrdered =
          info.family == StdFamily::Map || info.family == StdFamily::MultiMap ||
          info.family == StdFamily::Set || info.family == StdFamily::MultiSet;
      bool isMap = info.family == StdFamily::Map ||
                   info.family == StdFamily::MultiMap ||
                   info.family == StdFamily::UnorderedMap ||
                   info.family == StdFamily::UnorderedMultiMap;
      // Reject custom / fancy-pointer allocators whose `pointer::operator->()`
      // can run arbitrary user code during node traversal.
      unsigned allocIdx = isOrdered ? (isMap ? 3u : 2u) : (isMap ? 4u : 3u);
      clang::QualType allocTy = argTy(allocIdx);
      const auto *allocSpec = allocTy.isNull()
                                  ? nullptr
                                  : llvm::dyn_cast_if_present<
                                        clang::ClassTemplateSpecializationDecl>(
                                        allocTy->getAsCXXRecordDecl());
      if (!allocSpec || !allocSpec->getIdentifier() ||
          allocSpec->getName() != "allocator" ||
          !isLibcxxNamespace(allocSpec->getDeclContext()) ||
          allocSpec->isExplicitSpecialization() ||
          !allocSpec->getSpecializedTemplateOrPartial()
               .is<clang::ClassTemplateDecl *>())
        return false;
      if (isOrdered) {
        clang::QualType compTy = argTy(isMap ? 2 : 1);
        return !compTy.isNull() &&
               isStdKeyOrVoidFunctor(compTy, {"less", "greater"},
                                     /*isHash=*/false);
      }
      if (info.member == StdMember::LowerBound ||
          info.member == StdMember::UpperBound)
        return false;
      clang::QualType hashTy = argTy(isMap ? 2 : 1);
      clang::QualType eqTy = argTy(isMap ? 3 : 2);
      return !hashTy.isNull() && !eqTy.isNull() &&
             isStdKeyOrVoidFunctor(hashTy, {"hash"}, /*isHash=*/true) &&
             isStdKeyOrVoidFunctor(eqTy, {"equal_to"}, /*isHash=*/false);
    }
    default:
      return false;
    }
  }
  if (info.family == StdFamily::Vector) {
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
    case StdMember::Clear:
    case StdMember::PopBack:
    case StdMember::Erase:
      return hasTrivialElements(info);
    default:
      return false;
    }
  }
  return false;
}

/// A specialization of the class template `name` in namespace std (libc++'s
/// inline namespace included), or null. Rejects explicit and partial
/// specializations unless `allowExplicit` is set (`std::char_traits<char>` is
/// a standard explicit specialization).
static const clang::ClassTemplateSpecializationDecl *
stdSpecialization(clang::QualType t, llvm::StringRef name,
                  bool allowExplicit = false) {
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          t->getAsCXXRecordDecl());
  if (!spec || !spec->getIdentifier() || spec->getName() != name ||
      !isLibcxxNamespace(spec->getDeclContext()))
    return nullptr;
  if (!allowExplicit) {
    if (spec->isExplicitSpecialization() ||
        !spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>())
      return nullptr;
    if (!spec->hasDefinition()) {
      if (const auto *ctd = spec->getSpecializedTemplate()) {
        llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
            partials;
        ctd->getPartialSpecializations(partials);
        if (!partials.empty())
          return nullptr;
      }
    }
  }
  return spec;
}

static clang::QualType
typeArg(const clang::ClassTemplateSpecializationDecl *spec, unsigned i) {
  const auto &args = spec->getTemplateArgs();
  if (i >= args.size() || args[i].getKind() != clang::TemplateArgument::Type)
    return {};
  return args[i].getAsType();
}

/// `alloc` is std::allocator<elem> or `del` is std::default_delete<elem>.
static bool isStdTemplateOf(clang::QualType t, llvm::StringRef name,
                            clang::QualType elem, clang::ASTContext &ast) {
  const auto *spec =
      t.isNull() ? nullptr : stdSpecialization(t, name, name == "char_traits");
  if (!spec || (name == "allocator" && !isPrimaryStdAllocator(spec)))
    return false;
  clang::QualType arg = typeArg(spec, 0);
  return !arg.isNull() && ast.hasSameUnqualifiedType(arg, elem);
}

/// What constructing an `elem` from an argument of its own type runs, for
/// the smart pointers, strings and vectors of the library.
static std::optional<ElementCost>
elementCostOf(clang::QualType elem, bool isMove,
              llvm::function_ref<ElementCost(clang::QualType)> nestedCopy) {
  // std::unique_ptr<T> with the default deleter: a move swaps one pointer.
  if (const auto *up = stdSpecialization(elem, "unique_ptr")) {
    clang::ASTContext &ast = up->getASTContext();
    return isMove && isStdTemplateOf(typeArg(up, 1), "default_delete",
                                     typeArg(up, 0), ast)
               ? ElementCost::NoUserCode
               : ElementCost::UserCode;
  }
  // std::shared_ptr<T>: a copy increments a count, a move swaps pointers.
  if (stdSpecialization(elem, "shared_ptr"))
    return ElementCost::NoUserCode;
  // std::string and std::vector<T> with std::allocator: a move takes the
  // buffer; a copy allocates, and copies the elements of a vector.
  if (const auto *str = stdSpecialization(elem, "basic_string")) {
    clang::ASTContext &ast = str->getASTContext();
    clang::QualType c = typeArg(str, 0);
    if (c.isNull() || !c->isCharType() ||
        !isStdTemplateOf(typeArg(str, 2), "allocator", c, ast))
      return ElementCost::UserCode;
    return isMove ? ElementCost::NoUserCode : ElementCost::Allocates;
  }
  if (const auto *vec = stdSpecialization(elem, "vector")) {
    clang::ASTContext &ast = vec->getASTContext();
    clang::QualType t = typeArg(vec, 0);
    if (t.isNull() || !isStdTemplateOf(typeArg(vec, 1), "allocator", t, ast))
      return ElementCost::UserCode;
    if (isMove)
      return ElementCost::NoUserCode;
    return nestedCopy(t) == ElementCost::UserCode ? ElementCost::UserCode
                                                  : ElementCost::Allocates;
  }
  if (const auto *arr = stdSpecialization(elem, "array")) {
    const auto &args = arr->getTemplateArgs();
    if (args.size() == 2 &&
        args[0].getKind() == clang::TemplateArgument::Type &&
        args[1].getKind() == clang::TemplateArgument::Integral &&
        args[1].getAsIntegral().isNonNegative()) {
      clang::QualType t = args[0].getAsType();
      if (!t.isNull())
        return nestedCopy(t);
    }
  }
  return std::nullopt;
}

/// Does copying a `t` only read the source, keeping no pointer into it? True
/// when the copy copies bytes, and for libc++'s own string, and vector and
/// pair of such types: their copies read characters or elements and
/// allocate. A shared_ptr copy is not: it writes the count in the control
/// block, which the source reaches.
static bool copyReadsSourceOnly(clang::QualType t, clang::ASTContext &ast,
                                unsigned depth = 0) {
  if (t.isNull() || t->isDependentType() || t.isVolatileQualified() ||
      depth > 4)
    return false;
  if (elementCopiesBytes(t, ast))
    return true;
  if (const auto *str = stdSpecialization(t, "basic_string")) {
    clang::QualType c = typeArg(str, 0);
    return !c.isNull() && c->isAnyCharacterType() &&
           isStdTemplateOf(typeArg(str, 1), "char_traits", c, ast) &&
           isStdTemplateOf(typeArg(str, 2), "allocator", c, ast);
  }
  if (const auto *vec = stdSpecialization(t, "vector")) {
    clang::QualType e = typeArg(vec, 0);
    return !e.isNull() &&
           isStdTemplateOf(typeArg(vec, 1), "allocator", e, ast) &&
           copyReadsSourceOnly(e, ast, depth + 1);
  }
  if (const auto *pair = stdSpecialization(t, "pair")) {
    clang::QualType a0 = typeArg(pair, 0), a1 = typeArg(pair, 1);
    if (t.isConstQualified()) {
      if (!a0.isNull())
        a0.addConst();
      if (!a1.isNull())
        a1.addConst();
    }
    return copyReadsSourceOnly(a0, ast, depth + 1) &&
           copyReadsSourceOnly(a1, ast, depth + 1);
  }
  if (const auto *arr = stdSpecialization(t, "array")) {
    const auto &args = arr->getTemplateArgs();
    if (args.size() == 2 &&
        args[0].getKind() == clang::TemplateArgument::Type &&
        args[1].getKind() == clang::TemplateArgument::Integral &&
        args[1].getAsIntegral().isNonNegative()) {
      clang::QualType e = args[0].getAsType();
      if (t.isConstQualified() && !e.isNull())
        e.addConst();
      return copyReadsSourceOnly(e, ast, depth + 1);
    }
  }
  return false;
}

/// A copy, an append or a comparison only reads its source when copying an
/// element only reads it: always for a string's characters, and for a vector
/// when copyReadsSourceOnly holds for its element type.
static bool readsSourceOnly(const StdCallInfo &info) {
  switch (info.member) {
  case StdMember::AppendStr:
  case StdMember::EqualStrStr:
  case StdMember::CompareStr:
  case StdMember::LessStrStr:
  case StdMember::LessEqStrStr:
  case StdMember::GreaterStrStr:
  case StdMember::GreaterEqStrStr:
  case StdMember::ThreeWayStrStr:
    return info.family == StdFamily::BasicString;
  case StdMember::CtorCopy:
  case StdMember::CopyAssign:
    break;
  default:
    return false;
  }
  if (info.family == StdFamily::BasicString)
    return true;
  if (info.family != StdFamily::Vector)
    return false;
  const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(
      getFunctionDecl(info.callee));
  const auto *vec = md ? llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(
                             md->getParent())
                       : nullptr;
  return vec && copyReadsSourceOnly(typeArg(vec, 0), vec->getASTContext());
}

namespace {

static std::optional<LikelySplit>
matchLibcxxLikelySplit(cir::CallOp call, mlir::SymbolTableCollection &symbols) {
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call->getNumResults() != 0 ||
      call.getArgOperands().size() != 3)
    return std::nullopt;
  auto symAttr = call.getCalleeAttr();
  if (!symAttr)
    return std::nullopt;
  auto callee = symbols.lookupNearestSymbolFrom<cir::FuncOp>(call, symAttr);
  if (!callee || callee.isDeclaration() ||
      callee.getBody().empty()) // debug-ops: empty function body check
    return std::nullopt;
  if (!callee.getBody().hasOneBlock())
    return std::nullopt;

  // Soundness guard 1: identify by Clang AST declaration in the libc++ ABI
  // namespace (`isLibcxxNamespace`), never by name text alone.
  const clang::FunctionDecl *fd = getFunctionDecl(callee);
  if (!fd || !fd->getIdentifier() || !isLibcxxNamespace(fd->getDeclContext()))
    return std::nullopt;
  llvm::StringRef name = fd->getName();
  bool likelyVal = true;
  if (name == "__if_likely_else")
    likelyVal = true;
  else if (name == "__if_unlikely_else")
    likelyVal = false;
  else
    return std::nullopt;

  mlir::Block &entry =
      callee.getBody().front(); // debug-ops: entry block args only
  if (entry.getNumArguments() != 3)
    return std::nullopt;
  mlir::Value argCond = entry.getArgument(0);
  mlir::Value argIf = entry.getArgument(1);
  mlir::Value argElse = entry.getArgument(2);
  if (!mlir::isa<cir::BoolType>(argCond.getType()))
    return std::nullopt;

  // Trace the entry-block parameter slots (also handling direct SSA after
  // mem2reg). Reject any unexpected store or extra side effect in `callee`.
  mlir::Value condSlot, ifSlot, elseSlot;
  for (mlir::Operation &op : entry) {
    if (cir::isDebugOp(&op) ||
        mlir::isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::LoadOp,
                  cir::IsConstantOp, cir::ExpectOp, cir::ReturnOp>(&op))
      continue;
    if (auto st = mlir::dyn_cast<cir::StoreOp>(&op)) {
      mlir::Value val = st.getValue(), addr = st.getAddr();
      if (!addr.getDefiningOp<cir::AllocaOp>())
        return std::nullopt;
      if (val == argCond && !condSlot)
        condSlot = addr;
      else if (val == argIf && !ifSlot)
        ifSlot = addr;
      else if (val == argElse && !elseSlot)
        elseSlot = addr;
      else
        return std::nullopt;
      continue;
    }
    if (mlir::isa<cir::IfOp>(&op))
      continue;
    return std::nullopt;
  }

  auto isCondValue = [&](mlir::Value v) -> bool {
    if (auto c = v.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::int_to_bool)
      v = c.getSrc();
    if (auto exp = v.getDefiningOp<cir::ExpectOp>()) {
      mlir::Value expVal = exp.getExpected();
      if (auto c = expVal.getDefiningOp<cir::CastOp>();
          c && c.getKind() == cir::CastKind::bool_to_int)
        expVal = c.getSrc();
      if (auto cst = expVal.getDefiningOp<cir::ConstantOp>()) {
        if (auto ba = mlir::dyn_cast<cir::BoolAttr>(cst.getValue()))
          if (ba.getValue() != likelyVal)
            return false;
        if (auto ia = mlir::dyn_cast<cir::IntAttr>(cst.getValue()))
          if (!ia.getValue().isZero() != likelyVal)
            return false;
      }
      v = exp.getVal();
    }
    if (auto c = v.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::bool_to_int)
      v = c.getSrc();
    if (v == argCond)
      return true;
    if (auto ld = v.getDefiningOp<cir::LoadOp>())
      return condSlot && ld.getAddr() == condSlot;
    return false;
  };

  auto extractSingleClosureCall = [&](mlir::Region &r,
                                      mlir::Value expectedArg) -> cir::FuncOp {
    if (!r.hasOneBlock())
      return {};
    cir::CallOp found;
    for (mlir::Operation &op : r.front()) {
      if (cir::isDebugOp(&op) || mlir::isa<cir::YieldOp>(&op))
        continue;
      if (auto c = mlir::dyn_cast<cir::CallOp>(&op)) {
        if (found || c.isIndirect() || c.getException() ||
            !c.getCleanup().empty() || c->getNumResults() != 0 ||
            c.getArgOperands().size() != 1)
          return {};
        found = c;
        continue;
      }
      return {};
    }
    if (!found || found.getArgOperand(0) != expectedArg)
      return {};
    auto targetAttr = found.getCalleeAttr();
    if (!targetAttr)
      return {};
    auto target =
        symbols.lookupNearestSymbolFrom<cir::FuncOp>(found, targetAttr);
    if (!target || target.isDeclaration() ||
        target.getBody().empty()) // debug-ops: empty function body check
      return {};
    cir::FuncType ft = target.getFunctionType();
    if (ft.isVarArg() || ft.getNumInputs() != 1 ||
        !mlir::isa<cir::VoidType>(ft.getReturnType()))
      return {};
    auto ptrTy = mlir::dyn_cast<cir::PointerType>(ft.getInput(0));
    if (!ptrTy)
      return {};
    return target;
  };

  // Soundness guard 2: fail closed unless every leaf `cir.if` on `cond`
  // invokes the exact same `(thenFn(ifSlot), elseFn(elseSlot))` pair, with no
  // swapped branches and no other side-effecting ops in `callee`.
  cir::FuncOp thenFn, elseFn;
  unsigned leafCount = 0;
  bool valid = true;

  auto checkIf = [&](auto &&self, cir::IfOp ifOp) -> void {
    if (!valid)
      return;
    if (ifOp.getThenRegion().empty() || ifOp.getElseRegion().empty() ||
        !ifOp.getThenRegion().hasOneBlock() ||
        !ifOp.getElseRegion().hasOneBlock()) {
      valid = false;
      return;
    }
    if (auto ic = ifOp.getCondition().getDefiningOp<cir::IsConstantOp>()) {
      if (!isCondValue(ic.getVal())) {
        valid = false;
        return;
      }
      auto walkBranch = [&](mlir::Region &r) {
        cir::IfOp inner;
        for (mlir::Operation &op : r.front()) {
          if (cir::isDebugOp(&op) ||
              mlir::isa<cir::YieldOp, cir::LoadOp, cir::ConstantOp, cir::CastOp,
                        cir::ExpectOp>(&op))
            continue;
          if (auto nested = mlir::dyn_cast<cir::IfOp>(&op); nested && !inner) {
            inner = nested;
            continue;
          }
          valid = false;
          return;
        }
        if (!inner) {
          valid = false;
          return;
        }
        self(self, inner);
      };
      walkBranch(ifOp.getThenRegion());
      walkBranch(ifOp.getElseRegion());
      return;
    }

    if (!isCondValue(ifOp.getCondition())) {
      valid = false;
      return;
    }
    mlir::Value expIfArg = ifSlot ? ifSlot : argIf;
    mlir::Value expElseArg = elseSlot ? elseSlot : argElse;
    cir::FuncOp t = extractSingleClosureCall(ifOp.getThenRegion(), expIfArg);
    cir::FuncOp e = extractSingleClosureCall(ifOp.getElseRegion(), expElseArg);
    if (!t || !e || t == e) {
      valid = false;
      return;
    }
    if (leafCount == 0) {
      thenFn = t;
      elseFn = e;
    } else if (thenFn != t || elseFn != e) {
      valid = false;
      return;
    }
    ++leafCount;
  };

  unsigned topIfs = 0;
  for (mlir::Operation &op : entry) {
    if (auto ifOp = mlir::dyn_cast<cir::IfOp>(&op)) {
      ++topIfs;
      checkIf(checkIf, ifOp);
    }
  }
  if (!valid || topIfs != 1 || leafCount == 0 || !thenFn || !elseFn)
    return std::nullopt;

  // Check closure types match call operands 1 and 2.
  auto tPtrTy =
      mlir::cast<cir::PointerType>(thenFn.getFunctionType().getInput(0));
  auto ePtrTy =
      mlir::cast<cir::PointerType>(elseFn.getFunctionType().getInput(0));
  if (tPtrTy.getPointee() != call.getArgOperand(1).getType() ||
      ePtrTy.getPointee() != call.getArgOperand(2).getType())
    return std::nullopt;

  LikelySplit out;
  out.cond = call.getArgOperand(0);
  out.likelyValue = likelyVal;
  if (likelyVal) {
    out.takenCallee = thenFn;
    out.otherCallee = elseFn;
    out.takenClosure = call.getArgOperand(1);
    out.otherClosure = call.getArgOperand(2);
  } else {
    out.takenCallee = elseFn;
    out.otherCallee = thenFn;
    out.takenClosure = call.getArgOperand(2);
    out.otherClosure = call.getArgOperand(1);
  }
  return out;
}

class LibcxxModel final : public LibraryModel {
public:
  llvm::StringRef id() const override { return "libc++"; }
  StdFamily recognizeRecord(const clang::RecordDecl *rd,
                            bool stage) const override {
    return classifyRecordDecl(rd, stage);
  }
  std::optional<StdFnTag> classify(const clang::FunctionDecl *fd,
                                   bool stage) const override {
    return classifyLibcxxDecl(fd, stage);
  }
  StdMemberTraits traits(StdFamily, StdMember member) const override {
    return memberTraits[unsigned(member)];
  }
  uint64_t inlineCapacity(StdFamily family,
                          const clang::CXXRecordDecl *rd) const override {
    return family == StdFamily::BasicString ? readShortCapacity(rd) : 0;
  }
  TierRule tierRule(StdFamily family) const override {
    return family == StdFamily::BasicString ? TierRule::SizeThreshold
                                            : TierRule::None;
  }
  std::optional<bool> valueWhenInline(StdFamily family,
                                      StdMember member) const override {
    if (family == StdFamily::BasicString && member == StdMember::RepIsLong)
      return false;
    return std::nullopt;
  }
  bool runsNoProgramCode(const StdCallInfo &info) const override {
    return cir::stdlib::runsNoProgramCode(info);
  }
  bool readsSourceOnly(const StdCallInfo &info) const override {
    return cir::stdlib::readsSourceOnly(info);
  }
  std::optional<ElementCost>
  elementCost(clang::QualType elem, bool isMove,
              llvm::function_ref<ElementCost(clang::QualType)> nestedCopy)
      const override {
    return elementCostOf(elem, isMove, nestedCopy);
  }
  std::optional<LikelySplit>
  matchLikelySplit(cir::CallOp call,
                   mlir::SymbolTableCollection &symbols) const override {
    return matchLibcxxLikelySplit(call, symbols);
  }
};

} // namespace

std::unique_ptr<LibraryModel> createLibcxxModel() {
  return std::make_unique<LibcxxModel>();
}

} // namespace cir::stdlib
