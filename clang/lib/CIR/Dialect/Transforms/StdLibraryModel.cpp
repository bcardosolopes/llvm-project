//===- StdLibraryModel.cpp - The registry of library models ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The registry of the std-library layer's library models (StdLibraryModel.h):
// the models, the families they register after the built-in ones, and which
// models are audited. It is built once, on first use, after the command line
// is parsed; it does not change after that, so several threads may read it.
//
//===----------------------------------------------------------------------===//

#include "StdLibraryModel.h"

#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <vector>

static llvm::cl::opt<std::string> clAudited(
    "cir-std-models-audited",
    llvm::cl::desc("The library models whose facts the std-library passes may "
                   "rely on, comma-separated; the others are classified and "
                   "stamped only"),
    llvm::cl::init("libc++"), llvm::cl::Hidden);

static llvm::cl::opt<bool> clGlibcxxModel(
    "cir-std-model-libstdcxx",
    llvm::cl::desc("Register the GNU libstdc++ library model (\"libstdc++\")"),
    llvm::cl::init(false), llvm::cl::Hidden);

static llvm::cl::opt<bool>
    clFollyModel("cir-std-model-folly",
                 llvm::cl::desc("Register the folly library model (\"folly\")"),
                 llvm::cl::init(false), llvm::cl::Hidden);

static llvm::cl::opt<bool> clTestModel(
    "cir-std-test-model",
    llvm::cl::desc("Register a library model for tests, \"test\": the class "
                   "template testlib::vec, a growable sequence, as the family "
                   "\"test.vec\""),
    llvm::cl::init(false), llvm::cl::Hidden);

static llvm::cl::opt<bool> clTestModelOverlap(
    "cir-std-test-model-overlap",
    llvm::cl::desc("With -cir-std-test-model, the test model also claims "
                   "std::vector, which the libc++ model claims too"),
    llvm::cl::init(false), llvm::cl::Hidden);

namespace cir::stdlib {

FamilyRegistrar::~FamilyRegistrar() = default;
LibraryModel::~LibraryModel() = default;

static constexpr llvm::StringLiteral kindNames[] = {
    "none",       "sequence",     "string",   "view",   "fixed",    "ordered",
    "hash_table", "tagged_union", "optional", "buffer", "iterator", "helper"};
static_assert(std::size(kindNames) == unsigned(StdKind::Helper) + 1);

llvm::StringRef getKindName(StdKind kind) { return kindNames[unsigned(kind)]; }

/// The kinds of the built-in families, which the libc++ model owns.
static constexpr StdKind builtinKinds[] = {
    StdKind::None,      StdKind::String,    StdKind::Sequence,
    StdKind::Fixed,     StdKind::View,      StdKind::Ordered,
    StdKind::Ordered,   StdKind::Ordered,   StdKind::Ordered,
    StdKind::HashTable, StdKind::HashTable, StdKind::HashTable,
    StdKind::HashTable, StdKind::Iterator,  StdKind::View,
    StdKind::Helper};
static_assert(std::size(builtinKinds) == unsigned(StdFamily::Last) + 1);
static_assert(unsigned(StdFamily::BasicString) == 1 &&
              unsigned(StdFamily::Vector) == 2 &&
              unsigned(StdFamily::SeqIter) == 13 &&
              unsigned(StdFamily::CharTraits) == 15);

namespace {

/// A model for tests (-cir-std-test-model): the class template testlib::vec,
/// a growable sequence, as the family "test.vec". With
/// -cir-std-test-model-overlap it also claims std::vector, to test two models
/// that claim one record. Its answers are the ones a test of the registry
/// needs, nothing more.
class TestModel final : public LibraryModel {
  StdFamily vec = StdFamily::None;

public:
  llvm::StringRef id() const override { return "test"; }
  void registerFamilies(FamilyRegistrar &registrar) override {
    vec = registrar.add("test.vec", StdKind::Sequence);
  }
  StdFamily recognizeRecord(const clang::RecordDecl *rd, bool) const override {
    const auto *spec =
        llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
    if (!spec || !spec->getIdentifier())
      return StdFamily::None;
    if (clTestModelOverlap && spec->getName() == "vector" &&
        spec->isInStdNamespace())
      return vec;
    if (spec->getName() != "vec")
      return StdFamily::None;
    const clang::DeclContext *dc = spec->getDeclContext();
    while (dc->isInlineNamespace())
      dc = dc->getParent();
    const auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc);
    if (!ns || !ns->getIdentifier() || ns->getName() != "testlib" ||
        !ns->getParent()->getRedeclContext()->isTranslationUnit())
      return StdFamily::None;
    return vec;
  }
  std::optional<StdFnTag> classify(const clang::FunctionDecl *fd,
                                   bool stage) const override {
    const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd);
    if (!md || md->isStatic() || recognizeRecord(md->getParent(), stage) != vec)
      return std::nullopt;
    unsigned n = md->getNumParams();
    auto named = [&](llvm::StringRef name) {
      return md->getIdentifier() && md->getName() == name;
    };
    StdMember member;
    if (const auto *ctor = llvm::dyn_cast<clang::CXXConstructorDecl>(md))
      member = ctor->isDefaultConstructor() && n == 0 ? StdMember::CtorDefault
                                                      : StdMember::CtorOther;
    else if (llvm::isa<clang::CXXDestructorDecl>(md))
      member = StdMember::Dtor;
    else if (named("size") && md->isConst() && n == 0)
      member = StdMember::Size;
    else if (named("empty") && md->isConst() && n == 0)
      member = StdMember::Empty;
    else if (named("push_back") && n == 1)
      member = StdMember::PushBack;
    else
      member = md->isConst() ? StdMember::ObserveOther : StdMember::MutateOther;
    return StdFnTag{vec, member};
  }
  StdMemberTraits traits(StdFamily, StdMember member) const override {
    StdMemberTraits t;
    switch (member) {
    case StdMember::Size:
    case StdMember::Empty:
      t.observer = true;
      break;
    case StdMember::ObserveOther:
      break;
    case StdMember::CtorDefault:
    case StdMember::CtorOther:
      t.mutatesHeader = t.constructs = true;
      break;
    case StdMember::Dtor:
      t.mutatesHeader = t.destroys = true;
      break;
    default:
      t.mutatesHeader = true;
      break;
    }
    return t;
  }
};

struct RegisteredFamily {
  std::string name;
  StdKind kind;
  const LibraryModel *owner;
};

class Registry final : public FamilyRegistrar {
public:
  Registry() {
    // libc++'s model first: it owns the built-in families.
    add(createLibcxxModel());
    if (clGlibcxxModel)
      add(createGlibcxxModel());
    if (clFollyModel)
      add(createFollyModel());
    if (clTestModel)
      add(std::make_unique<TestModel>());
    llvm::SmallVector<llvm::StringRef> names;
    llvm::StringRef(clAudited).split(names, ',', -1, /*KeepEmpty=*/false);
    for (llvm::StringRef name : names) {
      name = name.trim();
      if (llvm::none_of(models, [&](const LibraryModel *model) {
            return model->id() == name;
          }))
        llvm::errs() << "warning: -cir-std-models-audited: unknown library "
                        "model '"
                     << name << "'\n";
      audited.insert(name);
    }
  }

  StdFamily add(llvm::StringRef name, StdKind kind) override {
    size_t value = unsigned(StdFamily::Last) + 1 + families.size();
    if (value > 0xff)
      llvm::report_fatal_error("cir std-library layer: too many families");
    bool taken = llvm::any_of(
        families, [&](const RegisteredFamily &f) { return f.name == name; });
    for (unsigned i = 0; i <= unsigned(StdFamily::Last); ++i)
      taken |= getFamilyName(StdFamily(i)) == name;
    if (taken)
      llvm::report_fatal_error("cir std-library layer: family name '" + name +
                               "' is taken");
    families.push_back({name.str(), kind, adding});
    return StdFamily(value);
  }

  std::vector<std::unique_ptr<LibraryModel>> owned;
  std::vector<const LibraryModel *> models;
  std::vector<RegisteredFamily> families;
  llvm::StringSet<> audited;

private:
  void add(std::unique_ptr<LibraryModel> model) {
    adding = model.get();
    model->registerFamilies(*this);
    adding = nullptr;
    models.push_back(model.get());
    owned.push_back(std::move(model));
  }

  const LibraryModel *adding = nullptr;
};

} // namespace

static Registry &registry() {
  static Registry r;
  return r;
}

static const RegisteredFamily *registered(StdFamily family) {
  if (unsigned(family) <= unsigned(StdFamily::Last))
    return nullptr;
  size_t i = unsigned(family) - unsigned(StdFamily::Last) - 1;
  const std::vector<RegisteredFamily> &families = registry().families;
  return i < families.size() ? &families[i] : nullptr;
}

llvm::ArrayRef<const LibraryModel *> getLibraryModels() {
  return registry().models;
}

StdKind getKind(StdFamily family) {
  if (unsigned(family) <= unsigned(StdFamily::Last))
    return builtinKinds[unsigned(family)];
  const RegisteredFamily *f = registered(family);
  return f ? f->kind : StdKind::None;
}

const LibraryModel *getModel(StdFamily family) {
  // The built-in families, and StdFamily::None, are libc++'s.
  if (unsigned(family) <= unsigned(StdFamily::Last))
    return registry().models.front();
  const RegisteredFamily *f = registered(family);
  return f ? f->owner : nullptr;
}

bool isAudited(const LibraryModel &model) {
  return registry().audited.contains(model.id());
}

bool isAudited(StdFamily family) {
  const LibraryModel *model = getModel(family);
  return model && isAudited(*model);
}

std::optional<ElementCost>
getElementCost(clang::QualType elem, bool isMove,
               llvm::function_ref<ElementCost(clang::QualType)> nestedCopy) {
  std::optional<ElementCost> found;
  const LibraryModel *owner = nullptr;
  for (const LibraryModel *model : getLibraryModels()) {
    std::optional<ElementCost> cost =
        model->elementCost(elem, isMove, nestedCopy);
    if (!cost)
      continue;
    if (owner)
      return std::nullopt;
    found = cost;
    owner = model;
  }
  if (!owner || !isAudited(*owner))
    return std::nullopt;
  return found;
}

llvm::StringRef getRegisteredFamilyName(StdFamily family) {
  const RegisteredFamily *f = registered(family);
  return f ? llvm::StringRef(f->name) : llvm::StringRef("unknown");
}

bool libcxxNameRulesApply(const clang::Decl *d) {
  const LibraryModel *libcxx = getLibraryModels().front();
  if (!isAudited(*libcxx))
    return false;
  // Without a declaration a claim by another model cannot be seen: the name
  // rules apply only when no other model is registered.
  if (!d)
    return getLibraryModels().size() == 1;
  const auto *rd = llvm::dyn_cast<clang::RecordDecl>(d);
  const auto *fd = llvm::dyn_cast<clang::FunctionDecl>(d);
  if (const auto *md = llvm::dyn_cast_if_present<clang::CXXMethodDecl>(fd))
    rd = md->getParent();
  for (const LibraryModel *model : getLibraryModels()) {
    if (model == libcxx)
      continue;
    if (rd && model->recognizeRecord(rd, /*stage=*/false) != StdFamily::None)
      return false;
    if (fd && model->classify(fd, /*stage=*/false))
      return false;
  }
  return true;
}

std::optional<StdFamily> parseRegisteredFamily(llvm::StringRef name) {
  const std::vector<RegisteredFamily> &families = registry().families;
  for (size_t i = 0; i < families.size(); ++i)
    if (families[i].name == name)
      return StdFamily(unsigned(StdFamily::Last) + 1 + i);
  return std::nullopt;
}

static bool hasVolatileOrAtomic(clang::QualType t, clang::ASTContext &ast,
                                unsigned depth = 0) {
  if (t.isNull() || depth > 8)
    return true;
  clang::QualType base = ast.getBaseElementType(t);
  if (t.isVolatileQualified() || base.isVolatileQualified() ||
      t->isAtomicType() || base->isAtomicType())
    return true;
  const auto *rd = base->getAsCXXRecordDecl();
  if (!rd)
    return false;
  if (!rd->hasDefinition())
    return true;
  rd = rd->getDefinition();
  for (const clang::CXXBaseSpecifier &b : rd->bases())
    if (hasVolatileOrAtomic(b.getType(), ast, depth + 1))
      return true;
  for (const clang::FieldDecl *f : rd->fields())
    if (hasVolatileOrAtomic(f->getType(), ast, depth + 1))
      return true;
  return false;
}

static bool hasTemplateOrUsingCopyAssignDecl(const clang::CXXRecordDecl *rd) {
  auto isCtorOrAssignName = [](clang::DeclarationName dn) {
    return dn.getNameKind() == clang::DeclarationName::CXXConstructorName ||
           dn.getCXXOverloadedOperator() == clang::OO_Equal;
  };
  for (const clang::Decl *d : rd->decls()) {
    if (const auto *ft = llvm::dyn_cast<clang::FunctionTemplateDecl>(d)) {
      const clang::FunctionDecl *td = ft->getTemplatedDecl();
      if (llvm::isa<clang::CXXConstructorDecl>(td) ||
          td->getOverloadedOperator() == clang::OO_Equal)
        return true;
    }
    if (llvm::isa<clang::ConstructorUsingShadowDecl>(d))
      return true;
    if (const auto *ud = llvm::dyn_cast<clang::UsingDecl>(d))
      if (isCtorOrAssignName(ud->getDeclName()))
        return true;
    if (const auto *upd = llvm::dyn_cast<clang::UsingPackDecl>(d))
      if (isCtorOrAssignName(upd->getDeclName()))
        return true;
    if (const auto *usd = llvm::dyn_cast<clang::UsingShadowDecl>(d))
      if (isCtorOrAssignName(usd->getDeclName()))
        return true;
  }
  return false;
}

bool elementCopiesBytes(clang::QualType t, clang::ASTContext &ast) {
  if (hasVolatileOrAtomic(t, ast) || !t.isTriviallyCopyableType(ast))
    return false;
  clang::QualType base = ast.getBaseElementType(t);
  const auto *rd = base->getAsCXXRecordDecl();
  if (!rd)
    return true;
  // A `const`-qualified class (e.g. `std::pair<const T, U>`) cannot select a
  // non-const trivial `operator=`, allowing a user `const`-qualified
  // `operator=` to run on copy-assignment.
  if (t.isConstQualified() || base.isConstQualified())
    return false;
  if (!rd->hasDefinition())
    return false;
  rd = rd->getDefinition();
  if (!rd->hasTrivialCopyConstructor() || !rd->hasTrivialCopyAssignment() ||
      hasTemplateOrUsingCopyAssignDecl(rd))
    return false;

  bool hasConstTrivialCopyCtor = false;
  for (const clang::CXXConstructorDecl *ctor : rd->ctors()) {
    if (!ctor->isCopyConstructor())
      continue;
    clang::QualType p = ctor->getParamDecl(0)->getType().getNonReferenceType();
    if (ctor->isDeleted() || ctor->getAccess() != clang::AS_public ||
        !ctor->isTrivial() || ctor->getTrailingRequiresClause() ||
        p.isVolatileQualified())
      return false;
    if (p.isConstQualified())
      hasConstTrivialCopyCtor = true;
  }
  if (!hasConstTrivialCopyCtor &&
      !(rd->needsImplicitCopyConstructor() &&
        !rd->needsOverloadResolutionForCopyConstructor() &&
        rd->hasSimpleCopyConstructor() &&
        rd->implicitCopyConstructorHasConstParam()))
    return false;

  bool hasConstLValueTrivialCopyAssign = false;
  for (const clang::CXXMethodDecl *m : rd->methods()) {
    if (!m->isCopyAssignmentOperator())
      continue;
    clang::QualType p = m->getParamDecl(0)->getType().getNonReferenceType();
    if (m->isDeleted() || m->getAccess() != clang::AS_public ||
        !m->isTrivial() || m->getTrailingRequiresClause() ||
        m->getRefQualifier() == clang::RQ_RValue || p.isVolatileQualified())
      return false;
    if (p.isConstQualified())
      hasConstLValueTrivialCopyAssign = true;
  }
  if (!hasConstLValueTrivialCopyAssign &&
      !(rd->needsImplicitCopyAssignment() &&
        !rd->needsOverloadResolutionForCopyAssignment() &&
        rd->hasSimpleCopyAssignment() &&
        rd->implicitCopyAssignmentHasConstParam()))
    return false;

  return true;
}

bool elementMovesAsBytes(clang::QualType t, clang::ASTContext &ast) {
  if (!elementCopiesBytes(t, ast) || t.isDestructedType())
    return false;
  clang::QualType base = ast.getBaseElementType(t);
  if (base.isDestructedType())
    return false;
  const auto *rd = base->getAsCXXRecordDecl();
  if (!rd)
    return true;
  rd = rd->getDefinition();
  for (const clang::CXXConstructorDecl *ctor : rd->ctors()) {
    if (!ctor->isMoveConstructor())
      continue;
    clang::QualType p = ctor->getParamDecl(0)->getType().getNonReferenceType();
    if (ctor->isDeleted() || ctor->getAccess() != clang::AS_public ||
        !ctor->isTrivial() || ctor->getTrailingRequiresClause() ||
        p.isVolatileQualified())
      return false;
  }
  if (rd->needsImplicitMoveConstructor() &&
      (rd->needsOverloadResolutionForMoveConstructor() ||
       (rd->hasSimpleMoveConstructor() && !rd->hasTrivialMoveConstructor())))
    return false;
  for (const clang::CXXMethodDecl *m : rd->methods()) {
    if (!m->isMoveAssignmentOperator())
      continue;
    clang::QualType p = m->getParamDecl(0)->getType().getNonReferenceType();
    if (m->isDeleted() || m->getAccess() != clang::AS_public ||
        !m->isTrivial() || m->getTrailingRequiresClause() ||
        m->getRefQualifier() == clang::RQ_RValue || p.isVolatileQualified())
      return false;
  }
  if (rd->needsImplicitMoveAssignment() &&
      (rd->needsOverloadResolutionForMoveAssignment() ||
       (rd->hasSimpleMoveAssignment() && !rd->hasTrivialMoveAssignment())))
    return false;
  return true;
}

std::optional<LikelySplit>
matchLikelySplit(cir::CallOp call, mlir::SymbolTableCollection &symbols) {
  std::optional<LikelySplit> found;
  const LibraryModel *owner = nullptr;
  for (const LibraryModel *model : getLibraryModels()) {
    std::optional<LikelySplit> match = model->matchLikelySplit(call, symbols);
    if (!match)
      continue;
    if (owner)
      return std::nullopt;
    found = match;
    owner = model;
  }
  if (!owner || !isAudited(*owner))
    return std::nullopt;
  return found;
}

/// Checks whether a lambda closure passed by value (`closureVal`) into a
/// `LikelySplit` callee holds the captured container `this` pointer in one of
/// its fields without escaping, and returns that field index (or nullopt).
static std::optional<unsigned> findCapturedThisField(
    mlir::Value closureVal, unsigned thisParam,
    llvm::function_ref<std::optional<unsigned>(mlir::Value)> traceToParam) {
  auto load = closureVal.getDefiningOp<cir::LoadOp>();
  if (!load)
    return std::nullopt;
  auto slot = load.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot)
    return std::nullopt;

  // Follow one non-volatile `cir.copy %src to %slot` if a named lambda was
  // copied into an argument temporary before the split call.
  mlir::Operation *loadOp = load.getOperation();
  cir::AllocaOp copySrc;
  bool onlyCopyAndLoad = true;
  for (mlir::Operation *user :
       slot.getResult()
           .getUsers()) { // debug-uses: skipping debug ops explicitly
    if (cir::isDebugOp(user) ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user) ||
        user == loadOp)
      continue;
    if (auto cp = mlir::dyn_cast<cir::CopyOp>(user);
        cp && !cp.getIsVolatile() && cp.getDst() == slot.getResult() &&
        !copySrc) {
      if (auto srcAlloca = cp.getSrc().getDefiningOp<cir::AllocaOp>()) {
        copySrc = srcAlloca;
        loadOp = cp.getOperation();
        continue;
      }
    }
    onlyCopyAndLoad = false;
    break;
  }
  if (onlyCopyAndLoad && copySrc)
    slot = copySrc;

  // Soundness guard: closure slot must not escape — only `cir.get_member`
  // field initializers and the `cir.load`/`cir.copy` feeding the split call
  // (plus debug and lifetime ops) may touch it.
  std::optional<unsigned> thisField;
  for (mlir::Operation *user :
       slot.getResult()
           .getUsers()) { // debug-uses: skipping debug ops explicitly
    if (cir::isDebugOp(user) ||
        mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;
    if (user == loadOp)
      continue;
    auto gm = mlir::dyn_cast<cir::GetMemberOp>(user);
    if (!gm)
      return std::nullopt;
    for (mlir::Operation *mUser :
         gm.getResult()
             .getUsers()) { // debug-uses: skipping debug ops explicitly
      if (cir::isDebugOp(mUser))
        continue;
      auto st = mlir::dyn_cast<cir::StoreOp>(mUser);
      if (!st || st.getAddr() != gm.getResult())
        return std::nullopt;
      if (traceToParam(st.getValue()) == thisParam) {
        if (thisField && *thisField != gm.getIndex())
          return std::nullopt;
        thisField = gm.getIndex();
      }
    }
  }
  return thisField;
}

/// Checks whether a `LikelySplit` lambda callee calls `StdMember::GrowSlowPath`
/// (and if `checkField` is set, verifies the slow-path receiver loads directly
/// from `closure->field[thisField]`).
static bool lambdaCallsGrowSlowPath(cir::FuncOp lambdaFn,
                                    mlir::SymbolTableCollection &symbols,
                                    std::optional<unsigned> thisField) {
  if (!lambdaFn || lambdaFn.isDeclaration() ||
      lambdaFn.getBody().empty()) // debug-ops: empty function body check
    return false;
  mlir::Block &entry =
      lambdaFn.getBody().front(); // debug-ops: entry block args only
  if (entry.getNumArguments() != 1)
    return false;
  mlir::Value selfArg = entry.getArgument(0);

  auto isSelfPtr = [&](mlir::Value v) -> bool {
    if (v == selfArg)
      return true;
    auto ld = v.getDefiningOp<cir::LoadOp>();
    if (!ld)
      return false;
    auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!slot)
      return false;
    // Check slot was stored solely from `selfArg`.
    bool sawSelf = false;
    for (mlir::Operation *u :
         slot.getResult()
             .getUsers()) { // debug-uses: skipping debug ops explicitly
      if (cir::isDebugOp(u) ||
          mlir::isa<cir::LoadOp, cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
        continue;
      auto st = mlir::dyn_cast<cir::StoreOp>(u);
      if (!st || st.getAddr() != slot.getResult() || st.getValue() != selfArg)
        return false;
      sawSelf = true;
    }
    return sawSelf;
  };

  bool grows = false;
  lambdaFn.walk([&](cir::CallOp call) {
    auto info = classifyStdCall(call, symbols);
    if (!info || info->member != StdMember::GrowSlowPath)
      return;
    if (!thisField) {
      grows = true;
      return;
    }
    if (call.getArgOperands().empty())
      return;
    auto recvLoad = call.getArgOperand(0).getDefiningOp<cir::LoadOp>();
    if (!recvLoad)
      return;
    auto gm = recvLoad.getAddr().getDefiningOp<cir::GetMemberOp>();
    if (!gm || gm.getIndex() != *thisField || !isSelfPtr(gm.getAddr()))
      return;
    grows = true;
  });
  return grows;
}

std::optional<GrowthSplit> findGrowthSplit(
    cir::FuncOp member, unsigned thisParam,
    mlir::SymbolTableCollection &symbols,
    llvm::function_ref<std::optional<unsigned>(mlir::Value)> traceToParam) {
  // Path 1: direct `cir.if` capacity check (libc++ 19 and libstdc++).
  cir::IfOp foundIf;
  bool growthInThen = false;
  member.walk([&](cir::IfOp ifOp) {
    if (foundIf)
      return;
    auto regionGrows = [&](mlir::Region &r) {
      bool grows = false;
      r.walk([&](cir::CallOp call) {
        auto info = classifyStdCall(call, symbols);
        if (info && info->member == StdMember::GrowSlowPath &&
            !call.getArgOperands().empty() &&
            traceToParam(call.getArgOperands()[0]) == thisParam)
          grows = true;
      });
      return grows;
    };
    if (!ifOp.getElseRegion().empty() && regionGrows(ifOp.getElseRegion()) &&
        !regionGrows(ifOp.getThenRegion())) {
      foundIf = ifOp;
      growthInThen = false;
    } else if (regionGrows(ifOp.getThenRegion()) &&
               (ifOp.getElseRegion().empty() ||
                !regionGrows(ifOp.getElseRegion()))) {
      foundIf = ifOp;
      growthInThen = true;
    }
  });
  if (foundIf) {
    GrowthSplit gs;
    gs.ifOp = foundIf;
    gs.growthInThen = growthInThen;
    gs.roomCondition = foundIf.getCondition();
    gs.roomPath.region =
        growthInThen ? &foundIf.getElseRegion() : &foundIf.getThenRegion();
    gs.growPath.region =
        growthInThen ? &foundIf.getThenRegion() : &foundIf.getElseRegion();
    return gs;
  }

  // Path 2: library branch-hint wrapper (libc++ 22 `__if_likely_else`).
  std::optional<GrowthSplit> foundSplit;
  bool ambiguous = false;
  member.walk([&](cir::CallOp call) {
    if (ambiguous)
      return;
    auto split = matchLikelySplit(call, symbols);
    if (!split)
      return;
    auto takenField =
        findCapturedThisField(split->takenClosure, thisParam, traceToParam);
    auto otherField =
        findCapturedThisField(split->otherClosure, thisParam, traceToParam);
    if (!takenField || !otherField)
      return;
    bool takenGrows =
        lambdaCallsGrowSlowPath(split->takenCallee, symbols, takenField);
    bool otherGrows =
        lambdaCallsGrowSlowPath(split->otherCallee, symbols, otherField);
    // Also fail closed if the non-growing lambda calls *any* GrowSlowPath.
    bool takenAnyGrow =
        lambdaCallsGrowSlowPath(split->takenCallee, symbols, std::nullopt);
    bool otherAnyGrow =
        lambdaCallsGrowSlowPath(split->otherCallee, symbols, std::nullopt);
    if (takenGrows == otherGrows || (takenAnyGrow && otherAnyGrow))
      return;
    if (foundSplit) {
      ambiguous = true;
      return;
    }
    GrowthSplit gs;
    gs.splitCall = call;
    gs.roomCondition = split->cond;
    bool takenIsThen = split->likelyValue;
    if (otherGrows) {
      gs.growthInThen = !takenIsThen;
      gs.roomPath.callee = split->takenCallee;
      gs.roomPath.closure = split->takenClosure;
      gs.growPath.callee = split->otherCallee;
      gs.growPath.closure = split->otherClosure;
    } else {
      gs.growthInThen = takenIsThen;
      gs.roomPath.callee = split->otherCallee;
      gs.roomPath.closure = split->otherClosure;
      gs.growPath.callee = split->takenCallee;
      gs.growPath.closure = split->takenClosure;
    }
    foundSplit = gs;
  });
  if (ambiguous)
    return std::nullopt;
  return foundSplit;
}

void commitToRoom(GrowthSplit split, cir::FuncOp clone) {
  if (split.ifOp) {
    mlir::OpBuilder builder(split.ifOp.getContext());
    builder.setInsertionPoint(split.ifOp);
    auto c = cir::ConstantOp::create(
        builder, split.ifOp.getLoc(),
        cir::BoolAttr::get(split.ifOp.getContext(), !split.growthInThen));
    split.ifOp.getConditionMutable().assign(c.getResult());
    return;
  }
  if (split.splitCall && split.roomPath.callee && split.roomPath.closure) {
    mlir::Location loc = split.splitCall.getLoc();
    mlir::OpBuilder builder(split.splitCall.getContext());
    mlir::Type closureTy = split.roomPath.closure.getType();
    auto ptrTy = cir::PointerType::get(closureTy);
    uint64_t align = 1;
    if (auto ld = split.roomPath.closure.getDefiningOp<cir::LoadOp>()) {
      if (auto origSlot = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
        if (auto a = origSlot.getAlignment())
          align = std::max<uint64_t>(align, *a);
      }
    }
    if (auto mod = clone->getParentOfType<mlir::ModuleOp>()) {
      mlir::DataLayout dl(mod);
      align = std::max<uint64_t>(align, dl.getTypeABIAlignment(closureTy));
    }
    mlir::IntegerAttr alignAttr =
        builder.getI64IntegerAttr(static_cast<int64_t>(align));
    builder.setInsertionPointToStart(
        &clone.getBody().front()); // debug-ops: entry block alloca hoist
    auto slot = cir::AllocaOp::create(builder, loc, ptrTy, closureTy,
                                      builder.getStringAttr("__room_closure"),
                                      alignAttr);
    builder.setInsertionPoint(split.splitCall);
    cir::StoreOp::create(builder, loc, split.roomPath.closure, slot,
                         /*is_volatile=*/false, /*is_nontemporal=*/false,
                         /*alignment=*/alignAttr,
                         /*sync_scope=*/cir::SyncScopeKindAttr{},
                         /*mem_order=*/cir::MemOrderAttr{},
                         /*tbaa=*/cir::TBAAAttr{});
    cir::CallOp::create(
        builder, loc,
        mlir::FlatSymbolRefAttr::get(split.roomPath.callee.getSymNameAttr()),
        mlir::Type{}, mlir::ValueRange{slot});
    cir::eraseWithDebugUses(split.splitCall);
  }
}

} // namespace cir::stdlib
