//===--- CIRGenRefcountedMember.cpp - cir.refcounted_member for a function ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Decides, from the clang AST, the `cir.refcounted_member` attribute of a
// function: what cir-refcount-opt needs to know about it as a callee. The pass
// reads only the attribute, so the registry of refcounted types, the read-only
// accessor list and the container tables live here, where the AST is.
//
//===----------------------------------------------------------------------===//

#include "CIRGenModule.h"
#include "clang/CIR/ObjectOps.h"

#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Regex.h"
#include "llvm/Support/VirtualFileSystem.h"

#include <optional>

using namespace clang;
using namespace clang::CIRGen;

namespace {

// One refcounted smart pointer family. A family has an owner class, whose copy
// and move constructors take and transfer a reference, and classes whose
// destructors release one or whose const members read the pointer: the owner
// itself and, for shared_ptr, the library's helper classes.
struct RefcountedFamily {
  cir::RefcountFamily family;
  llvm::StringRef ownerClassName;
  llvm::ArrayRef<llvm::StringRef> dtorClassNames;
  llvm::ArrayRef<llvm::StringRef> accessorClassNames;
  // The owner must be std::unique_ptr or std::shared_ptr itself (declared
  // directly in std, through inline namespaces), not a same-named class.
  bool requireSmartPointerOwner;
};

constexpr llvm::StringRef kSharedPtrDtorNames[] = {"shared_ptr", "__shared_ptr",
                                                   "__shared_ptr_pointer",
                                                   "__shared_ptr_emplace"};
constexpr llvm::StringRef kSharedPtrAccessorNames[] = {
    "shared_ptr", "__shared_ptr", "__shared_ptr_access", "__shared_ptr_pointer",
    "__shared_ptr_emplace"};
constexpr llvm::StringRef kIntrusiveRefCntPtrNames[] = {"IntrusiveRefCntPtr"};
constexpr llvm::StringRef kScopedRefptrNames[] = {"scoped_refptr"};
constexpr llvm::StringRef kRefPtrNames[] = {"RefPtr"};
constexpr llvm::StringRef kBoostIntrusivePtrNames[] = {"intrusive_ptr"};

// The registry of recognized refcounted types. To support a new one, add an
// entry here and a RefcountFamily case; cir-refcount-opt keys its per-family
// counters on the family.
const RefcountedFamily kRefcountedFamilies[] = {
    // std::shared_ptr (libstdc++ and libc++).
    {cir::RefcountFamily::SharedPtr, "shared_ptr", kSharedPtrDtorNames,
     kSharedPtrAccessorNames, /*requireSmartPointerOwner=*/true},
    // LLVM IntrusiveRefCntPtr.
    {cir::RefcountFamily::IntrusiveRefCntPtr, "IntrusiveRefCntPtr",
     kIntrusiveRefCntPtrNames, kIntrusiveRefCntPtrNames,
     /*requireSmartPointerOwner=*/false},
    // Chromium scoped_refptr.
    {cir::RefcountFamily::ScopedRefptr, "scoped_refptr", kScopedRefptrNames,
     kScopedRefptrNames, /*requireSmartPointerOwner=*/false},
    // Mozilla/WebKit RefPtr.
    {cir::RefcountFamily::RefPtr, "RefPtr", kRefPtrNames, kRefPtrNames,
     /*requireSmartPointerOwner=*/false},
    // Boost intrusive_ptr.
    {cir::RefcountFamily::IntrusivePtr, "intrusive_ptr",
     kBoostIntrusivePtrNames, kBoostIntrusivePtrNames,
     /*requireSmartPointerOwner=*/false},
};

// A retain/release runtime: functions that take and drop one reference on an
// object, recognized by name, by the header that declares them and by their
// signature. The RAII handles over a runtime are recognized by structure
// instead (handleFamily), so a new wrapper class needs no entry.
struct RetainReleaseRuntime {
  cir::RefcountFamily family;
  // Path suffix of the declaring header.
  llvm::StringRef header;
  llvm::ArrayRef<llvm::StringRef> retainNames;
  llvm::ArrayRef<llvm::StringRef> releaseNames;
};

// The registry of retain/release runtimes, empty for now. To support one, add
// an entry here; its family is RefcountFamily::RetainRelease.
const llvm::ArrayRef<RetainReleaseRuntime> kRetainReleaseRuntimes;

// Read-only accessors of a smart pointer that cannot let the pointee's
// storage escape and whose result does not depend on how many owners there
// are: they return the raw pointer or compare control blocks.
constexpr llvm::StringRef kObserverNames[] = {"get", "_M_get", "__get"};

// Members that observe the owners of an object: the number of owners
// (use_count, unique, expired), the identity of its owner group
// (owner_before), or that make a new owner or weak reference from it
// (shared_from_this, weak_from_this). A pass that removes a copy must keep it
// wherever one of these can run while the copy would have been alive.
constexpr llvm::StringRef kCountObserverNames[] = {
    "use_count", "_M_use_count", "_M_get_use_count", "unique",
    "expired",   "owner_before", "shared_from_this", "weak_from_this"};

// The same for intrusive reference counts, in any class: WebRTC's and
// Chromium's `HasOneRef()` (copy-on-write buffers, buffer pools), LLVM's
// `UseCount()`, and common spellings of a count getter.
constexpr llvm::StringRef kIntrusiveCountObserverNames[] = {
    "HasOneRef",   "HasAtLeastOneRef", "hasOneRef",   "UseCount",    "useCount",
    "getUseCount", "GetUseCount",      "getRefCount", "GetRefCount", "refCount",
    "RefCount",    "ref_count",        "use_count",   "unique"};

// std owning containers whose element-inserting members consume an element
// taken by value or by rvalue reference.
constexpr llvm::StringRef kOwningContainerClasses[] = {
    "vector",
    "deque",
    "list",
    "forward_list",
    "queue",
    "stack",
    "basic_string",
    // libc++ internal helper used by vector/deque growth paths.
    "__split_buffer",
};
constexpr llvm::StringRef kSinkMethodNames[] = {
    "push_back", "push_front", "emplace_back", "emplace_front", "emplace",
};

// STATISTICS ONLY: the containers and entry points the census names where a
// refcounted copy is passed, in any namespace. Nothing is elided because a
// name appears here.
constexpr llvm::StringRef kObservedContainerClasses[] = {
    // std / libc++ sequence + associative + string.
    "vector", "deque", "list", "forward_list", "queue", "stack",
    "priority_queue", "basic_string", "__split_buffer", "map", "set",
    "multimap", "multiset", "unordered_map", "unordered_set",
    "unordered_multimap", "unordered_multiset", "optional",
    // folly.
    "fbvector", "small_vector", "basic_fbstring", "sorted_vector_map",
    "sorted_vector_set", "IOBufQueue", "Optional",
    // abseil.
    "flat_hash_map", "flat_hash_set", "node_hash_map", "node_hash_set",
    "InlinedVector", "btree_map", "btree_set",
    // llvm.
    "SmallVector", "SmallVectorImpl", "DenseMap", "StringMap", "SetVector"};
// folly's F14 family (F14ValueMap, F14NodeMap, F14VectorMap, F14FastMap and
// the Set forms), matched by prefix so a new variant is not missed.
constexpr llvm::StringRef kObservedContainerPrefixes[] = {"F14"};
// Entry points that take ownership of an element on at least one overload;
// broader than kSinkMethodNames because this only classifies.
constexpr llvm::StringRef kObservedSinkMethods[] = {
    "push_back", "push_front",  "emplace_back",     "emplace_front", "emplace",
    "insert",    "push",        "emplace_hint",     "assign",        "append",
    "add",       "try_emplace", "insert_or_assign",
};

llvm::StringRef nameOf(const NamedDecl *decl) {
  return decl->getDeclName().isIdentifier() ? decl->getName()
                                            : llvm::StringRef();
}

// Declared in namespace std at any depth, as a `_ZNSt` mangled name is.
bool isWithinStd(const Decl *decl) {
  for (const DeclContext *dc = decl->getDeclContext(); dc; dc = dc->getParent())
    if (const auto *ns = dyn_cast<NamespaceDecl>(dc))
      if (ns->getParent()->getRedeclContext()->isTranslationUnit() &&
          ns->getName() == "std")
        return true;
  return false;
}

bool isSmartPointerOwner(const CXXRecordDecl *record) {
  if (!record->getDeclContext()->isStdNamespace())
    return false;
  llvm::StringRef name = nameOf(record);
  return name == "unique_ptr" || name == "shared_ptr";
}

// Copyable owning pointer-like: `operator->` or `operator*`, a user-declared
// destructor and a copy constructor. Almost always refcounted, since a
// copyable owner that is not would have to deep-copy. A superset of
// "refcounted"; it only feeds the census.
bool isCopyableOwningPointerLike(const CXXRecordDecl *record) {
  if (!record->hasDefinition())
    return false;
  record = record->getDefinition();
  if (!record->hasUserDeclaredDestructor())
    return false;
  if (!record->hasCopyConstructorWithConstParam() &&
      !record->hasUserDeclaredCopyConstructor())
    return false;
  return llvm::any_of(record->methods(), [](const CXXMethodDecl *method) {
    OverloadedOperatorKind op = method->getOverloadedOperator();
    return op == OO_Arrow || op == OO_Star;
  });
}

// Whether the member's body is `return E;` with an E that has no side effects,
// so the member can only read `*this`, even if it is not const. A handle may
// declare `explicit operator bool()` twice, const and not, and a non-const
// handle (such as a macro's temporary) calls the non-const one.
bool onlyReadsThis(const CXXMethodDecl *method) {
  const FunctionDecl *definition = nullptr;
  if (!method->hasBody(definition))
    return false;
  const auto *body = dyn_cast_or_null<CompoundStmt>(definition->getBody());
  if (!body || body->size() != 1)
    return false;
  const auto *ret = dyn_cast<ReturnStmt>(body->body_front());
  return ret && ret->getRetValue() &&
         !ret->getRetValue()->HasSideEffects(method->getASTContext());
}

// A member that only reads the pointer: unary operator* or operator->,
// operator bool, or a named observer. It is const, or its body only reads
// `*this`.
bool isObserver(const CXXMethodDecl *method) {
  if (method->isStatic() || (!method->isConst() && !onlyReadsThis(method)))
    return false;
  OverloadedOperatorKind op = method->getOverloadedOperator();
  if (op != OO_None)
    return (op == OO_Star || op == OO_Arrow) && method->getNumParams() == 0;
  // A conversion to bool, or to the raw pointer, which some handles use to
  // spell `get()`.
  if (const auto *conversion = dyn_cast<CXXConversionDecl>(method)) {
    QualType to = conversion->getConversionType();
    return (to->isBooleanType() || to->isPointerType()) &&
           method->getNumParams() == 0;
  }
  return llvm::is_contained(kObserverNames, nameOf(method));
}

// A member that observes the owners of an object (see kCountObserverNames),
// or a weak_ptr constructor, which registers a weak reference.
bool isCountObserver(const CXXMethodDecl *method) {
  if (method->isStatic())
    return false;
  if (isa<CXXConstructorDecl>(method)) {
    llvm::StringRef cls = nameOf(method->getParent());
    return cls == "weak_ptr" || cls == "__weak_ptr";
  }
  return llvm::is_contained(kCountObserverNames, nameOf(method));
}

// Whether the function is first declared in a file whose path ends with
// `header` at a path component boundary.
bool isDeclaredInHeader(const FunctionDecl *funcDecl, llvm::StringRef header) {
  const SourceManager &sm = funcDecl->getASTContext().getSourceManager();
  SourceLocation loc = sm.getFileLoc(funcDecl->getFirstDecl()->getLocation());
  if (loc.isInvalid())
    return false;
  llvm::StringRef file = sm.getFilename(loc);
  if (!file.consume_back(header))
    return false;
  return file.empty() || file.ends_with("/");
}

// The runtime whose retain or release function this is, setting `role`, or
// null: a free function of one pointer parameter that returns a pointer
// (retain) or nothing (release).
const RetainReleaseRuntime *matchRetainRelease(const FunctionDecl *funcDecl,
                                               cir::RefcountRole &role) {
  llvm::StringRef name = nameOf(funcDecl);
  if (name.empty() || isa<CXXMethodDecl>(funcDecl) ||
      funcDecl->getNumParams() != 1 ||
      !funcDecl->getParamDecl(0)->getType()->isPointerType())
    return nullptr;
  for (const RetainReleaseRuntime &runtime : kRetainReleaseRuntimes) {
    bool isRetain = llvm::is_contained(runtime.retainNames, name) &&
                    funcDecl->getReturnType()->isPointerType();
    bool isRelease = llvm::is_contained(runtime.releaseNames, name) &&
                     funcDecl->getReturnType()->isVoidType();
    if ((isRetain || isRelease) &&
        isDeclaredInHeader(funcDecl, runtime.header)) {
      role = isRetain ? cir::RefcountRole::Retain : cir::RefcountRole::Release;
      return &runtime;
    }
  }
  return nullptr;
}

// The role a function has in a retain/release runtime: Retain, Release or
// None.
cir::RefcountRole retainReleaseRole(const FunctionDecl *funcDecl) {
  auto role = cir::RefcountRole::None;
  matchRetainRelease(funcDecl, role);
  return role;
}

// The runtime whose release function the call resolves to or, in a template
// pattern, has among the candidates of its unresolved name; or null.
const RetainReleaseRuntime *callsRelease(const CallExpr *call) {
  llvm::SmallVector<const FunctionDecl *> callees;
  if (const FunctionDecl *callee = call->getDirectCallee())
    callees.push_back(callee);
  else if (const auto *lookup = dyn_cast<UnresolvedLookupExpr>(
               call->getCallee()->IgnoreParenImpCasts()))
    for (const NamedDecl *candidate : lookup->decls())
      if (const auto *func =
              dyn_cast<FunctionDecl>(candidate->getUnderlyingDecl()))
        callees.push_back(func);
  for (const FunctionDecl *callee : callees) {
    auto role = cir::RefcountRole::None;
    const RetainReleaseRuntime *runtime = matchRetainRelease(callee, role);
    if (runtime && role == cir::RefcountRole::Release)
      return runtime;
  }
  return nullptr;
}

// The definition to read a function's body from: its own or, for a template
// member not instantiated yet, its pattern's.
const FunctionDecl *definitionOf(const FunctionDecl *funcDecl) {
  const FunctionDecl *definition = nullptr;
  if (funcDecl->getBody(definition))
    return definition;
  if (const FunctionDecl *pattern = funcDecl->getTemplateInstantiationPattern())
    if (pattern->getBody(definition))
      return definition;
  return nullptr;
}

// The runtime whose release function the destructor calls unconditionally, as
// a statement of its body's outermost block, or null.
const RetainReleaseRuntime *
releasesUnconditionally(const CXXDestructorDecl *dtor) {
  const FunctionDecl *definition = definitionOf(dtor);
  const auto *body =
      definition ? dyn_cast<CompoundStmt>(definition->getBody()) : nullptr;
  if (!body)
    return nullptr;
  for (const Stmt *stmt : body->body())
    if (const auto *expr = dyn_cast<Expr>(stmt))
      if (const auto *call =
              dyn_cast<CallExpr>(expr->IgnoreImplicit()->IgnoreParens()))
        if (const RetainReleaseRuntime *runtime = callsRelease(call))
          return runtime;
  return nullptr;
}

// The constant arguments of a call, by parameter index: the bool or integer
// literals, the caller's own known flags passed through, and negations of
// either.
using FlagArgs = llvm::SmallVector<std::optional<bool>, 4>;
using KnownFlags = llvm::SmallDenseMap<const ParmVarDecl *, bool, 4>;

std::optional<bool> flagValue(const Expr *expr, const KnownFlags &flags) {
  if (!expr)
    return std::nullopt;
  expr = expr->IgnoreParenImpCasts();
  if (const auto *literal = dyn_cast<CXXBoolLiteralExpr>(expr))
    return literal->getValue();
  if (const auto *literal = dyn_cast<IntegerLiteral>(expr))
    return !literal->getValue().isZero();
  if (const auto *ref = dyn_cast<DeclRefExpr>(expr))
    if (const auto *param = dyn_cast<ParmVarDecl>(ref->getDecl()))
      if (auto it = flags.find(param); it != flags.end())
        return it->second;
  if (const auto *unary = dyn_cast<UnaryOperator>(expr))
    if (unary->getOpcode() == UO_LNot)
      if (std::optional<bool> value = flagValue(unary->getSubExpr(), flags))
        return !*value;
  return std::nullopt;
}

FlagArgs flagArgs(llvm::ArrayRef<const Expr *> args, const KnownFlags &flags) {
  FlagArgs values;
  for (const Expr *arg : args)
    values.push_back(flagValue(arg, flags));
  return values;
}

// Whether every use of the parameter in the function's body and member
// initializers reads its value, so a constant argument is its value
// throughout.
bool onlyReadsParam(llvm::ArrayRef<const Stmt *> roots,
                    const ParmVarDecl *param) {
  unsigned uses = 0, reads = 0;
  llvm::SmallVector<const Stmt *> worklist(roots);
  while (!worklist.empty()) {
    const Stmt *stmt = worklist.pop_back_val();
    if (!stmt)
      continue;
    if (const auto *ref = dyn_cast<DeclRefExpr>(stmt))
      uses += ref->getDecl() == param;
    if (const auto *cast = dyn_cast<ImplicitCastExpr>(stmt))
      if (cast->getCastKind() == CK_LValueToRValue)
        if (const auto *ref =
                dyn_cast<DeclRefExpr>(cast->getSubExpr()->IgnoreParens()))
          reads += ref->getDecl() == param;
    llvm::append_range(worklist, stmt->children());
  }
  return uses == reads;
}

// Whether running the function may call a retain/release runtime's `role`
// function (Retain or Release): a call or construction in its body or member
// initializers, or the destruction of a temporary or local there, may reach
// one, an indirect, virtual or unresolved callee, or a callee whose body
// cannot be read, within `depth` levels of callees. Builtins, trivial members,
// the runtime's other function and calls that do not return run none. A branch
// on a constant argument (`args`, by parameter index) only runs its taken side,
// so an adopt flag passed as a literal skips the retain it guards.
bool mayCallRuntime(const FunctionDecl *funcDecl, cir::RefcountRole role,
                    unsigned depth, const FlagArgs &args = {}) {
  if (funcDecl->isTrivial() || funcDecl->getBuiltinID() ||
      funcDecl->isNoReturn())
    return false;
  if (const auto *method = dyn_cast<CXXMethodDecl>(funcDecl))
    if (method->isVirtual() && !isa<CXXDestructorDecl>(method))
      return true;
  cir::RefcountRole own = retainReleaseRole(funcDecl);
  if (own != cir::RefcountRole::None)
    return own == role;
  const FunctionDecl *definition = definitionOf(funcDecl);
  if (!definition || depth == 0)
    return true;
  llvm::SmallVector<const Stmt *> roots = {definition->getBody()};
  if (const auto *ctor = dyn_cast<CXXConstructorDecl>(definition))
    for (const CXXCtorInitializer *init : ctor->inits())
      roots.push_back(init->getInit());
  KnownFlags flags;
  for (auto [index, value] : llvm::enumerate(args))
    if (value && index < definition->getNumParams() &&
        onlyReadsParam(roots, definition->getParamDecl(index)))
      flags[definition->getParamDecl(index)] = *value;

  auto mayDestroy = [&](QualType type) {
    const CXXRecordDecl *record = type->getAsCXXRecordDecl();
    if (!record || !record->hasDefinition() || record->hasTrivialDestructor())
      return false;
    const CXXDestructorDecl *dtor = record->getDestructor();
    return !dtor || mayCallRuntime(dtor, role, depth - 1);
  };
  llvm::SmallVector<const Stmt *> worklist(roots);
  while (!worklist.empty()) {
    const Stmt *stmt = worklist.pop_back_val();
    if (!stmt)
      continue;
    // A construction or a function name the pattern cannot resolve. A
    // dependent member access is a read unless called, and a call with no
    // resolvable callee is caught below.
    if (isa<CXXUnresolvedConstructExpr, UnresolvedLookupExpr>(stmt))
      return true;
    if (const auto *branch = dyn_cast<IfStmt>(stmt)) {
      if (std::optional<bool> taken = flagValue(branch->getCond(), flags);
          taken && !branch->getInit() && !branch->getConditionVariable()) {
        worklist.push_back(*taken ? branch->getThen() : branch->getElse());
        continue;
      }
    } else if (const auto *call = dyn_cast<CallExpr>(stmt)) {
      // In a template pattern a call on dependent arguments names an overload
      // set: it may call `role` if any candidate may.
      if (const auto *lookup = dyn_cast<UnresolvedLookupExpr>(
              call->getCallee()->IgnoreParenImpCasts())) {
        for (const NamedDecl *candidate : lookup->decls()) {
          candidate = candidate->getUnderlyingDecl();
          if (const auto *tmpl = dyn_cast<FunctionTemplateDecl>(candidate))
            candidate = tmpl->getTemplatedDecl();
          const auto *func = dyn_cast<FunctionDecl>(candidate);
          if (!func || mayCallRuntime(func, role, depth - 1))
            return true;
        }
        llvm::append_range(worklist, call->arguments());
        continue;
      }
      const FunctionDecl *callee = call->getDirectCallee();
      llvm::ArrayRef<const Expr *> callArgs(call->getArgs(),
                                            call->getNumArgs());
      // A member operator's first argument is its object, not a parameter.
      if (isa<CXXOperatorCallExpr>(call) &&
          isa_and_nonnull<CXXMethodDecl>(callee) &&
          !cast<CXXMethodDecl>(callee)->isStatic() && !callArgs.empty())
        callArgs = callArgs.drop_front();
      if (!callee ||
          mayCallRuntime(callee, role, depth - 1, flagArgs(callArgs, flags)))
        return true;
    } else if (const auto *construct = dyn_cast<CXXConstructExpr>(stmt)) {
      if (mayCallRuntime(
              construct->getConstructor(), role, depth - 1,
              flagArgs({construct->getArgs(), construct->getNumArgs()}, flags)))
        return true;
    } else if (const auto *bind = dyn_cast<CXXBindTemporaryExpr>(stmt)) {
      if (mayDestroy(bind->getType()))
        return true;
    } else if (const auto *declStmt = dyn_cast<DeclStmt>(stmt)) {
      for (const Decl *decl : declStmt->decls())
        if (const auto *var = dyn_cast<VarDecl>(decl))
          if (var->hasLocalStorage() && mayDestroy(var->getType()))
            return true;
    }
    llvm::append_range(worklist, stmt->children());
  }
  return false;
}

bool mayRetain(const FunctionDecl *funcDecl, unsigned depth) {
  return mayCallRuntime(funcDecl, cir::RefcountRole::Retain, depth);
}

using HandleCache = llvm::DenseMap<const CXXRecordDecl *, cir::RefcountFamily>;

cir::RefcountFamily handleFamily(const CXXRecordDecl *record,
                                 HandleCache &cache);

// See handleFamily.
cir::RefcountFamily computeHandleFamily(const CXXRecordDecl *record,
                                        HandleCache &cache) {
  if (record->isUnion() || record->isPolymorphic() || record->getNumVBases() ||
      record->isDependentType())
    return cir::RefcountFamily::None;
  const CXXDestructorDecl *dtor = record->getDestructor();
  if (!dtor || dtor->isDeleted())
    return cir::RefcountFamily::None;
  llvm::SmallVector<const FieldDecl *, 2> fields(record->fields());

  // The only member or the only base, when it is itself a handle and the
  // destructor is the compiler's, which destroys it.
  const CXXRecordDecl *inner = nullptr;
  if (fields.empty() && record->getNumBases() == 1)
    inner = record->bases_begin()->getType()->getAsCXXRecordDecl();
  else if (fields.size() == 1 && record->getNumBases() == 0)
    inner = fields.front()->getType()->getAsCXXRecordDecl();
  else
    return cir::RefcountFamily::None;
  if (inner) {
    cir::RefcountFamily family = handleFamily(inner, cache);
    if (family != cir::RefcountFamily::None)
      return dtor->isUserProvided() ? cir::RefcountFamily::None : family;
  }

  // A leaf: one member, a pointer or a pointer-sized trivially copyable
  // record, that the destructor releases.
  if (fields.size() != 1 || !dtor->isUserProvided())
    return cir::RefcountFamily::None;
  ASTContext &astContext = record->getASTContext();
  QualType type = fields.front()->getType();
  bool isPointerStorage =
      type->isPointerType() ||
      (type->isRecordType() && type.isTriviallyCopyableType(astContext) &&
       astContext.getTypeSize(type) ==
           astContext.getTypeSize(astContext.VoidPtrTy));
  if (!isPointerStorage)
    return cir::RefcountFamily::None;
  const RetainReleaseRuntime *runtime = releasesUnconditionally(dtor);
  return runtime ? runtime->family : cir::RefcountFamily::None;
}

// The retain/release runtime a record is a handle of, or None. A handle's whole
// state is one pointer -- its only member, or its only member or base when that
// is itself a handle -- and its destructor releases it: unconditionally, or by
// destroying that member or base.
cir::RefcountFamily handleFamily(const CXXRecordDecl *record,
                                 HandleCache &cache) {
  if (!record || !record->hasDefinition())
    return cir::RefcountFamily::None;
  record = record->getDefinition();
  // Seeded with None so a cycle through the members terminates.
  auto [it, inserted] = cache.try_emplace(record, cir::RefcountFamily::None);
  if (!inserted)
    return it->second;
  cir::RefcountFamily family = computeHandleFamily(record, cache);
  cache[record] = family;
  return family;
}

} // namespace

bool cir::isRefcountedOwnerClass(const CXXRecordDecl *record) {
  llvm::StringRef className = nameOf(record);
  return llvm::any_of(kRefcountedFamilies, [&](const RefcountedFamily &entry) {
    return className == entry.ownerClassName &&
           (!entry.requireSmartPointerOwner || isSmartPointerOwner(record));
  });
}

cir::RefcountedMemberAttr
CIRGenModule::getRefcountedMemberAttr(const FunctionDecl *funcDecl) {
  auto family = cir::RefcountFamily::None;
  auto role = cir::RefcountRole::None;
  auto census = cir::RefcountCensus::none;
  std::string label;

  if (isWithinStd(funcDecl))
    census = census | cir::RefcountCensus::std;

  if (const auto *method = dyn_cast<CXXMethodDecl>(funcDecl)) {
    const CXXRecordDecl *record = method->getParent();
    llvm::StringRef className = nameOf(record);
    llvm::StringRef methodName = nameOf(method);
    const auto *ctor = dyn_cast<CXXConstructorDecl>(method);
    bool isCopy =
        ctor && !ctor->isDefaultConstructor() && ctor->isCopyConstructor();
    bool isMove = ctor && !ctor->isDefaultConstructor() &&
                  !ctor->isCopyConstructor() && ctor->isMoveConstructor();

    // The family the class belongs to, and as which class.
    for (const RefcountedFamily &entry : kRefcountedFamilies) {
      auto ownerOk = [&](llvm::StringRef name) {
        return name != entry.ownerClassName ||
               !entry.requireSmartPointerOwner || isSmartPointerOwner(record);
      };
      bool isOwner = className == entry.ownerClassName && ownerOk(className);
      bool isDtorClass = llvm::is_contained(entry.dtorClassNames, className) &&
                         ownerOk(className);
      bool isAccessorClass =
          llvm::is_contained(entry.accessorClassNames, className) &&
          ownerOk(className);
      if (isOwner && isCopy)
        role = cir::RefcountRole::Copy;
      else if (isOwner && isMove)
        role = cir::RefcountRole::Move;
      else if (isOwner && method->isCopyAssignmentOperator())
        role = cir::RefcountRole::CopyAssign;
      else if (isOwner && method->isMoveAssignmentOperator())
        role = cir::RefcountRole::MoveAssign;
      else if (isDtorClass && isa<CXXDestructorDecl>(method))
        role = cir::RefcountRole::Destroy;
      else if (isAccessorClass && isObserver(method))
        role = cir::RefcountRole::Observer;
      else if (isAccessorClass && !ctor && isCountObserver(method))
        role = cir::RefcountRole::CountObserver;
      else
        continue;
      family = entry.family;
      break;
    }

    // A member of a retain/release handle. Every handle's destructor releases,
    // so its copy constructor retains once, and a move that neither retains
    // nor releases leaves the source empty. A member that returns a handle of
    // the family while running neither function hands it the reference it
    // takes out of `*this`: what it returns had to come from somewhere, and a
    // handle's destructor will release it.
    if (family == cir::RefcountFamily::None) {
      cir::RefcountFamily handle = handleFamily(record, retainReleaseHandles);
      constexpr unsigned kRetainSearchDepth = 6;
      auto isMoveOut = [&] {
        if (method->isStatic() || method->isConst() ||
            method->getNumParams() != 0 || isa<CXXConstructorDecl>(method) ||
            isa<CXXDestructorDecl>(method) ||
            !method->getType()->castAs<FunctionProtoType>()->isNothrow())
          return false;
        const CXXRecordDecl *result =
            method->getReturnType()->getAsCXXRecordDecl();
        return result && !method->getReturnType()->isReferenceType() &&
               handleFamily(result, retainReleaseHandles) == handle &&
               !mayCallRuntime(method, cir::RefcountRole::Retain,
                               kRetainSearchDepth) &&
               !mayCallRuntime(method, cir::RefcountRole::Release,
                               kRetainSearchDepth);
      };
      if (handle == cir::RefcountFamily::None)
        role = cir::RefcountRole::None;
      else if (isCopy)
        role = cir::RefcountRole::Copy;
      else if (isMove && !mayRetain(method, kRetainSearchDepth) &&
               !mayCallRuntime(method, cir::RefcountRole::Release,
                               kRetainSearchDepth))
        role = cir::RefcountRole::Move;
      else if (method->isCopyAssignmentOperator())
        role = cir::RefcountRole::CopyAssign;
      else if (method->isMoveAssignmentOperator() &&
               !mayRetain(method, kRetainSearchDepth))
        role = cir::RefcountRole::MoveAssign;
      else if (isa<CXXDestructorDecl>(method))
        role = cir::RefcountRole::Destroy;
      else if (isObserver(method))
        role = cir::RefcountRole::Observer;
      else if (isMoveOut())
        role = cir::RefcountRole::MoveOut;
      if (role != cir::RefcountRole::None)
        family = handle;
    }

    // An owner observer outside the families' classes, such as libc++'s
    // __shared_weak_count::use_count(), libstdc++'s
    // _Sp_counted_base::_M_get_use_count(), weak_ptr's constructors and
    // enable_shared_from_this's members.
    if (role == cir::RefcountRole::None && isWithinStd(record) &&
        isCountObserver(method))
      role = cir::RefcountRole::CountObserver;
    if (role == cir::RefcountRole::None && !method->isStatic() &&
        llvm::is_contained(kIntrusiveCountObserverNames, methodName))
      role = cir::RefcountRole::CountObserver;

    // std::basic_string's destructor only frees the string's own buffer.
    if (role == cir::RefcountRole::None && isa<CXXDestructorDecl>(method) &&
        className == "basic_string" && isWithinStd(record))
      role = cir::RefcountRole::PureDestroy;

    // A std owning container's element-inserting member.
    bool isOwningContainer =
        isWithinStd(record) &&
        llvm::is_contained(kOwningContainerClasses, className);
    bool isSinkMethod = llvm::is_contained(kSinkMethodNames, methodName);
    if (isOwningContainer)
      census = census | cir::RefcountCensus::owning_container;
    if (isSinkMethod)
      census = census | cir::RefcountCensus::sink_method;
    // It consumes the element unless it takes it by lvalue reference.
    if (role == cir::RefcountRole::None && isOwningContainer && isSinkMethod &&
        method->getNumParams() >= 1 &&
        !method->getParamDecl(0)->getType()->isLValueReferenceType())
      role = cir::RefcountRole::ConsumeSink;

    // Census only.
    if (llvm::is_contained(kObservedSinkMethods, methodName) &&
        (llvm::is_contained(kObservedContainerClasses, className) ||
         llvm::any_of(kObservedContainerPrefixes, [&](llvm::StringRef p) {
           return className.starts_with(p);
         }))) {
      census = census | cir::RefcountCensus::container_entry;
      label = (className + "::" + methodName).str();
    }
    if (isCopy && role != cir::RefcountRole::Copy &&
        isCopyableOwningPointerLike(record)) {
      census = census | cir::RefcountCensus::unregistered_pointer_like;
      label = className.str();
    }
  }

  // A retain/release runtime's retain or release function.
  if (family == cir::RefcountFamily::None && role == cir::RefcountRole::None)
    if (const RetainReleaseRuntime *runtime =
            matchRetainRelease(funcDecl, role))
      family = runtime->family;

  // A replaceable global operator delete only returns memory.
  if (role == cir::RefcountRole::None &&
      funcDecl->isReplaceableGlobalAllocationFunction() &&
      (funcDecl->getOverloadedOperator() == OO_Delete ||
       funcDecl->getOverloadedOperator() == OO_Array_Delete))
    role = cir::RefcountRole::Deallocate;

  if (family == cir::RefcountFamily::None && role == cir::RefcountRole::None &&
      census == cir::RefcountCensus::none)
    return {};
  mlir::MLIRContext *context = &getMLIRContext();
  return cir::RefcountedMemberAttr::get(
      context, family, role, census,
      label.empty() ? mlir::StringAttr()
                    : mlir::StringAttr::get(context, label));
}

//===----------------------------------------------------------------------===//
// cir.keeps_no_address: special members trusted without their bodies
//===----------------------------------------------------------------------===//
//
// The points-to analysis treats a constructor or assignment that may keep the
// address of the object or of an argument, such as a copy's source, as a call
// that lets it escape. It reads the body when the module has it; this
// attribute is the library role it trusts whether or not it does. Without the
// AST the analysis cannot see a class template's arguments, so the decision is
// made here:
// - Trusted outright: the std exception hierarchy and std::exception_ptr,
//   from the library's own files (an explicit or partial specialization a
//   program writes is not the library).
// - Trusted when every type argument is trusted: a std class template
//   defined by the library, the libc++ internals included. A scalar, enum,
//   pointer, reference or member pointer argument is trusted, and so is a
//   trusted class. A smart pointer holds its first argument by pointer, so
//   that argument is not checked.
// - Never trusted: a type-erasing wrapper (std::function, std::any,
//   std::packaged_task), whose erased callable's copy is user code, and
//   anything else.

namespace {
constexpr llvm::StringRef kStdTypeErasing[] = {"function",
                                               "__value_func",
                                               "__func",
                                               "__base",
                                               "__policy_func",
                                               "any",
                                               "packaged_task",
                                               "__packaged_task_function",
                                               "__packaged_task_base",
                                               "move_only_function",
                                               "copyable_function",
                                               "function_ref"};
// Templates that hold their first type argument by pointer.
constexpr llvm::StringRef kStdPointerLike[] = {
    "shared_ptr", "weak_ptr",       "unique_ptr",  "__shared_ptr",
    "__weak_ptr", "default_delete", "observer_ptr"};

bool derivesFromStdException(const CXXRecordDecl *rd) {
  bool derived = false;
  if (rd->hasDefinition())
    rd->forallBases([&](const CXXRecordDecl *base) {
      if (base->isInStdNamespace() && base->getName() == "exception")
        derived = true;
      return true;
    });
  return derived;
}

bool isStdException(const CXXRecordDecl *rd) {
  return rd->getName() == "exception" || rd->getName() == "exception_ptr" ||
         derivesFromStdException(rd);
}
} // namespace

bool CIRGenModule::copyKeepsNoSource(const CXXRecordDecl *rd, unsigned depth) {
  if (!rd || depth > 16)
    return false;
  rd = rd->getCanonicalDecl();
  if (auto it = copyKeepsNoSourceCache.find(rd);
      it != copyKeepsNoSourceCache.end())
    return it->second;
  // Recursion proves nothing.
  copyKeepsNoSourceCache[rd] = false;
  bool trusted = computeCopyKeepsNoSource(rd, depth);
  copyKeepsNoSourceCache[rd] = trusted;
  return trusted;
}

namespace {
enum class LibraryFile : unsigned char { None, LibCxx };
} // namespace
using LibraryRoots = CIRGenLibraryRoots;
// The library a location's file belongs to, read from the file's real path,
// resolved with `llvm::sys::fs::real_path` so that line markers, `#line`,
// symlinks, header maps, precompiled headers and modules do not change it,
// and compared with fixed roots. libc++ is the directory of the one
// `__config` this compile opened that defines `_LIBCPP_VERSION`: the include
// directory the driver resolved. With a virtual file system overlay, which can
// make any file look like a library file, there is no role at all. A file whose
// real path cannot be resolved has no library.
static bool isUnderDirectory(llvm::StringRef path, llvm::StringRef dir) {
  return !dir.empty() && path.size() > dir.size() && path.starts_with(dir) &&
         llvm::sys::path::is_separator(path[dir.size()]);
}
static std::string realPathOf(const clang::FileManager &fm,
                              llvm::StringRef name) {
  llvm::SmallString<256> path(name);
  fm.makeAbsolutePath(path);
  llvm::SmallString<256> real;
  if (llvm::sys::fs::real_path(path, real))
    return {};
  return real.str().str();
}
static bool usesFileSystemOverlay(const clang::FileManager &fm) {
  bool overlay = false;
  fm.getVirtualFileSystem().visit([&](llvm::vfs::FileSystem &fs) {
    if (llvm::isa<llvm::vfs::RedirectingFileSystem>(fs))
      overlay = true;
  });
  return overlay;
}
static bool definesLibcxxVersion(const std::string &real) {
  auto buffer = llvm::MemoryBuffer::getFile(real);
  if (!buffer)
    return false;
  static const llvm::Regex define("^[ \t]*#[ \t]*define[ \t]+"
                                  "_LIBCPP_VERSION[ \t]",
                                  llvm::Regex::Newline);
  return define.match((*buffer)->getBuffer());
}
static std::string libcxxIncludeRoot(const clang::SourceManager &sm) {
  const clang::FileManager &fm = sm.getFileManager();
  llvm::SmallVector<std::string, 2> roots;
  for (auto it = sm.fileinfo_begin(), end = sm.fileinfo_end(); it != end;
       ++it) {
    clang::FileEntryRef ref = it->first;
    if (llvm::sys::path::filename(ref.getName()) != "__config")
      continue;
    std::string real = realPathOf(fm, ref.getName());
    if (real.empty())
      return {};
    if (!definesLibcxxVersion(real))
      continue;
    std::string dir = llvm::sys::path::parent_path(real).str();
    if (!llvm::is_contained(roots, dir))
      roots.push_back(dir);
  }
  return roots.size() == 1 ? roots.front() : std::string();
}
static LibraryFile classifyLibraryFile(const LibraryRoots &roots,
                                       llvm::StringRef real) {
  if (real.empty())
    return LibraryFile::None;
  if (isUnderDirectory(real, roots.libcxx))
    return LibraryFile::LibCxx;
  return LibraryFile::None;
}
// The libc++ root is looked for again whenever the compile has opened more
// files; each file's answer is kept until the roots change.
static LibraryFile libraryFileOf(LibraryRoots &roots,
                                 const clang::SourceManager &sm,
                                 clang::SourceLocation loc) {
  if (loc.isInvalid())
    return LibraryFile::None;
  const clang::FileManager &fm = sm.getFileManager();
  if (!roots.overlayChecked) {
    roots.overlay = usesFileSystemOverlay(fm);
    roots.overlayChecked = true;
  }
  if (roots.overlay)
    return LibraryFile::None;
  unsigned files = fm.getNumUniqueRealFiles();
  if (files != roots.filesSeen) {
    roots.filesSeen = files;
    std::string libcxx = libcxxIncludeRoot(sm);
    if (libcxx != roots.libcxx) {
      roots.libcxx = std::move(libcxx);
      roots.files.clear();
    }
  }
  clang::FileID id = sm.getFileID(sm.getExpansionLoc(loc));
  if (auto it = roots.files.find(id.getHashValue()); it != roots.files.end())
    return static_cast<LibraryFile>(it->second);
  clang::OptionalFileEntryRef entry = sm.getFileEntryRefForID(id);
  LibraryFile result =
      entry ? classifyLibraryFile(roots, realPathOf(fm, entry->getName()))
            : LibraryFile::None;
  roots.files[id.getHashValue()] = static_cast<unsigned char>(result);
  return result;
}

bool CIRGenModule::isDeclaredInLibrary(const Decl *d) {
  return d && libraryFileOf(libraryRoots, getASTContext().getSourceManager(),
                            d->getLocation()) != LibraryFile::None;
}

bool CIRGenModule::computeCopyKeepsNoSource(const CXXRecordDecl *rd,
                                            unsigned depth) {
  llvm::StringRef name = rd->getName();
  const auto *spec = dyn_cast<ClassTemplateSpecializationDecl>(rd);

  auto trustedType = [&](QualType t, auto &self) -> bool {
    t = t.getCanonicalType();
    if (t->isReferenceType() || t->isPointerType() ||
        t->isMemberPointerType() || t->isNullPtrType() || t->isEnumeralType() ||
        t->isBuiltinType() || t->isFunctionType() || t->isVectorType())
      return true;
    if (const auto *array = dyn_cast<ArrayType>(t.getTypePtr()))
      return self(array->getElementType(), self);
    if (const CXXRecordDecl *arg = t->getAsCXXRecordDecl())
      return copyKeepsNoSource(arg, depth + 1);
    return false;
  };
  // Every type argument trusted; the first one skipped for a template that
  // holds it by pointer.
  auto argumentsTrusted = [&](bool skipFirst) {
    const TemplateArgumentList &args = spec->getTemplateArgs();
    llvm::SmallVector<TemplateArgument, 8> flat;
    for (const TemplateArgument &arg : args.asArray()) {
      if (arg.getKind() == TemplateArgument::Pack)
        llvm::append_range(flat, arg.pack_elements());
      else
        flat.push_back(arg);
    }
    for (unsigned i = 0; i < flat.size(); ++i) {
      if (i == 0 && skipFirst)
        continue;
      if (flat[i].getKind() == TemplateArgument::Type &&
          !trustedType(flat[i].getAsType(), trustedType))
        return false;
    }
    return true;
  };
  // Where the class's code comes from: an explicit specialization's own
  // declaration, else the partial specialization or primary template it is
  // instantiated from, else the class's definition. A specialization or a
  // class written outside the library is user code.
  const CXXRecordDecl *def = rd->getDefinition();
  if (!def)
    return false;
  SourceLocation pattern = def->getLocation();
  if (spec && spec->getSpecializationKind() != TSK_ExplicitSpecialization) {
    auto from = spec->getSpecializedTemplateOrPartial();
    if (auto *partial =
            from.dyn_cast<ClassTemplatePartialSpecializationDecl *>())
      pattern = partial->getLocation();
    else if (auto *primary = from.dyn_cast<ClassTemplateDecl *>())
      pattern = primary->getTemplatedDecl()->getLocation();
  }
  LibraryFile library =
      libraryFileOf(libraryRoots, getASTContext().getSourceManager(), pattern);

  if (rd->isInStdNamespace()) {
    if (library != LibraryFile::LibCxx)
      return false;
    if (!spec)
      return isStdException(rd);
    if (llvm::is_contained(kStdTypeErasing, name))
      return false;
    return argumentsTrusted(llvm::is_contained(kStdPointerLike, name));
  }
  return false;
}
