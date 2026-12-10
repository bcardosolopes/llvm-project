//===- LoopContainerAdapter.cpp - Container calls the loop pass reads -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// TEMPORARY ADAPTER, TO BE REPLACED by the raised std-library layer; see the
// header. Calls are recognized by their demangled names and checked against
// the operand and result types, so the adapter also works on ClangIR read
// back without an AST.
//
//===----------------------------------------------------------------------===//

#include "LoopContainerAdapter.h"
#include "StdHelpers.h"
#include "StdLibrary.h"
#include "StdLibraryModel.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Demangle/ItaniumDemangle.h"

using namespace cir;
using namespace cir::loopopt;

namespace {

/// Strip "std::" and libc++'s inline namespace ("__1::", "__ndk1::",
/// "__ndk2::") from a qualified name; returns false when the name is not in
/// that namespace. libc++ always puts its classes in one; libstdc++ puts
/// vector in plain std and its strings in std::__cxx11, and its layouts are
/// not libc++'s.
bool stripStd(llvm::StringRef &name) {
  llvm::StringRef work = name;
  if (!work.consume_front("std::"))
    return false;
  if (!cir::consumeLibcxxInlineNamespace(work))
    return false;
  name = work;
  return true;
}

/// Strip "cuda::std::__<digits>::" (NVIDIA libcu++'s versioned inline
/// namespace, such as `cuda::std::__4::`).
bool stripCudaStd(llvm::StringRef &name) {
  llvm::StringRef work = name;
  if (!work.consume_front("cuda::"))
    return false;
  if (!stripStd(work))
    return false;
  name = work;
  return true;
}

/// True when `dc` is inside `cuda::std` (allowing inline ABI namespaces such
/// as `cuda::std::__4`).
bool isCudaStdNamespace(const clang::DeclContext *dc) {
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

std::optional<ContainerFamily> familyFromName(llvm::StringRef name) {
  bool isCuda = false;
  if (!stripStd(name)) {
    if (!stripCudaStd(name))
      return std::nullopt;
    isCuda = true;
  }
  auto is = [&](llvm::StringRef base) {
    return name.starts_with(base) && name.size() > base.size() &&
           name[base.size()] == '<';
  };
  auto isStringViewName = [&]() {
    return is("basic_string_view") || name == "string_view" ||
           name == "wstring_view" || name == "u8string_view" ||
           name == "u16string_view" || name == "u32string_view";
  };
  if (is("array"))
    return ContainerFamily::Array;
  if (is("span") || isStringViewName())
    return ContainerFamily::Span;
  if (is("inplace_vector"))
    return ContainerFamily::SmallVector;
  if (isCuda)
    return std::nullopt;
  // The buffer facts hold for storage from std::allocator only: another
  // allocator may hand out storage inside an object the analysis can see.
  auto stdAllocator = [&]() {
    int depth = 0;
    size_t lastComma = llvm::StringRef::npos;
    for (size_t i = 0; i < name.size(); ++i) {
      char c = name[i];
      if (c == '<')
        ++depth;
      else if (c == '>')
        --depth;
      else if (c == ',' && depth == 1)
        lastComma = i;
    }
    if (lastComma == llvm::StringRef::npos)
      return false;
    // A template argument can be printed without the inline namespace;
    // the container's own name already showed it.
    llvm::StringRef last = name.drop_front(lastComma + 1).ltrim();
    llvm::StringRef plain = last;
    if (plain.consume_front("std::") && plain.starts_with("allocator<"))
      return true;
    return stripStd(last) && last.starts_with("allocator<");
  };
  if (is("vector"))
    return stdAllocator() ? std::optional(ContainerFamily::Vector)
                          : std::nullopt;
  if (is("basic_string"))
    return stdAllocator() ? std::optional(ContainerFamily::BasicString)
                          : std::nullopt;
  return std::nullopt;
}

struct Demangled {
  std::string context;
  std::string base;
  bool isConst = false;
};

std::optional<Demangled> demangle(llvm::StringRef mangled) {
  // The demangler's nodes point into the name, so it must outlive them.
  std::string name = mangled.str();
  llvm::ItaniumPartialDemangler d;
  if (d.partialDemangle(name.c_str()))
    return std::nullopt;
  if (!d.isFunction() || d.isCtorOrDtor())
    return std::nullopt;
  Demangled out;
  size_t n = 0;
  if (char *ctx = d.getFunctionDeclContextName(nullptr, &n)) {
    out.context = ctx;
    std::free(ctx);
  }
  n = 0;
  if (char *base = d.getFunctionBaseName(nullptr, &n)) {
    out.base = base;
    std::free(base);
  }
  out.isConst = d.hasFunctionQualifiers();
  // libc++ marks its members with an ABI tag: "size[abi:fe180000]".
  size_t tag = out.base.find("[abi:");
  if (tag != std::string::npos)
    out.base.resize(tag);
  return out;
}

mlir::Type pointee(mlir::Value v) {
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(v.getType());
  return ptrTy ? ptrTy.getPointee() : mlir::Type();
}

/// Whether the name rules of this file, which are libc++'s, may apply to
/// `rec`: libc++ is audited and no other library model claims the record.
bool libcxxNamesApply(cir::RecordType rec) {
  auto ast = rec.getAst();
  return cir::stdlib::libcxxNameRulesApply(ast ? ast.getRawDecl() : nullptr);
}

/// Maps an audited non-libc++ std-library family onto the loop adapter's
/// container family. Excludes containers whose buffers can be shared via COW
/// (`folly::basic_fbstring`).
std::optional<ContainerFamily>
familyFromAuditedModel(cir::stdlib::StdFamily family) {
  if (!cir::stdlib::isAudited(family))
    return std::nullopt;
  const cir::stdlib::LibraryModel *m = cir::stdlib::getModel(family);
  if (!m)
    return std::nullopt;
  if (m->id() == "libstdc++") {
    switch (cir::stdlib::getKind(family)) {
    case cir::stdlib::StdKind::Sequence:
      return ContainerFamily::Vector;
    case cir::stdlib::StdKind::String:
      return ContainerFamily::BasicString;
    case cir::stdlib::StdKind::Fixed:
      return ContainerFamily::Array;
    case cir::stdlib::StdKind::View:
      return ContainerFamily::Span;
    default:
      return std::nullopt;
    }
  }
  if (m->id() == "folly") {
    llvm::StringRef fname = cir::stdlib::getRegisteredFamilyName(family);
    if (fname == "folly.fbvector")
      return ContainerFamily::AliasedVector;
    if (fname == "folly.small_vector")
      return ContainerFamily::SmallVector;
    if (fname == "folly.range")
      return ContainerFamily::Span;
  }
  return std::nullopt;
}

/// Resolves `call`'s callee to its audited non-libc++ `StdFnTag`, if any.
std::optional<cir::stdlib::StdFnTag>
classifyAuditedModelCall(cir::CallOp call) {
  auto calleeAttr = call.getCalleeAttr();
  if (!calleeAttr)
    return std::nullopt;
  auto callee =
      mlir::SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(call, calleeAttr);
  if (!callee)
    return std::nullopt;
  std::optional<cir::stdlib::StdFnTag> tag =
      cir::stdlib::classifyFunction(callee);
  if (!tag || !familyFromAuditedModel(tag->family))
    return std::nullopt;
  return tag;
}

/// True when `dc` is top-level `namespace __gnu_cxx` (allowing inline
/// version namespaces inside it, such as `_GLIBCXX_BEGIN_NAMESPACE_VERSION`).
bool isGnuCxxNamespace(const clang::DeclContext *dc) {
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

/// True when `rd`'s first three declared fields are `f0`, `f1`, `f2` and any
/// base classes are empty (so member 0 in CIR layout is `f0`).
bool hasLeadingPointerFields(const clang::RecordDecl *rd, llvm::StringRef f0,
                             llvm::StringRef f1, llvm::StringRef f2) {
  const auto *cxx = llvm::dyn_cast_if_present<clang::CXXRecordDecl>(rd);
  if (!cxx || !cxx->hasDefinition())
    return false;
  cxx = cxx->getDefinition();
  if (cxx->isPolymorphic())
    return false;
  for (const clang::CXXBaseSpecifier &b : cxx->bases()) {
    if (b.isVirtual())
      return false;
    const auto *brd = b.getType()->getAsCXXRecordDecl();
    if (!brd || !brd->hasDefinition() || !brd->isEmpty())
      return false;
  }
  auto it = cxx->field_begin();
  for (llvm::StringRef want : {f0, f1, f2}) {
    if (it == cxx->field_end() || !it->getIdentifier() || it->getName() != want)
      return false;
    ++it;
  }
  return true;
}

/// True when `recordTy` is GNU libstdc++'s
/// `__gnu_cxx::__normal_iterator<T *, Container>` wrapping a pointer into an
/// audited `libstdc++` vector or string.
bool isNormalIterType(mlir::Type recordTy, cir::PointerType *elementPtrTy) {
  auto rec = mlir::dyn_cast_or_null<cir::RecordType>(recordTy);
  if (!rec || rec.isIncomplete() || rec.getNumElements() != 1)
    return false;
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(rec.getMembers()[0]);
  if (!ptrTy)
    return false;
  auto ast = rec.getAst();
  if (!ast)
    return false;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          ast.getRawDecl());
  if (!spec || !spec->hasDefinition() || !spec->getIdentifier() ||
      spec->getName() != "__normal_iterator" ||
      !isGnuCxxNamespace(spec->getDeclContext()) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  spec =
      llvm::cast<clang::ClassTemplateSpecializationDecl>(spec->getDefinition());
  if (spec->getNumBases() != 0)
    return false;
  auto fi = spec->field_begin();
  if (fi == spec->field_end() || !fi->getIdentifier() ||
      fi->getName() != "_M_current" || std::next(fi) != spec->field_end())
    return false;
  const clang::TemplateArgumentList &args = spec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Type ||
      !args[0].getAsType()->isPointerType())
    return false;
  const clang::CXXRecordDecl *containerRD =
      args[1].getAsType()->getAsCXXRecordDecl();
  if (!containerRD)
    return false;
  bool auditedGlibcxx = false;
  for (const cir::stdlib::LibraryModel *m : cir::stdlib::getLibraryModels()) {
    if (m->id() != "libstdc++")
      continue;
    cir::stdlib::StdFamily fam =
        m->recognizeRecord(containerRD, /*stage=*/false);
    if (fam != cir::stdlib::StdFamily::None && familyFromAuditedModel(fam)) {
      auditedGlibcxx = true;
      break;
    }
  }
  if (!auditedGlibcxx)
    return false;
  if (elementPtrTy)
    *elementPtrTy = ptrTy;
  return true;
}

} // namespace

bool cir::loopopt::isVectorAppendCall(cir::CallOp call, mlir::Value &object) {
  std::optional<llvm::StringRef> callee = call.getCallee();
  if (!callee || call.getArgOperands().empty())
    return false;
  mlir::ModuleOp mod = call->getParentOfType<mlir::ModuleOp>();
  std::optional<Demangled> d = demangle(*callee);
  if (d && (d->base == "push_back" || d->base == "emplace_back") &&
      familyFromName(d->context) == ContainerFamily::Vector) {
    object = call.getArgOperands()[0];
    return getContainerFamily(pointee(object), mod) == ContainerFamily::Vector;
  }
  if (auto calleeAttr = call.getCalleeAttr()) {
    if (auto calleeFn = mlir::SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(
            call, calleeAttr)) {
      if (auto tag = cir::stdlib::classifyFunction(calleeFn);
          tag && cir::stdlib::isAudited(tag->family)) {
        const cir::stdlib::LibraryModel *model =
            cir::stdlib::getModel(tag->family);
        if (cir::stdlib::getKind(tag->family) == cir::stdlib::StdKind::String &&
            model &&
            model->tierRule(tag->family) ==
                cir::stdlib::TierRule::SizeThreshold &&
            (tag->member == cir::stdlib::StdMember::PushBack ||
             tag->member == cir::stdlib::StdMember::AppendChar)) {
          object = call.getArgOperands()[0];
          return getContainerFamily(pointee(object), mod) ==
                 ContainerFamily::BasicString;
        }
        std::optional<ContainerFamily> family =
            familyFromAuditedModel(tag->family);
        if ((tag->member == cir::stdlib::StdMember::PushBack ||
             tag->member == cir::stdlib::StdMember::EmplaceBack) &&
            family &&
            (isVectorFamily(*family) ||
             *family == ContainerFamily::SmallVector)) {
          object = call.getArgOperands()[0];
          std::optional<ContainerFamily> objFam =
              getContainerFamily(pointee(object), mod);
          return objFam && *objFam == *family;
        }
      }
    }
  }
  return false;
}

bool cir::loopopt::isContainerLifetimeCall(cir::CallOp call) {
  std::optional<llvm::StringRef> callee = call.getCallee();
  if (!callee || call.getArgOperands().empty())
    return false;
  mlir::ModuleOp mod = call->getParentOfType<mlir::ModuleOp>();
  std::string name = callee->str();
  llvm::ItaniumPartialDemangler d;
  if (!d.partialDemangle(name.c_str()) && d.isCtorOrDtor()) {
    size_t n = 0;
    if (char *ctx = d.getFunctionDeclContextName(nullptr, &n)) {
      std::string context = ctx;
      std::free(ctx);
      std::optional<ContainerFamily> family = familyFromName(context);
      if (family &&
          getContainerFamily(pointee(call.getArgOperands()[0]), mod) == family)
        return true;
    }
  }
  if (auto tag = classifyAuditedModelCall(call)) {
    std::optional<ContainerFamily> family = familyFromAuditedModel(tag->family);
    const cir::stdlib::LibraryModel *m = cir::stdlib::getModel(tag->family);
    cir::stdlib::StdMemberTraits traits =
        m ? m->traits(tag->family, tag->member)
          : cir::stdlib::StdMemberTraits{};
    // SmallVector constructs and destroys arbitrary user elements inline inside
    // the object itself, so its constructors and destructor can escape interior
    // pointers into the local object.
    if (family && *family != ContainerFamily::SmallVector &&
        (traits.constructs || traits.destroys) &&
        getContainerFamily(pointee(call.getArgOperands()[0]), mod) == family)
      return true;
  }
  return false;
}

/// The last template argument of a container specialization is std's
/// allocator: the buffer facts hold for its storage only.
static bool
lastArgIsStdAllocator(const clang::ClassTemplateSpecializationDecl *spec) {
  if (!spec)
    return false;
  const clang::TemplateArgumentList &args = spec->getTemplateArgs();
  if (args.size() == 0)
    return false;
  const clang::TemplateArgument &last = args[args.size() - 1];
  if (last.getKind() != clang::TemplateArgument::Type)
    return false;
  const clang::CXXRecordDecl *rd = last.getAsType()->getAsCXXRecordDecl();
  return rd && rd->isInStdNamespace() && rd->getIdentifier() &&
         rd->getName() == "allocator";
}

static bool isValidInplaceVectorRecord(cir::RecordType rec) {
  if (auto ast = rec.getAst()) {
    const auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
            ast.getRawDecl());
    if (!spec || spec->isExplicitSpecialization() ||
        !spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>() ||
        !(spec->isInStdNamespace() ||
          isCudaStdNamespace(spec->getDeclContext())) ||
        !spec->getIdentifier() || spec->getName() != "inplace_vector")
      return false;
    const auto &args = spec->getTemplateArgs();
    if (args.size() != 2 ||
        args[0].getKind() != clang::TemplateArgument::Type ||
        args[1].getKind() != clang::TemplateArgument::Integral)
      return false;
    llvm::APSInt n = args[1].getAsIntegral();
    return n.isUnsigned() && !n.isZero() && n.getBitWidth() <= 64;
  }
  std::string dn = cir::getRecordDisplayName(rec);
  llvm::StringRef s = dn;
  if (s.ends_with(", 0>") || s.ends_with(", 0UL>") || s.ends_with(", 0ULL>") ||
      s.ends_with(", 0U>") || s.ends_with(",0>") || s.ends_with(",0UL>"))
    return false;
  return true;
}

std::optional<ContainerFamily>
cir::loopopt::getContainerFamily(mlir::Type recordTy, mlir::ModuleOp module) {
  auto rec = mlir::dyn_cast_or_null<cir::RecordType>(recordTy);
  if (!rec)
    return std::nullopt;
  if (rec.getName())
    if (std::optional<ContainerFamily> family =
            familyFromName(cir::getRecordDisplayName(rec))) {
      if (libcxxNamesApply(rec)) {
        if (*family == ContainerFamily::SmallVector &&
            !isValidInplaceVectorRecord(rec))
          return std::nullopt;
        return family;
      }
    }
  // A record named by a typedef, as CIRGen names libc++'s basic_string<char>
  // `std::string` after its preferred name, or a container recognized by an
  // audited non-libc++ library model (`libstdc++`, `folly::fbvector`).
  std::optional<cir::stdlib::StdRecordInfo> info =
      cir::stdlib::classifyStdRecord(rec, module);
  if (!info || !cir::stdlib::isAudited(info->family))
    return std::nullopt;
  switch (info->family) {
  case cir::stdlib::StdFamily::Vector:
    if (lastArgIsStdAllocator(info->spec))
      return ContainerFamily::Vector;
    return std::nullopt;
  case cir::stdlib::StdFamily::BasicString:
    if (lastArgIsStdAllocator(info->spec))
      return ContainerFamily::BasicString;
    return std::nullopt;
  case cir::stdlib::StdFamily::Array:
    return ContainerFamily::Array;
  case cir::stdlib::StdFamily::Span:
    return ContainerFamily::Span;
  default:
    return familyFromAuditedModel(info->family);
  }
}

std::optional<uint64_t> cir::loopopt::getStdArrayExtent(mlir::Type recordTy,
                                                        mlir::ModuleOp module) {
  if (getContainerFamily(recordTy, module) != ContainerFamily::Array)
    return std::nullopt;
  auto rec = mlir::cast<cir::RecordType>(recordTy);
  if (auto ast = rec.getAst()) {
    const auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
            ast.getRawDecl());
    if (!spec || spec->isExplicitSpecialization() ||
        !spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>())
      return std::nullopt;
    const auto &args = spec->getTemplateArgs();
    if (args.size() != 2 ||
        args[1].getKind() != clang::TemplateArgument::Integral)
      return std::nullopt;
    llvm::APSInt n = args[1].getAsIntegral();
    if (!n.isUnsigned() || n.getBitWidth() > 64)
      return std::nullopt;
    if (n.isZero())
      return uint64_t(0);
    if (rec.isIncomplete() || rec.getNumElements() != 1)
      return std::nullopt;
    auto arr = mlir::dyn_cast<cir::ArrayType>(rec.getMembers()[0]);
    if (!arr || arr.getSize() != n.getZExtValue())
      return std::nullopt;
    return arr.getSize();
  }
  if (rec.isIncomplete() || rec.getNumElements() != 1)
    return std::nullopt;
  auto arr = mlir::dyn_cast<cir::ArrayType>(rec.getMembers()[0]);
  if (!arr)
    return std::nullopt;
  return arr.getSize();
}

std::optional<uint64_t>
cir::loopopt::getStdSpanStaticExtent(mlir::Type recordTy,
                                     mlir::ModuleOp module) {
  if (getContainerFamily(recordTy, module) != ContainerFamily::Span)
    return std::nullopt;
  auto rec = mlir::cast<cir::RecordType>(recordTy);
  auto ast = rec.getAst();
  if (!ast)
    return std::nullopt;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          ast.getRawDecl());
  if (!spec || spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial()
           .is<clang::ClassTemplateDecl *>() ||
      !(spec->isInStdNamespace() ||
        isCudaStdNamespace(spec->getDeclContext())) ||
      !spec->getIdentifier() || spec->getName() != "span")
    return std::nullopt;
  const auto &args = spec->getTemplateArgs();
  if (args.size() != 2 ||
      args[1].getKind() != clang::TemplateArgument::Integral)
    return std::nullopt;
  llvm::APSInt n = args[1].getAsIntegral();
  if (!n.isUnsigned() || n.isZero() || n.isAllOnes() || n.getBitWidth() > 64)
    return std::nullopt;
  return n.getZExtValue();
}

std::optional<uint64_t>
cir::loopopt::getStdBitsetSizeExtent(cir::CallOp call, mlir::ModuleOp module) {
  if (!module || !call || call.isIndirect() ||
      call.getArgOperands().size() > 1 || call.getException() ||
      !call.getCleanup().empty() || call->getNumResults() != 1 ||
      !mlir::isa<cir::IntType>(call->getResult(0).getType()))
    return std::nullopt;
  auto callee = module.lookupSymbol<cir::FuncOp>(call.getCalleeAttr());
  if (!callee)
    return std::nullopt;
  auto ast =
      mlir::dyn_cast_or_null<cir::ASTCXXMethodDeclAttr>(callee.getAstAttr());
  if (!ast)
    return std::nullopt;
  const clang::CXXMethodDecl *md = ast.getAst();
  if (!md || !md->getIdentifier() || md->getNumParams() != 0)
    return std::nullopt;
  const auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          md->getParent());
  if (!spec || !spec->getIdentifier() ||
      !(spec->isInStdNamespace() ||
        isCudaStdNamespace(spec->getDeclContext())) ||
      spec->isExplicitSpecialization())
    return std::nullopt;

  llvm::StringRef recName = spec->getName();
  llvm::StringRef methName = md->getName();
  bool isBitset = recName == "bitset" && methName == "size";
  bool isArray =
      recName == "array" && (methName == "size" || methName == "max_size");
  bool isInplaceVec = recName == "inplace_vector" &&
                      (methName == "capacity" || methName == "max_size");
  if (!isBitset && !isArray && !isInplaceVec)
    return std::nullopt;

  // `std::inplace_vector<T, N>::capacity()` and `max_size()` are `static
  // constexpr` in C++26 / CUDA CCCL (0 CIR operands), while non-static const
  // methods take `this` (1 CIR operand) whose record type must match `spec`.
  if (md->isStatic()) {
    if (!isInplaceVec || !call.getArgOperands().empty())
      return std::nullopt;
  } else {
    if (!md->isConst() || call.getArgOperands().size() != 1)
      return std::nullopt;
    auto ptrTy =
        mlir::dyn_cast<cir::PointerType>(call.getArgOperands()[0].getType());
    auto rec = ptrTy ? mlir::dyn_cast<cir::RecordType>(ptrTy.getPointee())
                     : cir::RecordType{};
    if (!rec || !rec.getAst() || rec.getAst().getRawDecl() != spec)
      return std::nullopt;
  }

  auto isZeroSizePartial =
      [](const clang::ClassTemplatePartialSpecializationDecl *ps) {
        if (!ps || ps->getTemplateArgs().size() != 2)
          return false;
        const auto &pArgs = ps->getTemplateArgs();
        return pArgs[0].getKind() == clang::TemplateArgument::Type &&
               llvm::isa<clang::TemplateTypeParmType>(
                   pArgs[0].getAsType().getCanonicalType()) &&
               pArgs[1].getKind() == clang::TemplateArgument::Integral &&
               pArgs[1].getAsIntegral().isZero();
      };
  if (auto *ps =
          spec->getSpecializedTemplateOrPartial()
              .dyn_cast<clang::ClassTemplatePartialSpecializationDecl *>()) {
    if (isBitset || !isZeroSizePartial(ps))
      return std::nullopt;
  } else if (spec->getSpecializedTemplateOrPartial()
                 .is<clang::ClassTemplateDecl *>()) {
    if (const auto *ctd = spec->getSpecializedTemplate()) {
      llvm::SmallVector<clang::ClassTemplatePartialSpecializationDecl *, 2>
          partials;
      ctd->getPartialSpecializations(partials);
      for (const auto *ps : partials)
        if (isBitset || !isZeroSizePartial(ps))
          return std::nullopt;
    }
  } else {
    return std::nullopt;
  }

  const auto &args = spec->getTemplateArgs();
  unsigned extentIdx = isBitset ? 0u : 1u;
  unsigned expectedArgs = isBitset ? 1u : 2u;
  if (args.size() != expectedArgs ||
      args[extentIdx].getKind() != clang::TemplateArgument::Integral)
    return std::nullopt;
  llvm::APSInt val = args[extentIdx].getAsIntegral();
  if (val.isNegative() || val.getActiveBits() > 64)
    return std::nullopt;
  return val.getZExtValue();
}

llvm::SmallVector<unsigned, 4>
cir::loopopt::getSpanBeginPath(mlir::Type recordTy, mlir::ModuleOp module) {
  if (getContainerFamily(recordTy, module) != ContainerFamily::Span)
    return {};
  auto rec = mlir::cast<cir::RecordType>(recordTy);
  if (rec.isIncomplete() || rec.getNumElements() < 1 ||
      rec.getNumElements() > 2)
    return {};
  if (auto ast = rec.getAst()) {
    const auto *cxx =
        llvm::dyn_cast_if_present<clang::CXXRecordDecl>(ast.getRawDecl());
    if (!cxx || !cxx->hasDefinition() ||
        cxx->getDefinition()->getNumBases() != 0)
      return {};
    auto fi = cxx->getDefinition()->field_begin();
    auto fe = cxx->getDefinition()->field_end();
    if (fi == fe || !fi->getIdentifier())
      return {};
    llvm::StringRef f0 = fi->getName();
    if (mlir::isa<cir::PointerType>(rec.getMembers()[0]) &&
        (f0 == "__data_" || f0 == "_M_ptr" || f0 == "b_"))
      return {0};
    ++fi;
    if (rec.getNumElements() == 2 && fi != fe && fi->getIdentifier() &&
        mlir::isa<cir::IntType>(rec.getMembers()[0]) &&
        mlir::isa<cir::PointerType>(rec.getMembers()[1]) && f0 == "_M_len" &&
        fi->getName() == "_M_str")
      return {1};
    return {};
  }
  if (rec.getNumElements() == 1 &&
      mlir::isa<cir::PointerType>(rec.getMembers()[0]))
    return {0};
  if (rec.getNumElements() == 2) {
    if (mlir::isa<cir::PointerType>(rec.getMembers()[0]) &&
        (mlir::isa<cir::IntType>(rec.getMembers()[1]) ||
         mlir::isa<cir::PointerType>(rec.getMembers()[1]) ||
         mlir::isa<cir::RecordType>(rec.getMembers()[1])))
      return {0};
    if (mlir::isa<cir::IntType>(rec.getMembers()[0]) &&
        mlir::isa<cir::PointerType>(rec.getMembers()[1]))
      return {1};
  }
  return {};
}

std::optional<unsigned>
cir::loopopt::getVectorBeginMemberIndex(mlir::Type recordTy) {
  if (getContainerFamily(recordTy) != ContainerFamily::Vector)
    return std::nullopt;
  auto rec = mlir::cast<cir::RecordType>(recordTy);
  // libc++: pointer __begin_, pointer __end_, then the capacity pair.
  if (rec.isIncomplete() || rec.getNumElements() < 3 ||
      !mlir::isa<cir::PointerType>(rec.getMembers()[0]) ||
      !mlir::isa<cir::PointerType>(rec.getMembers()[1]))
    return std::nullopt;
  // With the class at hand, member 0 must be named __begin_: a libc++ that
  // put another pointer first gets no rewrite. CIR read back without its AST
  // keeps only the types to check.
  if (auto ast = rec.getAst()) {
    const clang::RecordDecl *rd = ast.getRawDecl();
    auto first = rd ? rd->field_begin() : clang::RecordDecl::field_iterator();
    if (!rd || first == rd->field_end() || !first->getIdentifier() ||
        first->getName() != "__begin_")
      return std::nullopt;
  }
  return 0u;
}

llvm::SmallVector<unsigned, 4>
cir::loopopt::getVectorBeginPath(mlir::Type recordTy, mlir::ModuleOp module) {
  std::optional<ContainerFamily> family = getContainerFamily(recordTy, module);
  if (!family || !isVectorFamily(*family))
    return {};
  if (getVectorBeginMemberIndex(recordTy))
    return {0};
  auto rec = mlir::cast<cir::RecordType>(recordTy);
  if (rec.isIncomplete() || rec.getNumElements() < 1)
    return {};
  auto firstRec = mlir::dyn_cast<cir::RecordType>(rec.getMembers()[0]);
  if (!firstRec || !firstRec.getName() || firstRec.isIncomplete())
    return {};
  // Newer libc++: `__vector_layout<...>` containing `{__begin_, ...}`.
  {
    std::string displayName = cir::getRecordDisplayName(firstRec);
    llvm::StringRef name = displayName;
    if (stripStd(name) && name.starts_with("__vector_layout<") &&
        firstRec.getNumElements() >= 3 &&
        mlir::isa<cir::PointerType>(firstRec.getMembers()[0]))
      return {0, 0};
  }
  // Audited non-libc++ vector layouts.
  std::optional<cir::stdlib::StdRecordInfo> info =
      cir::stdlib::classifyStdRecord(rec, module);
  if (!info || !cir::stdlib::isAudited(info->family))
    return {};
  const cir::stdlib::LibraryModel *m = cir::stdlib::getModel(info->family);
  if (!m)
    return {};
  if (m->id() == "folly" &&
      cir::stdlib::getRegisteredFamilyName(info->family) == "folly.fbvector") {
    if (rec.getNumElements() != 1 || firstRec.getNumElements() != 3 ||
        !mlir::isa<cir::PointerType>(firstRec.getMembers()[0]) ||
        !mlir::isa<cir::PointerType>(firstRec.getMembers()[1]) ||
        !mlir::isa<cir::PointerType>(firstRec.getMembers()[2]))
      return {};
    if (auto ast = rec.getAst()) {
      const auto *cxx =
          llvm::dyn_cast_if_present<clang::CXXRecordDecl>(ast.getRawDecl());
      if (!cxx || !cxx->hasDefinition() ||
          cxx->getDefinition()->getNumBases() != 0)
        return {};
      auto fi = cxx->getDefinition()->field_begin();
      if (fi == cxx->getDefinition()->field_end() || !fi->getIdentifier() ||
          fi->getName() != "impl_")
        return {};
    }
    if (auto iAst = firstRec.getAst()) {
      if (!hasLeadingPointerFields(iAst.getRawDecl(), "b_", "e_", "z_"))
        return {};
    } else if (!llvm::StringRef(cir::getRecordDisplayName(firstRec))
                    .ends_with("::Impl")) {
      return {};
    }
    return {0, 0};
  }
  if (m->id() == "libstdc++" &&
      cir::stdlib::getKind(info->family) == cir::stdlib::StdKind::Sequence) {
    // GCC 9+: vector -> _Vector_base -> _Vector_impl -> _Vector_impl_data
    //         {_M_start, _M_finish, _M_end_of_storage} (path {0, 0, 0, 0}).
    // GCC 8:  vector -> _Vector_base -> _Vector_impl
    //         {_M_start, _M_finish, _M_end_of_storage} (path {0, 0, 0}).
    if (rec.getNumElements() != 1 || firstRec.getNumElements() != 1)
      return {};
    auto impl = mlir::dyn_cast<cir::RecordType>(firstRec.getMembers()[0]);
    if (!impl || impl.isIncomplete())
      return {};
    auto isDataTuple = [](cir::RecordType d) {
      if (d.getNumElements() < 3 ||
          !mlir::isa<cir::PointerType>(d.getMembers()[0]) ||
          !mlir::isa<cir::PointerType>(d.getMembers()[1]) ||
          !mlir::isa<cir::PointerType>(d.getMembers()[2]))
        return false;
      if (auto dAst = d.getAst())
        return hasLeadingPointerFields(dAst.getRawDecl(), "_M_start",
                                       "_M_finish", "_M_end_of_storage");
      std::string dn = cir::getRecordDisplayName(d);
      return llvm::StringRef(dn).contains("_Vector_impl");
    };
    if (impl.getNumElements() == 1) {
      if (auto data = mlir::dyn_cast<cir::RecordType>(impl.getMembers()[0]);
          data && !data.isIncomplete() && isDataTuple(data))
        return {0, 0, 0, 0};
    } else if (isDataTuple(impl)) {
      return {0, 0, 0};
    }
  }
  return {};
}

llvm::SmallVector<unsigned, 4>
cir::loopopt::getBasicStringBeginPath(mlir::Type recordTy,
                                      mlir::ModuleOp module) {
  if (getContainerFamily(recordTy, module) != ContainerFamily::BasicString)
    return {};
  auto rec = mlir::cast<cir::RecordType>(recordTy);
  if (rec.isIncomplete() || rec.getNumElements() < 2)
    return {};
  std::optional<cir::stdlib::StdRecordInfo> info =
      cir::stdlib::classifyStdRecord(rec, module);
  if (!info || !cir::stdlib::isAudited(info->family))
    return {};
  const cir::stdlib::LibraryModel *m = cir::stdlib::getModel(info->family);
  if (!m || m->id() != "libstdc++")
    return {};
  auto hider = mlir::dyn_cast<cir::RecordType>(rec.getMembers()[0]);
  if (!hider || hider.isIncomplete() || hider.getNumElements() < 1 ||
      !mlir::isa<cir::PointerType>(hider.getMembers()[0]))
    return {};
  if (auto ast = rec.getAst()) {
    const auto *cxx =
        llvm::dyn_cast_if_present<clang::CXXRecordDecl>(ast.getRawDecl());
    if (!cxx || !cxx->hasDefinition() ||
        cxx->getDefinition()->getNumBases() != 0)
      return {};
    auto fi = cxx->getDefinition()->field_begin();
    if (fi == cxx->getDefinition()->field_end() || !fi->getIdentifier() ||
        fi->getName() != "_M_dataplus")
      return {};
    if (auto hAst = hider.getAst()) {
      const auto *hcxx =
          llvm::dyn_cast_if_present<clang::CXXRecordDecl>(hAst.getRawDecl());
      if (!hcxx || !hcxx->hasDefinition() || hcxx->isPolymorphic())
        return {};
      hcxx = hcxx->getDefinition();
      for (const clang::CXXBaseSpecifier &b : hcxx->bases()) {
        if (b.isVirtual())
          return {};
        const auto *brd = b.getType()->getAsCXXRecordDecl();
        if (!brd || !brd->hasDefinition() || !brd->isEmpty())
          return {};
      }
      auto hfi = hcxx->field_begin();
      if (hfi == hcxx->field_end() || !hfi->getIdentifier() ||
          hfi->getName() != "_M_p")
        return {};
    }
  }
  return {0, 0};
}

std::optional<ContainerCall>
cir::loopopt::classifyContainerCall(cir::CallOp call) {
  std::optional<llvm::StringRef> callee = call.getCallee();
  if (!callee || call.getArgOperands().empty())
    return std::nullopt;
  mlir::ModuleOp mod = call->getParentOfType<mlir::ModuleOp>();
  mlir::Value object = call.getArgOperands()[0];
  unsigned nargs = call.getArgOperands().size();
  if (std::optional<Demangled> d = demangle(*callee)) {
    if (std::optional<ContainerFamily> family = familyFromName(d->context)) {
      if (getContainerFamily(pointee(object), mod) != family)
        return std::nullopt;
      llvm::StringRef base = d->base;
      ContainerCall out{*family, ContainerMember::Size, object};
      if ((base == "begin" || base == "cbegin") && nargs == 1)
        out.member = ContainerMember::Begin;
      else if ((base == "end" || base == "cend") && nargs == 1)
        out.member = ContainerMember::End;
      else if (base == "size" && nargs == 1 && d->isConst)
        out.member = ContainerMember::Size;
      else if (base == "empty" && nargs == 1 && d->isConst)
        out.member = ContainerMember::Empty;
      else if (base == "data" && nargs == 1)
        out.member = ContainerMember::Data;
      else if (base == "operator[]" && nargs == 2 &&
               mlir::isa<cir::IntType>(call.getArgOperands()[1].getType()) &&
               call.getNumResults() == 1 &&
               mlir::isa<cir::PointerType>(call.getResult().getType())) {
        out.member = ContainerMember::Index;
        out.indexOperand = 1;
      } else
        return std::nullopt;
      return out;
    }
  }
  auto tag = classifyAuditedModelCall(call);
  if (!tag)
    return std::nullopt;
  std::optional<ContainerFamily> family = familyFromAuditedModel(tag->family);
  if (!family || getContainerFamily(pointee(object), mod) != family)
    return std::nullopt;
  ContainerCall out{*family, ContainerMember::Size, object};
  switch (tag->member) {
  case cir::stdlib::StdMember::Begin:
    if (nargs != 1 || call.getNumResults() != 1)
      return std::nullopt;
    out.member = ContainerMember::Begin;
    return out;
  case cir::stdlib::StdMember::End:
    if (nargs != 1 || call.getNumResults() != 1)
      return std::nullopt;
    out.member = ContainerMember::End;
    return out;
  case cir::stdlib::StdMember::Size:
    if (nargs != 1 || call.getNumResults() != 1)
      return std::nullopt;
    out.member = ContainerMember::Size;
    return out;
  case cir::stdlib::StdMember::Empty:
    if (nargs != 1 || call.getNumResults() != 1)
      return std::nullopt;
    out.member = ContainerMember::Empty;
    return out;
  case cir::stdlib::StdMember::Data:
    if (nargs != 1 || call.getNumResults() != 1)
      return std::nullopt;
    out.member = ContainerMember::Data;
    return out;
  case cir::stdlib::StdMember::Index:
    if (nargs == 2 &&
        mlir::isa<cir::IntType>(call.getArgOperands()[1].getType()) &&
        call.getNumResults() == 1 &&
        mlir::isa<cir::PointerType>(call.getResult().getType())) {
      out.member = ContainerMember::Index;
      out.indexOperand = 1;
      return out;
    }
    return std::nullopt;
  default:
    return std::nullopt;
  }
}

bool cir::loopopt::isWrapIterType(mlir::Type recordTy,
                                  cir::PointerType *elementPtrTy) {
  auto rec = mlir::dyn_cast_or_null<cir::RecordType>(recordTy);
  if (!rec || !rec.getName() || rec.isIncomplete())
    return false;
  std::string displayName = cir::getRecordDisplayName(rec);
  llvm::StringRef name = displayName;
  if ((stripStd(name) || stripCudaStd(name)) &&
      name.starts_with("__wrap_iter<")) {
    if (rec.getNumElements() != 1 || !libcxxNamesApply(rec))
      return false;
    auto ptrTy = mlir::dyn_cast<cir::PointerType>(rec.getMembers()[0]);
    if (!ptrTy)
      return false;
    if (elementPtrTy)
      *elementPtrTy = ptrTy;
    return true;
  }
  return isNormalIterType(recordTy, elementPtrTy);
}

std::optional<WrapIterCall>
cir::loopopt::classifyWrapIterCall(cir::CallOp call) {
  std::optional<llvm::StringRef> callee = call.getCallee();
  if (!callee)
    return std::nullopt;
  auto args = call.getArgOperands();
  if (args.empty() || args.size() > 2)
    return std::nullopt;
  bool allNormal = llvm::all_of(args, [](mlir::Value a) {
    return isNormalIterType(pointee(a), nullptr);
  });
  if (!allNormal) {
    for (mlir::Value a : args)
      if (!isWrapIterType(pointee(a), nullptr) ||
          isNormalIterType(pointee(a), nullptr))
        return std::nullopt;
  }
  WrapIterCall out;
  out.iterators.assign(args.begin(), args.end());
  if (allNormal) {
    auto calleeOp = mlir::SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(
        call, call.getCalleeAttr());
    const clang::FunctionDecl *fd =
        calleeOp ? cir::stdlib::getFunctionDecl(calleeOp) : nullptr;
    if (!fd)
      return std::nullopt;
    if (args.size() == 1) {
      const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || md->getNumParams() != 0 ||
          !isGnuCxxNamespace(md->getParent()->getDeclContext()) ||
          !md->getParent()->getIdentifier() ||
          md->getParent()->getName() != "__normal_iterator")
        return std::nullopt;
      if (md->getOverloadedOperator() == clang::OO_Star &&
          call.getNumResults() == 1 &&
          call.getResult().getType() ==
              mlir::cast<cir::RecordType>(pointee(args[0])).getMembers()[0]) {
        out.op = WrapIterOp::Deref;
        return out;
      }
      if (md->getOverloadedOperator() == clang::OO_PlusPlus &&
          call.getNumResults() == 1 &&
          call.getResult().getType() == args[0].getType()) {
        out.op = WrapIterOp::Increment;
        return out;
      }
      return std::nullopt;
    }
    if (args.size() == 2 && pointee(args[0]) == pointee(args[1]) &&
        !llvm::isa<clang::CXXMethodDecl>(fd) && fd->getNumParams() == 2 &&
        isGnuCxxNamespace(fd->getDeclContext()) && call.getNumResults() == 1 &&
        mlir::isa<cir::BoolType>(call.getResult().getType())) {
      if (fd->getOverloadedOperator() == clang::OO_ExclaimEqual) {
        out.op = WrapIterOp::NotEqual;
        return out;
      }
      if (fd->getOverloadedOperator() == clang::OO_EqualEqual) {
        out.op = WrapIterOp::Equal;
        return out;
      }
    }
    return std::nullopt;
  }
  std::optional<Demangled> d = demangle(*callee);
  if (!d)
    return std::nullopt;
  llvm::StringRef ctx = d->context;
  if (!stripStd(ctx) && !stripCudaStd(ctx))
    return std::nullopt;
  if (args.size() == 1 && ctx.starts_with("__wrap_iter<")) {
    if (d->base == "operator*" && call.getNumResults() == 1 &&
        call.getResult().getType() ==
            mlir::cast<cir::RecordType>(pointee(args[0])).getMembers()[0]) {
      out.op = WrapIterOp::Deref;
      return out;
    }
    if (d->base == "operator++" && call.getNumResults() == 1 &&
        call.getResult().getType() == args[0].getType()) {
      out.op = WrapIterOp::Increment;
      return out;
    }
    return std::nullopt;
  }
  if (args.size() == 2 && pointee(args[0]) == pointee(args[1]) &&
      call.getNumResults() == 1 &&
      mlir::isa<cir::BoolType>(call.getResult().getType())) {
    if (d->base == "operator!=") {
      out.op = WrapIterOp::NotEqual;
      return out;
    }
    if (d->base == "operator==") {
      out.op = WrapIterOp::Equal;
      return out;
    }
  }
  return std::nullopt;
}
