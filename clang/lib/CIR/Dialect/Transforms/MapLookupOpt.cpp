//===- MapLookupOpt.cpp - Fuse dominated map contains/count + at/[] -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Opt-in module pass (`--cir-map-lookup-opt`, off by default) that fuses
// dominated double lookups on vetted unique-key associative containers
// (`folly::F14{Fast,Value,Node,Vector}{Map,Set}` via `F14Basic{Map,Set}`,
// `std::unordered_map`, `std::map`, `std::unordered_set`, and `std::set`):
//
//   if (m.contains(k)) { ... m.at(k) / m[k] ... }
//   if (!m.contains(k)) return ...; ... m.at(k) / m[k]
//   if (m.count(k) != 0) { ... m.at(k) / m[k] ... }
//   if (m.find(k) != m.end()) { ... m.at(k) / m[k] ... }
//   if (m.find(k) == m.end()) return ...; ... m.at(k) / m[k]
//   if (m.contains(k) / m.count(k) / m.find(k) != m.end()) { m.erase(k); ... }
//
// Lookup fusions replace the double lookup with a single `find(k)` + iterator
// reuse (`Policy::make{,Const}Iter` + `operator->()->second` on F14, or
// verified single-pointer iterator extraction on `std::{unordered_,}map`) when
// no intervening mutation or aliasing store occurs. Conditional-erase fusions
// hoist `m.erase(k)` to the guard site and test its `size_type` return value
// against zero across vetted `std::{unordered_,}{map,set}` and
// `folly::F14Basic{Map,Set}`.
//
// All helper callees and field/base offsets are extracted and type-checked
// directly from the module's own instantiated CIR functions; pure stateless
// hasher/equalizer/allocator vetting is delegated to `FollyModel` (for F14)
// and exact stdlib template/namespace vetting (rejecting `std::__debug`).
//
//===----------------------------------------------------------------------===//

#include "LibraryVetting.h"
#include "PassDetail.h"
#include "StdHelpers.h"
#include "StdLibraryModel.h"
#include "StdQueries.h"

#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Pass/Pass.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"

#include <optional>

using namespace mlir;
using namespace cir::stdlib;

namespace mlir {
#define GEN_PASS_DEF_MAPLOOKUPOPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

const LibraryModel *findFollyModel(std::unique_ptr<LibraryModel> &ownedOut) {
  for (const LibraryModel *m : getLibraryModels())
    if (m && m->id() == "folly")
      return m;
  struct DummyRegistrar final : FamilyRegistrar {
    uint16_t next = static_cast<uint16_t>(StdFamily::Last) + 1;
    StdFamily add(llvm::StringRef, StdKind) override {
      return static_cast<StdFamily>(next++);
    }
  } reg;
  ownedOut = createFollyModel();
  ownedOut->registerFamilies(reg);
  return ownedOut.get();
}

bool isF14BasicMapRecord(const clang::CXXRecordDecl *rd) {
  return cir::stdlib::isPrimaryClassTemplateInstInNamespace(
      rd, {"folly", "f14", "detail"}, "F14BasicMap");
}

bool isF14BasicSetRecord(const clang::CXXRecordDecl *rd) {
  return cir::stdlib::isPrimaryClassTemplateInstInNamespace(
      rd, {"folly", "f14", "detail"}, "F14BasicSet");
}

bool isF14VectorImplRecord(const clang::CXXRecordDecl *rd) {
  return cir::stdlib::isPrimaryClassTemplateInstInNamespace(
             rd, {"folly", "f14", "detail"}, "F14VectorMapImpl") ||
         cir::stdlib::isPrimaryClassTemplateInstInNamespace(
             rd, {"folly", "f14", "detail"}, "F14VectorSetImpl");
}

bool isInFollyF14DetailNamespace(const clang::Decl *d) {
  return cir::stdlib::isInExactTopLevelNamespace(d, {"folly", "f14", "detail"});
}

bool isVettedFollyIterClassOp(const clang::FunctionDecl *fd,
                              const clang::CXXRecordDecl *iterRD) {
  return cir::stdlib::isVettedFollyIterClassOp(fd, iterRD);
}

bool isInStdOrInlineStdNamespace(const clang::DeclContext *dc) {
  dc = dc ? dc->getRedeclContext() : nullptr;
  while (auto *ns = llvm::dyn_cast_or_null<clang::NamespaceDecl>(dc)) {
    if (ns->isInline()) {
      // Allow only known standard-library ABI inline namespaces (explicitly
      // rejecting debug/profile containers such as `std::__debug`).
      if (!ns->getIdentifier())
        return false;
      llvm::StringRef inNm = ns->getName();
      if (inNm != "__1" && inNm != "__ndk1" && inNm != "__cxx11")
        return false;
      dc = ns->getParent()->getRedeclContext();
      continue;
    }
    return ns->isStdNamespace();
  }
  return false;
}

/// True when `dc` is nested inside namespace `std` (through any enclosing
/// record declarations or internal stdlib sub-namespaces such as
/// `std::__detail`, `std::__1`, `std::__ndk1`).
bool isInsideStdNamespace(const clang::DeclContext *dc) {
  for (dc = dc ? dc->getRedeclContext() : nullptr; dc;
       dc = dc->getParent() ? dc->getParent()->getRedeclContext() : nullptr) {
    if (auto *ns = llvm::dyn_cast<clang::NamespaceDecl>(dc))
      if (ns->isStdNamespace())
        return true;
  }
  return false;
}

const clang::ClassTemplateSpecializationDecl *
primaryStdSpec(clang::QualType qt, llvm::StringRef name,
               bool allowStdExplicitSpec = false) {
  if (qt.isNull())
    return nullptr;
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(
          qt->getAsCXXRecordDecl());
  if (!spec || !spec->getIdentifier() || spec->getName() != name ||
      !isInStdOrInlineStdNamespace(spec->getDeclContext()))
    return nullptr;
  if (!allowStdExplicitSpec) {
    if (spec->isExplicitSpecialization() ||
        !spec->getSpecializedTemplateOrPartial()
             .is<clang::ClassTemplateDecl *>())
      return nullptr;
  }
  return spec;
}

bool isStdPairOfConstKeyVal(clang::QualType qt, clang::QualType keyTy,
                            clang::QualType valTy, clang::ASTContext &ast) {
  const auto *pairSpec = primaryStdSpec(qt, "pair");
  if (!pairSpec)
    return false;
  const auto &args = pairSpec->getTemplateArgs();
  if (args.size() != 2 || args[0].getKind() != clang::TemplateArgument::Type ||
      args[1].getKind() != clang::TemplateArgument::Type)
    return false;
  clang::QualType a0 = args[0].getAsType();
  clang::QualType a1 = args[1].getAsType();
  return a0.isConstQualified() && ast.hasSameUnqualifiedType(a0, keyTy) &&
         ast.hasSameType(a1.getCanonicalType(), valTy.getCanonicalType());
}

bool isStdUnaryTraitOf(clang::QualType qt, llvm::StringRef name,
                       clang::QualType argTy, clang::ASTContext &ast,
                       bool allowStdExplicitSpec = false) {
  const auto *spec = primaryStdSpec(qt, name, allowStdExplicitSpec);
  if (!spec)
    return false;
  const auto &args = spec->getTemplateArgs();
  return args.size() == 1 &&
         args[0].getKind() == clang::TemplateArgument::Type &&
         ast.hasSameType(args[0].getAsType().getCanonicalType(),
                         argTy.getCanonicalType());
}

bool isVettedStdStringOrViewKey(clang::QualType qt, clang::ASTContext &ast) {
  const auto *strSpec = primaryStdSpec(qt, "basic_string");
  if (!strSpec && !qt.isNull()) {
    if (const auto *rd = qt->getAsCXXRecordDecl();
        cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            rd, {"std", "__cxx11"}, "basic_string"))
      strSpec = llvm::cast<clang::ClassTemplateSpecializationDecl>(rd);
  }
  if (strSpec) {
    const auto &args = strSpec->getTemplateArgs();
    if (args.size() != 3 ||
        args[0].getKind() != clang::TemplateArgument::Type ||
        args[1].getKind() != clang::TemplateArgument::Type ||
        args[2].getKind() != clang::TemplateArgument::Type)
      return false;
    clang::QualType chTy = args[0].getAsType();
    if (!chTy->isCharType())
      return false;
    return isStdUnaryTraitOf(args[1].getAsType(), "char_traits", chTy, ast,
                             /*allowStdExplicitSpec=*/true) &&
           isStdUnaryTraitOf(args[2].getAsType(), "allocator", chTy, ast);
  }
  if (const auto *svSpec = primaryStdSpec(qt, "basic_string_view")) {
    const auto &args = svSpec->getTemplateArgs();
    if (args.size() != 2 ||
        args[0].getKind() != clang::TemplateArgument::Type ||
        args[1].getKind() != clang::TemplateArgument::Type)
      return false;
    clang::QualType chTy = args[0].getAsType();
    if (!chTy->isCharType())
      return false;
    return isStdUnaryTraitOf(args[1].getAsType(), "char_traits", chTy, ast,
                             /*allowStdExplicitSpec=*/true);
  }
  return false;
}

bool isVettedStdMapKey(clang::QualType kTy, clang::ASTContext &ast) {
  if (kTy->isIntegralType(ast) || kTy->isEnumeralType())
    return true;
  return isVettedStdStringOrViewKey(kTy, ast);
}

/// True when `rd` is a primary `std::unordered_map<K, V, std::hash<K>,
/// std::equal_to<K>, std::allocator<std::pair<const K, V>>>` or
/// `std::map<K, V, std::less<K>, std::allocator<std::pair<const K, V>>>`
/// with a pure builtin integral, `std::string`, or `std::string_view` key `K`
/// (guaranteeing stateless, side-effect-free hashing and comparison with zero
/// user code; C++ `[namespace.std]/2` prohibits user specializations of
/// `std::hash` on fundamental and standard library types).
bool isVettedStdMapRecord(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !spec->getIdentifier() ||
      !isInStdOrInlineStdNamespace(spec->getDeclContext()) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  llvm::StringRef name = spec->getName();
  const auto &args = spec->getTemplateArgs();
  clang::ASTContext &ast = rd->getASTContext();
  if (name == "unordered_map") {
    if (args.size() != 5)
      return false;
    for (unsigned i = 0; i < 5; ++i)
      if (args[i].getKind() != clang::TemplateArgument::Type)
        return false;
    clang::QualType kTy = args[0].getAsType();
    clang::QualType vTy = args[1].getAsType();
    if (!isVettedStdMapKey(kTy, ast))
      return false;
    // Standard library provides explicit specializations of `std::hash<T>`
    // for builtin integral types, `std::string`, and `std::string_view`; user
    // specializations on non-program-defined types are UB per
    // `[namespace.std]/2`.
    bool isEnum = kTy->isEnumeralType();
    if (!isStdUnaryTraitOf(args[2].getAsType(), "hash", kTy, ast,
                           /*allowStdExplicitSpec=*/!isEnum) ||
        !isStdUnaryTraitOf(args[3].getAsType(), "equal_to", kTy, ast))
      return false;
    if (isEnum && !cir::stdlib::isStatelessEnumComparison(
                      kTy, args[3].getAsType(), ast, clang::OO_EqualEqual))
      return false;
    const auto *allocSpec = primaryStdSpec(args[4].getAsType(), "allocator");
    if (!allocSpec || allocSpec->getTemplateArgs().size() != 1 ||
        allocSpec->getTemplateArgs()[0].getKind() !=
            clang::TemplateArgument::Type)
      return false;
    return isStdPairOfConstKeyVal(allocSpec->getTemplateArgs()[0].getAsType(),
                                  kTy, vTy, ast);
  }
  if (name == "map") {
    if (args.size() != 4)
      return false;
    for (unsigned i = 0; i < 4; ++i)
      if (args[i].getKind() != clang::TemplateArgument::Type)
        return false;
    clang::QualType kTy = args[0].getAsType();
    clang::QualType vTy = args[1].getAsType();
    if (!isVettedStdMapKey(kTy, ast))
      return false;
    if (!isStdUnaryTraitOf(args[2].getAsType(), "less", kTy, ast))
      return false;
    if (kTy->isEnumeralType() &&
        !cir::stdlib::isStatelessEnumComparison(kTy, args[2].getAsType(), ast,
                                                clang::OO_Less))
      return false;
    const auto *allocSpec = primaryStdSpec(args[3].getAsType(), "allocator");
    if (!allocSpec || allocSpec->getTemplateArgs().size() != 1 ||
        allocSpec->getTemplateArgs()[0].getKind() !=
            clang::TemplateArgument::Type)
      return false;
    return isStdPairOfConstKeyVal(allocSpec->getTemplateArgs()[0].getAsType(),
                                  kTy, vTy, ast);
  }
  return false;
}

/// True when `rd` is a primary `std::unordered_set<K, std::hash<K>,
/// std::equal_to<K>, std::allocator<K>>` or `std::set<K, std::less<K>,
/// std::allocator<K>>` with a vetted pure key `K` (strictly excluding
/// `multiset`, `unordered_multiset`, and `std::__debug`).
bool isVettedStdSetRecord(const clang::CXXRecordDecl *rd) {
  auto *spec =
      llvm::dyn_cast_if_present<clang::ClassTemplateSpecializationDecl>(rd);
  if (!spec || !spec->getIdentifier() ||
      !isInStdOrInlineStdNamespace(spec->getDeclContext()) ||
      spec->isExplicitSpecialization() ||
      !spec->getSpecializedTemplateOrPartial().is<clang::ClassTemplateDecl *>())
    return false;
  llvm::StringRef name = spec->getName();
  const auto &args = spec->getTemplateArgs();
  clang::ASTContext &ast = rd->getASTContext();
  if (name == "unordered_set") {
    if (args.size() != 4)
      return false;
    for (unsigned i = 0; i < 4; ++i)
      if (args[i].getKind() != clang::TemplateArgument::Type)
        return false;
    clang::QualType kTy = args[0].getAsType();
    if (!isVettedStdMapKey(kTy, ast))
      return false;
    return isStdUnaryTraitOf(args[1].getAsType(), "hash", kTy, ast,
                             /*allowStdExplicitSpec=*/true) &&
           isStdUnaryTraitOf(args[2].getAsType(), "equal_to", kTy, ast) &&
           isStdUnaryTraitOf(args[3].getAsType(), "allocator", kTy, ast);
  }
  if (name == "set") {
    if (args.size() != 3)
      return false;
    for (unsigned i = 0; i < 3; ++i)
      if (args[i].getKind() != clang::TemplateArgument::Type)
        return false;
    clang::QualType kTy = args[0].getAsType();
    if (!isVettedStdMapKey(kTy, ast))
      return false;
    return isStdUnaryTraitOf(args[1].getAsType(), "less", kTy, ast) &&
           isStdUnaryTraitOf(args[2].getAsType(), "allocator", kTy, ast);
  }
  return false;
}

bool isVettedUniqueAssocRecord(const clang::CXXRecordDecl *rd, bool hasFolly) {
  return isVettedStdMapRecord(rd) || isVettedStdSetRecord(rd) ||
         (hasFolly && (isF14BasicMapRecord(rd) || isF14BasicSetRecord(rd)));
}

struct CondEraseGuardInfo {
  const clang::CXXRecordDecl *record = nullptr;
  clang::QualType keyParamTy;
  bool isCount = false;
};

struct CondEraseFnInfo {
  const clang::CXXRecordDecl *record = nullptr;
  clang::QualType keyParamTy;
  bool isSetInsert = false;
};

/// Strict whitelist of pure ops allowed between a `contains`/`count` guard and
/// an immediately conditional `erase(k)` (never crossing calls, stores,
/// volatile/atomic ops, region ops, TLS dynamic init, or non-local memory
/// loads).
bool isSingleStoreUnescapedSlot(cir::AllocaOp slot, Value *storedValOut);
bool isUnescapedScalarSlot(cir::AllocaOp slot);

bool isCondErasePureOp(Operation *op) {
  if (op->getNumRegions() != 0)
    return false;
  if (cir::isDebugOp(op))
    return true;
  if (isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp, cir::BinOp,
          cir::CmpOp, cir::SelectOp, cir::ExpectOp, cir::GetMemberOp,
          cir::BaseClassAddrOp, cir::DerivedClassAddrOp, cir::PtrStrideOp,
          cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
    return true;
  if (auto gg = dyn_cast<cir::GetGlobalOp>(op))
    return !gg.getTls();
  if (auto ld = dyn_cast<cir::LoadOp>(op)) {
    if (ld.getIsVolatile() || ld.getMemOrder())
      return false;
    // Allow loading solely from an UNESCAPED local `cir.alloca` (e.g. local
    // reference/pointer parameter slot holding `&m` or `&k`), never reading
    // heap/container state or any escaped local whose value a destructor `~V()`
    // inside `erase(k)` could mutate.
    auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
    return slot && (isSingleStoreUnescapedSlot(slot, nullptr) ||
                    isUnescapedScalarSlot(slot));
  }
  return false;
}

/// Matches a DIRECT (non-conjunction, non-disjunction) guard condition built
/// solely from one `contains(k)` / `count(k)` call in `guardCalls`. Sets
/// `negated` to true when the condition holds iff the key is ABSENT.
cir::CallOp matchDirectCondEraseGuard(
    Value cond, const DenseMap<Operation *, CondEraseGuardInfo> &guardCalls,
    bool &negated, unsigned depth = 0) {
  if (depth > 4 || !cond)
    return {};
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>())
    return matchDirectCondEraseGuard(ex.getVal(), guardCalls, negated,
                                     depth + 1);
  if (auto un = cond.getDefiningOp<cir::UnaryOp>();
      un && un.getKind() == cir::UnaryOpKind::Not) {
    if (cir::CallOp c = matchDirectCondEraseGuard(un.getInput(), guardCalls,
                                                  negated, depth + 1)) {
      negated = !negated;
      return c;
    }
    return {};
  }
  if (auto call = cond.getDefiningOp<cir::CallOp>()) {
    auto it = guardCalls.find(call);
    if (it != guardCalls.end() && !it->second.isCount)
      return call;
    return {};
  }
  if (auto castOp = cond.getDefiningOp<cir::CastOp>();
      castOp && castOp.getKind() == cir::CastKind::int_to_bool) {
    if (auto call = castOp.getSrc().getDefiningOp<cir::CallOp>()) {
      auto it = guardCalls.find(call);
      if (it != guardCalls.end() && it->second.isCount)
        return call;
    }
    return {};
  }
  if (auto cmp = cond.getDefiningOp<cir::CmpOp>()) {
    auto tryMatch = [&](Value callSide, Value constSide,
                        cir::CmpOpKind k) -> cir::CallOp {
      auto call = callSide.getDefiningOp<cir::CallOp>();
      if (!call)
        return {};
      auto it = guardCalls.find(call);
      if (it == guardCalls.end() || !it->second.isCount)
        return {};
      auto c = constSide.getDefiningOp<cir::ConstantOp>();
      auto ia = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
      if (!ia)
        return {};
      int64_t val = ia.getValue().getSExtValue();
      if ((k == cir::CmpOpKind::ne && val == 0) ||
          (k == cir::CmpOpKind::gt && val == 0) ||
          (k == cir::CmpOpKind::ge && val == 1) ||
          (k == cir::CmpOpKind::eq && val == 1))
        return call;
      if ((k == cir::CmpOpKind::eq && val == 0) ||
          (k == cir::CmpOpKind::le && val == 0) ||
          (k == cir::CmpOpKind::lt && val == 1)) {
        negated = !negated;
        return call;
      }
      return {};
    };
    auto flip = [](cir::CmpOpKind k) {
      switch (k) {
      case cir::CmpOpKind::lt:
        return cir::CmpOpKind::gt;
      case cir::CmpOpKind::le:
        return cir::CmpOpKind::ge;
      case cir::CmpOpKind::gt:
        return cir::CmpOpKind::lt;
      case cir::CmpOpKind::ge:
        return cir::CmpOpKind::le;
      default:
        return k;
      }
    };
    if (cir::CallOp c = tryMatch(cmp.getLhs(), cmp.getRhs(), cmp.getKind()))
      return c;
    return tryMatch(cmp.getRhs(), cmp.getLhs(), flip(cmp.getKind()));
  }
  return {};
}

/// True when `derived` equals `base` or begins with `base` as a chain of
/// offset-0 non-union single-base fields (up to depth 4, e.g. libc++
/// `__tree_node -> __tree_node_base -> __tree_end_node`).
bool isOffsetZeroBaseOrSameRecord(Type derived, Type base) {
  Type cur = derived;
  for (unsigned depth = 0; depth < 5; ++depth) {
    if (cur == base)
      return true;
    auto rec = dyn_cast<cir::RecordType>(cur);
    if (!rec || rec.isUnion() || rec.getMembers().empty())
      return false;
    cur = rec.getMembers()[0];
  }
  return cur == base;
}

/// Peels nested single-field `cir::RecordType` wrappers (up to depth 4) and
/// returns the sole `cir::PointerType` field if the record's entire layout is
/// one pointer (matching `DataLayout` pointer size).
cir::PointerType peelSinglePtrWrapper(Type ty, const DataLayout &dl) {
  Type cur = ty;
  uint64_t topSize = dl.getTypeSize(ty);
  for (unsigned depth = 0; depth < 4; ++depth) {
    if (auto ptr = dyn_cast<cir::PointerType>(cur)) {
      if (dl.getTypeSize(ptr) == topSize)
        return ptr;
      return nullptr;
    }
    auto rec = dyn_cast<cir::RecordType>(cur);
    if (!rec || rec.isUnion() || rec.getMembers().size() != 1)
      return nullptr;
    cur = rec.getMembers()[0];
  }
  if (auto ptr = dyn_cast<cir::PointerType>(cur))
    if (dl.getTypeSize(ptr) == topSize)
      return ptr;
  return nullptr;
}

/// True when `v` is directly function parameter `idx` or a non-volatile,
/// non-atomic load of a single-store alloca initialized from parameter `idx`.
bool isParamValue(Value v, cir::FuncOp fn, unsigned idx) {
  if (fn.getBody().empty()) // debug-ops: entry block check
    return false;
  Block &entry = fn.getBody().front();
  if (idx >= entry.getNumArguments())
    return false;
  BlockArgument param = entry.getArgument(idx);
  if (v == param)
    return true;
  auto ld = v.getDefiningOp<cir::LoadOp>();
  if (!ld || ld.getIsVolatile() || ld.getMemOrder())
    return false;
  auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
  if (!slot)
    return false;
  Value stored;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto st = dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder() || stored)
        return false;
      stored = st.getValue();
    } else if (auto l = dyn_cast<cir::LoadOp>(u)) {
      if (l.getIsVolatile() || l.getMemOrder())
        return false;
    } else if (!isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return false;
    }
  }
  return stored == param;
}

/// Verified map guard descriptor extracted from `F14BasicMap::contains`/`count`
/// or `std::{unordered_,}map::contains`/`count`.
struct F14GuardDesc {
  bool isStdMap = false;
  bool isCount = false;
  const clang::CXXRecordDecl *mapRecord = nullptr;
  cir::FuncOp tableFindFn;
  cir::FuncOp atEndFn;
  uint64_t tableIdx = 0;
  cir::PointerType tablePtrTy;
  Type itemIterTy;
  // Standard-map (`std::unordered_map` / `std::map`) guard fields.
  bool hasRecvMember = false;
  uint64_t recvMemberIdx = 0;
  std::string recvMemberName;
  cir::PointerType recvPtrTy;
  cir::FuncOp stdFindFn;
  cir::FuncOp stdEndFn;
  cir::FuncOp stdCmpFn;
  bool eqMeansNotFound = true;
};

/// Verified map value-access descriptor extracted from `at` or `operator[]`.
struct F14AccessDesc {
  bool isStdMap = false;
  bool isFindAccess = false;
  const clang::CXXRecordDecl *mapRecord = nullptr;
  cir::FuncOp makeIterFn;
  cir::FuncOp iterArrowFn;
  cir::PointerType tablePtrTy;
  cir::PointerType polPtrTy;
  APInt polOffset;
  Type itemIterTy;
  Type iterTy;
  bool hasArrowBase = false;
  cir::PointerType arrowRecvPtrTy;
  APInt arrowBaseOffset;
  uint64_t secondIdx = 1;
  Type valPtrTy;
  // Standard-map (`std::unordered_map` / `std::map`) access fields.
  // `find` access: the inner `find` it returns, and its receiver (the map
  // itself, or the member `stdInnerRecvMemberIdx` of it).
  cir::FuncOp stdInnerFindFn;
  bool stdInnerHasRecvMember = false;
  uint64_t stdInnerRecvMemberIdx = 0;
  bool derefTakesNodePtr = false;
  cir::PointerType derefArgPtrTy;
};

/// Extract `(tableIdx, tablePtrTy, tableFindFn, atEndFn, itemIterTy)` from a
/// verified `F14BasicMap::contains(key)` definition.
std::optional<F14GuardDesc> extractFromContains(cir::FuncOp fn,
                                                const clang::CXXRecordDecl *rd,
                                                SymbolTable &symbols) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 2 || !isa<cir::BoolType>(fty.getReturnType()))
    return std::nullopt;

  cir::GetMemberOp tableGM;
  cir::FuncOp tableFindFn;
  cir::FuncOp atEndFn;
  Type itemIterTy;
  bool badCall = false;

  fn.getBody().walk([&](cir::CallOp call) {
    if (call.isIndirect() || call.getException() ||
        !call.getCleanup().empty()) {
      badCall = true;
      return;
    }
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!cmd || !cmd->getIdentifier()) {
      badCall = true;
      return;
    }
    if (cmd->getName() == "find" && call.getArgOperands().size() == 2 &&
        cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            cmd->getParent(), {"folly", "f14", "detail"}, "F14Table") &&
        cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()) &&
        call.getNumResults() == 1 && !tableFindFn) {
      auto gm = call.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>();
      if (!gm || gm.getName() != "table_" ||
          !isParamValue(gm.getAddr(), fn, 0) ||
          !isParamValue(call.getArgOperands()[1], fn, 1)) {
        badCall = true;
        return;
      }
      tableGM = gm;
      tableFindFn = callee;
      itemIterTy = call.getResult().getType();
      return;
    }
    if (cmd->getName() == "atEnd" && call.getArgOperands().size() == 1 &&
        cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            cmd->getParent(), {"folly", "f14", "detail"}, "F14ItemIter") &&
        cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()) &&
        call.getNumResults() == 1 &&
        isa<cir::BoolType>(call.getResult().getType()) && !atEndFn) {
      atEndFn = callee;
      return;
    }
    badCall = true;
  });

  if (badCall || !tableGM || !tableFindFn || !atEndFn || !itemIterTy)
    return std::nullopt;
  auto atEndArgPt =
      dyn_cast<cir::PointerType>(atEndFn.getFunctionType().getInput(0));
  if (!atEndArgPt || atEndArgPt.getPointee() != itemIterTy)
    return std::nullopt;

  F14GuardDesc desc;
  desc.isCount = false;
  desc.mapRecord = rd;
  desc.tableFindFn = tableFindFn;
  desc.atEndFn = atEndFn;
  desc.tableIdx = tableGM.getIndex();
  desc.tablePtrTy = cast<cir::PointerType>(tableGM.getType());
  desc.itemIterTy = itemIterTy;
  return desc;
}

/// Extract `F14AccessDesc` from `F14BasicMap::at(key)` or `operator[](key)`
/// by scanning it and up to 2 hops of its direct `at`/`find`/`try_emplace`
/// callees in the module.
std::optional<F14AccessDesc> extractAccessDesc(cir::FuncOp fn,
                                               const clang::CXXRecordDecl *rd,
                                               SymbolTable &symbols) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 2 || !isa<cir::PointerType>(fty.getReturnType()))
    return std::nullopt;

  SmallVector<cir::FuncOp, 4> queue{fn};
  DenseSet<Operation *> visited{fn};

  cir::FuncOp makeIterFn;
  cir::PointerType tablePtrTy;
  cir::PointerType polPtrTy;
  APInt polOffset;
  Type itemIterTy;
  Type iterTy;

  cir::FuncOp iterArrowFn;
  bool hasArrowBase = false;
  cir::PointerType arrowRecvPtrTy;
  APInt arrowBaseOffset;
  std::optional<uint64_t> secondIdx;

  // BFS up to 3 functions (`at` -> static `at` -> `find`; `operator[]` ->
  // `try_emplace`) to discover `make{,Const}Iter` and `operator->() -> second`.
  while (!queue.empty()) {
    cir::FuncOp cur = queue.pop_back_val();
    cur.getBody().walk([&](cir::CallOp call) {
      if (call.isIndirect())
        return;
      auto callee =
          symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (!callee)
        return;
      const clang::FunctionDecl *cfd = getFunctionDecl(callee);
      auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(cfd);
      if (!cmd)
        return;

      if (!makeIterFn && cmd->getIdentifier() &&
          (cmd->getName() == "makeIter" || cmd->getName() == "makeConstIter") &&
          cir::stdlib::isPrimaryClassTemplateInstInNamespace(
              cmd->getParent(), {"folly", "f14", "detail"}) &&
          cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()) &&
          call.getArgOperands().size() == 2 && call.getNumResults() == 1) {
        auto bca =
            call.getArgOperands()[0].getDefiningOp<cir::BaseClassAddrOp>();
        auto itemPt =
            dyn_cast<cir::PointerType>(call.getArgOperands()[1].getType());
        if (bca && itemPt) {
          if (auto gm = bca.getDerivedAddr().getDefiningOp<cir::GetMemberOp>();
              gm && gm.getName() == "table_") {
            makeIterFn = callee;
            tablePtrTy = cast<cir::PointerType>(gm.getType());
            polPtrTy = cast<cir::PointerType>(bca.getType());
            polOffset = bca.getOffset();
            itemIterTy = itemPt.getPointee();
            iterTy = call.getResult().getType();
          }
        }
        return;
      }

      if (!iterArrowFn && cmd->getOverloadedOperator() == clang::OO_Arrow &&
          (cir::stdlib::isPrimaryClassTemplateInstInNamespace(
               cmd->getParent(), {"folly", "f14", "detail"}) ||
           cir::stdlib::isPrimaryClassTemplateInstInNamespace(
               cmd->getParent(), {"folly", "detail"}, "IteratorFacade")) &&
          cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()) &&
          call.getArgOperands().size() == 1 && call.getNumResults() == 1) {
        // Verify this `operator->()` feeds `.second` matching `fn`'s return
        // type.
        for (Operation *u : cir::nonDebugUsers(call.getResult())) {
          if (auto gm = dyn_cast<cir::GetMemberOp>(u);
              gm && gm.getName() == "second" &&
              gm.getType() == fty.getReturnType()) {
            iterArrowFn = callee;
            secondIdx = gm.getIndex();
            Value recv = call.getArgOperands()[0];
            if (auto bca = recv.getDefiningOp<cir::BaseClassAddrOp>()) {
              hasArrowBase = true;
              arrowRecvPtrTy = cast<cir::PointerType>(bca.getType());
              arrowBaseOffset = bca.getOffset();
            } else {
              hasArrowBase = false;
              arrowRecvPtrTy = cast<cir::PointerType>(recv.getType());
            }
            break;
          }
        }
        return;
      }

      // Follow direct `F14BasicMap` helpers (`at`, `find`, `try_emplace`).
      if (!callee.isDeclaration() && cmd->getParent() == rd &&
          cir::stdlib::isVettedLibraryMember(cmd, rd) && cmd->getIdentifier() &&
          (cmd->getName() == "at" || cmd->getName() == "find" ||
           cmd->getName() == "try_emplace") &&
          visited.size() < 6 && visited.insert(callee).second) {
        queue.push_back(callee);
      }
    });
  }

  if (!makeIterFn || !iterArrowFn || !secondIdx)
    return std::nullopt;
  // Type-check that `iterArrowFn` accepts `iterTy` (directly or via `bca`).
  if (!hasArrowBase) {
    if (arrowRecvPtrTy.getPointee() != iterTy)
      return std::nullopt;
  } else {
    // Verify the `operator->` call's `bca` came from `!cir.ptr<iterTy>`.
    bool baseMatchesIter = false;
    for (Operation *fop : visited) {
      cast<cir::FuncOp>(fop).getBody().walk([&](cir::CallOp c) {
        if (!c.isIndirect() &&
            c.getCalleeAttr().getValue() == iterArrowFn.getSymName()) {
          if (auto bca =
                  c.getArgOperands()[0].getDefiningOp<cir::BaseClassAddrOp>())
            if (auto pt =
                    dyn_cast<cir::PointerType>(bca.getDerivedAddr().getType());
                pt && pt.getPointee() == iterTy)
              baseMatchesIter = true;
        }
      });
    }
    if (!baseMatchesIter)
      return std::nullopt;
  }

  F14AccessDesc desc;
  desc.mapRecord = rd;
  desc.makeIterFn = makeIterFn;
  desc.iterArrowFn = iterArrowFn;
  desc.tablePtrTy = tablePtrTy;
  desc.polPtrTy = polPtrTy;
  desc.polOffset = polOffset;
  desc.itemIterTy = itemIterTy;
  desc.iterTy = iterTy;
  desc.hasArrowBase = hasArrowBase;
  desc.arrowRecvPtrTy = arrowRecvPtrTy;
  desc.arrowBaseOffset = arrowBaseOffset;
  desc.secondIdx = *secondIdx;
  desc.valPtrTy = fty.getReturnType();
  return desc;
}

bool isSingleStoreUnescapedSlot(cir::AllocaOp slot, Value *storedVal = nullptr);

/// Extract `(recvMember, stdFindFn, stdEndFn, stdCmpFn, eqMeansNotFound,
/// itemIterTy)` from a vetted `std::{unordered_,}map::contains` or `count`
/// definition (supporting both GCC `libstdc++` and LLVM `libc++`).
bool isVettedIterEqOperator(const clang::FunctionDecl *fd,
                            const clang::CXXRecordDecl *iterRD);

std::optional<F14GuardDesc>
extractStdMapGuard(cir::FuncOp fn, const clang::CXXRecordDecl *rd, bool isCount,
                   SymbolTable &symbols, const DataLayout &dl) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 2)
    return std::nullopt;
  if (!isCount && !isa<cir::BoolType>(fty.getReturnType()))
    return std::nullopt;
  if (isCount && !isa<cir::IntType>(fty.getReturnType()))
    return std::nullopt;

  // Optionally peel one forwarding call (e.g. libc++ `unordered_map::count`
  // forwarding `&this->__table_` to `__hash_table::__count_unique`).
  cir::FuncOp scanFn = fn;
  bool hasRecvMember = false;
  uint64_t recvMemberIdx = 0;
  std::string recvMemberName;
  cir::PointerType recvPtrTy = dyn_cast<cir::PointerType>(fty.getInput(0));
  if (!recvPtrTy)
    return std::nullopt;

  auto collectCalls = [&](cir::FuncOp f,
                          SmallVectorImpl<cir::CallOp> &calls) -> bool {
    bool bad = false;
    f.getBody().walk([&](cir::CallOp c) {
      if (c.isIndirect() || c.getException() || !c.getCleanup().empty()) {
        bad = true;
        return;
      }
      calls.push_back(c);
    });
    return !bad;
  };

  SmallVector<cir::CallOp> topCalls;
  if (!collectCalls(fn, topCalls))
    return std::nullopt;

  if (topCalls.size() == 1 && isCount) {
    cir::CallOp fwd = topCalls[0];
    if (fwd.getArgOperands().size() != 2 ||
        !isParamValue(fwd.getArgOperands()[1], fn, 1))
      return std::nullopt;
    if (auto gm = fwd.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>()) {
      if (!isParamValue(gm.getAddr(), fn, 0))
        return std::nullopt;
      auto pt = dyn_cast<cir::PointerType>(gm.getType());
      if (!pt)
        return std::nullopt;
      hasRecvMember = true;
      recvMemberIdx = gm.getIndexAttr().getZExtValue();
      recvMemberName = gm.getName().str();
      recvPtrTy = pt;
    } else if (!isParamValue(fwd.getArgOperands()[0], fn, 0)) {
      return std::nullopt;
    }
    auto callee = symbols.lookup<cir::FuncOp>(fwd.getCalleeAttr().getValue());
    if (!callee || callee.isDeclaration() ||
        callee.getBody().empty()) // debug-ops: body check
      return std::nullopt;
    scanFn = callee;
    topCalls.clear();
    if (!collectCalls(scanFn, topCalls))
      return std::nullopt;
  }

  // Handle GCC libstdc++ `_Hashtable::count(k)` (`__unique_keys`): entry block
  // calls `_Hashtable::find(this, k)`, tests `iter._M_cur == nullptr` ->
  // `return 0`, otherwise `return 1` (unreachable dead `^bb1` follows).
  if (isCount && scanFn != fn &&
      !scanFn.getBody().empty()) { // debug-ops: entry block check
    Block &entry = scanFn.getBody().front();
    cir::CallOp entryFind;
    cir::FuncOp entryFindFn;
    cir::IfOp nullBranch;
    bool entryBad = false;
    unsigned entryCalls = 0;
    for (Operation &op : entry) {
      if (auto c = dyn_cast<cir::CallOp>(&op)) {
        ++entryCalls;
        if (c.isIndirect() || c.getException() || !c.getCleanup().empty() ||
            c.getArgOperands().size() != 2) {
          entryBad = true;
          break;
        }
        auto callee = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
        const clang::FunctionDecl *cfd =
            callee ? getFunctionDecl(callee) : nullptr;
        auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(cfd);
        if (cmd && !cmd->isStatic() && cmd->getIdentifier() &&
            cmd->getName() == "find" &&
            isInsideStdNamespace(cmd->getDeclContext())) {
          entryFind = c;
          entryFindFn = callee;
        } else {
          entryBad = true;
          break;
        }
      } else if (auto ifOp = dyn_cast<cir::IfOp>(&op)) {
        if (nullBranch) {
          entryBad = true;
          break;
        }
        nullBranch = ifOp;
      }
    }
    if (!entryBad && entryCalls == 1 && entryFind && entryFindFn &&
        nullBranch && nullBranch.getElseRegion().empty() &&
        nullBranch.getThenRegion().hasOneBlock() &&
        isa<cir::ReturnOp>(entry.getTerminator())) {
      Type iterTy = entryFindFn.getFunctionType().getReturnType();
      auto matchRetConst = [](Block &blk, int64_t want) -> bool {
        auto ret = dyn_cast<cir::ReturnOp>(
            blk.getTerminator()); // debug-ops: terminator
        if (!ret || ret.getNumOperands() != 1)
          return false;
        Value v = ret.getOperand(0);
        if (auto ld = v.getDefiningOp<cir::LoadOp>()) {
          if (auto sl = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
            for (Operation *op = cir::prevNonDebugOp(ld); op;
                 op = cir::prevNonDebugOp(op)) {
              if (auto st = dyn_cast<cir::StoreOp>(op);
                  st && st.getAddr() == sl.getResult()) {
                v = st.getValue();
                break;
              }
            }
          }
        }
        auto cst = v.getDefiningOp<cir::ConstantOp>();
        auto ia = cst ? dyn_cast<cir::IntAttr>(cst.getValue()) : cir::IntAttr();
        return ia && ia.getValue().getSExtValue() == want;
      };
      // Verify `nullBranch` condition is
      // `!ptr_to_bool(load(slot_of_entryFind))` returning 0 on null and 1 on
      // non-null.
      bool condOk = false;
      if (auto un = nullBranch.getCondition().getDefiningOp<cir::UnaryOp>();
          un && un.getKind() == cir::UnaryOpKind::Not) {
        if (auto p2b = un.getInput().getDefiningOp<cir::CastOp>();
            p2b && p2b.getKind() == cir::CastKind::ptr_to_bool) {
          if (auto ld = p2b.getSrc().getDefiningOp<cir::LoadOp>()) {
            Value addr = ld.getAddr();
            if (auto gm = addr.getDefiningOp<cir::GetMemberOp>();
                gm && gm.getIndexAttr().getZExtValue() == 0) {
              addr = gm.getAddr();
              if (auto bca = addr.getDefiningOp<cir::BaseClassAddrOp>();
                  bca && bca.getOffset().isZero())
                addr = bca.getDerivedAddr();
            }
            if (auto sl = addr.getDefiningOp<cir::AllocaOp>()) {
              bool sawFindStore = false, otherStore = false;
              for (Operation *u : cir::nonDebugUsers(sl.getResult())) {
                if (auto st = dyn_cast<cir::StoreOp>(u)) {
                  if (st.getAddr() == sl.getResult() &&
                      st.getValue() == entryFind.getResult())
                    sawFindStore = true;
                  else
                    otherStore = true;
                }
              }
              condOk = sawFindStore && !otherStore;
            }
          }
        }
      }
      bool thenHasCall = false;
      nullBranch.getThenRegion().walk([&](cir::CallOp) { thenHasCall = true; });
      if (condOk && !thenHasCall && peelSinglePtrWrapper(iterTy, dl) &&
          isParamValue(entryFind.getArgOperands()[0], scanFn, 0) &&
          isParamValue(entryFind.getArgOperands()[1], scanFn, 1) &&
          entryFindFn.getFunctionType().getInput(1) == fty.getInput(1) &&
          matchRetConst(nullBranch.getThenRegion().front(), 0) &&
          matchRetConst(entry, 1)) {
        F14GuardDesc desc;
        desc.isStdMap = true;
        desc.isCount = true;
        desc.mapRecord = rd;
        desc.itemIterTy = iterTy;
        desc.hasRecvMember = hasRecvMember;
        desc.recvMemberIdx = recvMemberIdx;
        desc.recvMemberName = std::move(recvMemberName);
        desc.recvPtrTy = recvPtrTy;
        desc.stdFindFn = entryFindFn;
        // `stdEndFn` null signals direct null-pointer test on peeled iter slot.
        return desc;
      }
    }
  }

  if (topCalls.size() != 3)
    return std::nullopt;

  cir::CallOp findCall, endCall, cmpCall;
  cir::FuncOp findFn, endFn, cmpFn;
  bool eqMeansNotFound = true;
  for (cir::CallOp c : topCalls) {
    auto callee = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
    if (!callee)
      return std::nullopt;
    const clang::FunctionDecl *fd = getFunctionDecl(callee);
    if (!fd || !isInsideStdNamespace(fd->getDeclContext()))
      return std::nullopt;
    if (auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd)) {
      if (!md->isStatic() && md->getIdentifier() && md->getName() == "find" &&
          cir::stdlib::isVettedLibraryMember(md, md->getParent()) &&
          c.getArgOperands().size() == 2 && !findCall) {
        findCall = c;
        findFn = callee;
        continue;
      }
      if (!md->isStatic() && md->getIdentifier() && md->getName() == "end" &&
          cir::stdlib::isVettedLibraryMember(md, md->getParent()) &&
          c.getArgOperands().size() == 1 && !endCall) {
        endCall = c;
        endFn = callee;
        continue;
      }
    }
    if ((fd->getOverloadedOperator() == clang::OO_EqualEqual ||
         fd->getOverloadedOperator() == clang::OO_ExclaimEqual) &&
        c.getArgOperands().size() == 2 && !cmpCall) {
      cmpCall = c;
      cmpFn = callee;
      eqMeansNotFound = (fd->getOverloadedOperator() == clang::OO_EqualEqual);
      continue;
    }
    return std::nullopt;
  }

  if (!findCall || !endCall || !cmpCall)
    return std::nullopt;

  // Route `cmpFn` (including offset-0 base-class `_Node_iterator_base`
  // comparisons) through `isVettedIterEqOperator` (`LibraryVetting.h`).
  {
    const clang::FunctionDecl *findFd = getFunctionDecl(findFn);
    const clang::FunctionDecl *cmpFd = getFunctionDecl(cmpFn);
    const clang::CXXRecordDecl *iterRD =
        findFd ? findFd->getReturnType()->getAsCXXRecordDecl() : nullptr;
    if (!iterRD || !isVettedIterEqOperator(cmpFd, iterRD))
      return std::nullopt;
  }

  // Verify `find` and `end` return the same single-pointer iterator type and
  // receive the same receiver (`%this` or one `get_member` hop).
  Type iterTy = findFn.getFunctionType().getReturnType();
  if (endFn.getFunctionType().getReturnType() != iterTy ||
      !peelSinglePtrWrapper(iterTy, dl))
    return std::nullopt;
  if (findCall.getArgOperands()[0].getType() !=
      endCall.getArgOperands()[0].getType())
    return std::nullopt;
  if (!isParamValue(findCall.getArgOperands()[1], scanFn, 1))
    return std::nullopt;
  if (findFn.getFunctionType().getInput(1) != fty.getInput(1))
    return std::nullopt;

  auto matchRecv = [&](Value v, bool &memHop, uint64_t &idx, std::string &nm,
                       cir::PointerType &pt) -> bool {
    if (isParamValue(v, scanFn, 0)) {
      memHop = false;
      pt = dyn_cast<cir::PointerType>(v.getType());
      return pt != nullptr;
    }
    if (auto gm = v.getDefiningOp<cir::GetMemberOp>()) {
      if (!isParamValue(gm.getAddr(), scanFn, 0))
        return false;
      pt = dyn_cast<cir::PointerType>(gm.getType());
      if (!pt)
        return false;
      memHop = true;
      idx = gm.getIndexAttr().getZExtValue();
      nm = gm.getName().str();
      return true;
    }
    return false;
  };
  bool fHop = false, eHop = false;
  uint64_t fIdx = 0, eIdx = 0;
  std::string fNm, eNm;
  cir::PointerType fPt, ePt;
  if (!matchRecv(findCall.getArgOperands()[0], fHop, fIdx, fNm, fPt) ||
      !matchRecv(endCall.getArgOperands()[0], eHop, eIdx, eNm, ePt))
    return std::nullopt;
  if (fHop != eHop || fPt != ePt || (fHop && (fIdx != eIdx || fNm != eNm)))
    return std::nullopt;
  if (fHop && hasRecvMember)
    return std::nullopt; // don't chain two member hops
  if (fHop) {
    hasRecvMember = true;
    recvMemberIdx = fIdx;
    recvMemberName = fNm;
    recvPtrTy = fPt;
  }

  // Verify `cmpFn` takes `(!ptr<cmpRec>, !ptr<cmpRec>) -> !cir.bool` where
  // `cmpRec` is `iterTy` or an offset-0 base of `iterTy` (e.g. libstdc++
  // `_Node_const_iterator -> _Node_iterator_base`), on the stored results of
  // `findCall` and `endCall`.
  cir::FuncType cmpFT = cmpFn.getFunctionType();
  if (cmpFT.getNumInputs() != 2 || cmpFT.getInput(0) != cmpFT.getInput(1) ||
      !isa<cir::BoolType>(cmpFT.getReturnType()))
    return std::nullopt;
  auto cmpArgPtr = dyn_cast<cir::PointerType>(cmpFT.getInput(0));
  if (!cmpArgPtr ||
      !isOffsetZeroBaseOrSameRecord(iterTy, cmpArgPtr.getPointee()))
    return std::nullopt;

  auto slotHolds = [](Value arg, Value expected) -> bool {
    if (auto bca = arg.getDefiningOp<cir::BaseClassAddrOp>();
        bca && bca.getOffset().isZero())
      arg = bca.getDerivedAddr();
    auto slot = arg.getDefiningOp<cir::AllocaOp>();
    if (!slot)
      return false;
    bool found = false;
    for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
      if (auto st = dyn_cast<cir::StoreOp>(u)) {
        if (st.getAddr() == slot.getResult() && st.getValue() == expected)
          found = true;
        else
          return false;
      }
    }
    return found;
  };
  Value c0 = cmpCall.getArgOperands()[0], c1 = cmpCall.getArgOperands()[1];
  bool cmpMatches = (slotHolds(c0, findCall.getResult()) &&
                     slotHolds(c1, endCall.getResult())) ||
                    (slotHolds(c0, endCall.getResult()) &&
                     slotHolds(c1, findCall.getResult()));
  if (!cmpMatches)
    return std::nullopt;

  // Verify polarity: `eqMeansNotFound` must invert (`not` or `select(eq,0,1)`),
  // while `!=` must pass through un-inverted.
  bool sawNeg = false, sawDirect = false;
  for (Operation *u : cir::nonDebugUsers(cmpCall.getResult())) {
    if (auto un = dyn_cast<cir::UnaryOp>(u);
        un && un.getKind() == cir::UnaryOpKind::Not)
      sawNeg = true;
    else if (auto sel = dyn_cast<cir::SelectOp>(u);
             sel && sel.getCondition() == cmpCall.getResult()) {
      auto tC = sel.getTrueValue().getDefiningOp<cir::ConstantOp>();
      auto fC = sel.getFalseValue().getDefiningOp<cir::ConstantOp>();
      auto tI = tC ? dyn_cast<cir::IntAttr>(tC.getValue()) : cir::IntAttr();
      auto fI = fC ? dyn_cast<cir::IntAttr>(fC.getValue()) : cir::IntAttr();
      if (tI && fI && tI.getValue().isZero() && fI.getValue().isOne())
        sawNeg = true;
      else if (tI && fI && tI.getValue().isOne() && fI.getValue().isZero())
        sawDirect = true;
      else
        return std::nullopt;
    } else if (isa<cir::StoreOp, cir::CastOp, cir::ReturnOp>(u)) {
      sawDirect = true;
    } else {
      return std::nullopt;
    }
  }
  if (eqMeansNotFound && (!sawNeg || sawDirect))
    return std::nullopt;
  if (!eqMeansNotFound && (sawNeg || !sawDirect))
    return std::nullopt;

  F14GuardDesc desc;
  desc.isStdMap = true;
  desc.isCount = isCount;
  desc.mapRecord = rd;
  desc.itemIterTy = iterTy;
  desc.hasRecvMember = hasRecvMember;
  desc.recvMemberIdx = recvMemberIdx;
  desc.recvMemberName = std::move(recvMemberName);
  desc.recvPtrTy = recvPtrTy;
  desc.stdFindFn = findFn;
  desc.stdEndFn = endFn;
  desc.stdCmpFn = cmpFn;
  desc.eqMeansNotFound = eqMeansNotFound;
  return desc;
}

/// Extract `(iterArrowFn, derefTakesNodePtr, derefArgPtrTy, secondIdx,
/// valPtrTy)` from a vetted `std::{unordered_,}map::at` or `operator[]`
/// definition (following one optional `_Map_base` forwarder on libstdc++).
/// True when `store` runs before `user` whenever `user` runs: `store` comes
/// first in `user`'s block, or sits in `cir.scope`s that come first.
bool storeRunsBefore(cir::StoreOp store, Operation *user) {
  Block *ub = user->getBlock();
  if (Operation *a = store->getBlock()->findAncestorOpInBlock(*user))
    return store->isBeforeInBlock(a);
  Operation *anc = ub->findAncestorOpInBlock(*store.getOperation());
  if (!anc || !anc->isBeforeInBlock(user))
    return false;
  for (Operation *p = store->getParentOp(); p; p = p->getParentOp()) {
    if (!isa<cir::ScopeOp>(p))
      return false;
    if (p == anc)
      return true;
  }
  return false;
}

/// True when `slotPtr` is a local slot that holds exactly `v`: one plain
/// store of `v`, and after it only loads and the uses in `readers`.
/// Lifetime markers may sit anywhere.
bool slotHoldsOnly(Value slotPtr, Value v, ArrayRef<Operation *> readers) {
  auto slot = slotPtr.getDefiningOp<cir::AllocaOp>();
  if (!slot)
    return false;
  cir::StoreOp store;
  SmallVector<Operation *, 4> others;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto st = dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getValue() != v ||
          st.getIsVolatile() || st.getMemOrder() || store)
        return false;
      store = st;
    } else if (auto ld = dyn_cast<cir::LoadOp>(u)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return false;
      others.push_back(u);
    } else if (llvm::is_contained(readers, u)) {
      others.push_back(u);
    } else if (!isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return false;
    }
  }
  if (!store)
    return false;
  return llvm::all_of(others,
                      [&](Operation *u) { return storeRunsBefore(store, u); });
}

/// True when the only `cir.return` of `fn` returns `v`, directly or through
/// a load from a slot that holds only `v`.
bool returnsOnly(cir::FuncOp fn, Value v) {
  cir::ReturnOp ret;
  unsigned numReturns = 0;
  fn.getBody().walk([&](cir::ReturnOp r) {
    ret = r;
    ++numReturns;
  });
  if (numReturns != 1 || ret.getNumOperands() != 1)
    return false;
  Value rv = ret.getOperand(0);
  if (rv == v)
    return true;
  auto ld = rv.getDefiningOp<cir::LoadOp>();
  return ld && !ld.getIsVolatile() && !ld.getMemOrder() &&
         slotHoldsOnly(ld.getAddr(), v, {});
}

std::optional<F14AccessDesc>
extractF14FindAccess(cir::FuncOp fn, const clang::CXXRecordDecl *rd,
                     SymbolTable &symbols) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 2 || isa<cir::VoidType>(fty.getReturnType()))
    return std::nullopt;

  cir::FuncOp tableFindFn, makeIterFn;
  cir::CallOp tableFindCall, makeIterCall;
  cir::PointerType tablePtrTy, polPtrTy;
  APInt polOffset(64, 0);
  bool badCall = false;

  fn.getBody().walk([&](cir::CallOp call) {
    if (badCall || !call.getCalleeAttr()) {
      badCall = true;
      return;
    }
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!cmd || !cmd->getIdentifier() ||
        !cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent())) {
      badCall = true;
      return;
    }
    llvm::StringRef nm = cmd->getName();
    if (nm == "find" && call.getArgOperands().size() == 2 &&
        cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            cmd->getParent(), {"folly", "f14", "detail"}, "F14Table") &&
        call.getNumResults() == 1 && !tableFindFn) {
      auto gm = call.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>();
      if (!gm || gm.getName() != "table_" ||
          !isParamValue(gm.getAddr(), fn, 0) ||
          !isParamValue(call.getArgOperands()[1], fn, 1)) {
        badCall = true;
        return;
      }
      tableFindFn = callee;
      tableFindCall = call;
      tablePtrTy = dyn_cast<cir::PointerType>(gm.getType());
      return;
    }
    if ((nm == "makeIter" || nm == "makeConstIter") &&
        call.getArgOperands().size() == 2 && call.getNumResults() == 1 &&
        isInFollyF14DetailNamespace(cmd->getParent()) && !makeIterFn) {
      Value recv = call.getArgOperands()[0];
      if (auto bca = recv.getDefiningOp<cir::BaseClassAddrOp>()) {
        polOffset = bca.getOffset();
        recv = bca.getDerivedAddr();
      } else {
        badCall = true;
        return;
      }
      auto gm = recv.getDefiningOp<cir::GetMemberOp>();
      if (!gm || gm.getName() != "table_" ||
          !isParamValue(gm.getAddr(), fn, 0)) {
        badCall = true;
        return;
      }
      makeIterFn = callee;
      makeIterCall = call;
      polPtrTy = dyn_cast<cir::PointerType>(call.getArgOperands()[0].getType());
      return;
    }
    badCall = true;
  });

  if (badCall || !tableFindFn || !makeIterFn || !tablePtrTy || !polPtrTy)
    return std::nullopt;
  // The iterator `find` returns must be built from its own table lookup.
  if (!slotHoldsOnly(makeIterCall.getArgOperands()[1],
                     tableFindCall.getResult(), {makeIterCall}) ||
      !returnsOnly(fn, makeIterCall.getResult()))
    return std::nullopt;
  if (makeIterFn.getFunctionType().getReturnType() != fty.getReturnType())
    return std::nullopt;

  F14AccessDesc desc;
  desc.isStdMap = false;
  desc.isFindAccess = true;
  desc.mapRecord = rd;
  desc.makeIterFn = makeIterFn;
  desc.tablePtrTy = tablePtrTy;
  desc.polPtrTy = polPtrTy;
  desc.polOffset = polOffset;
  desc.itemIterTy = tableFindFn.getFunctionType().getReturnType();
  desc.iterTy = fty.getReturnType();
  desc.valPtrTy = fty.getReturnType();
  return desc;
}

std::optional<F14AccessDesc>
extractStdMapFindAccess(cir::FuncOp fn, const clang::CXXRecordDecl *rd,
                        SymbolTable &symbols, const DataLayout &dl) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 2 || isa<cir::VoidType>(fty.getReturnType()))
    return std::nullopt;
  Type retIterTy = fty.getReturnType();
  if (!peelSinglePtrWrapper(retIterTy, dl))
    return std::nullopt;

  cir::FuncOp innerFindFn;
  cir::CallOp innerFindCall;
  bool innerHasRecvMember = false;
  uint64_t innerRecvMemberIdx = 0;
  bool badCall = false;
  fn.getBody().walk([&](cir::CallOp call) {
    if (badCall || !call.getCalleeAttr()) {
      badCall = true;
      return;
    }
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!cmd || cmd->isStatic() || !cmd->getIdentifier() ||
        cmd->getName() != "find" ||
        !isInsideStdNamespace(cmd->getDeclContext()) ||
        !cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()) ||
        call.getArgOperands().size() != 2 || call.getNumResults() != 1 ||
        innerFindFn) {
      badCall = true;
      return;
    }
    if (!isParamValue(call.getArgOperands()[1], fn, 1)) {
      badCall = true;
      return;
    }
    Value recv = call.getArgOperands()[0];
    bool recvOk = isParamValue(recv, fn, 0);
    if (!recvOk) {
      if (auto gm = recv.getDefiningOp<cir::GetMemberOp>()) {
        recvOk = isParamValue(gm.getAddr(), fn, 0);
        innerHasRecvMember = true;
        innerRecvMemberIdx = gm.getIndexAttr().getZExtValue();
      }
    }
    if (!recvOk || callee.getFunctionType().getReturnType() != retIterTy) {
      badCall = true;
      return;
    }
    innerFindFn = callee;
    innerFindCall = call;
  });

  if (badCall || !innerFindFn)
    return std::nullopt;
  // `find` must return the result of its own inner lookup.
  if (!returnsOnly(fn, innerFindCall.getResult()))
    return std::nullopt;
  F14AccessDesc desc;
  desc.isStdMap = true;
  desc.isFindAccess = true;
  desc.mapRecord = rd;
  desc.stdInnerFindFn = innerFindFn;
  desc.stdInnerHasRecvMember = innerHasRecvMember;
  desc.stdInnerRecvMemberIdx = innerRecvMemberIdx;
  desc.itemIterTy = retIterTy;
  desc.iterTy = retIterTy;
  desc.valPtrTy = retIterTy;
  return desc;
}

std::optional<F14AccessDesc> extractStdMapAccess(cir::FuncOp fn,
                                                 const clang::CXXRecordDecl *rd,
                                                 SymbolTable &symbols,
                                                 const DataLayout &dl) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  cir::FuncType fty = fn.getFunctionType();
  if (fty.getNumInputs() != 2 || !isa<cir::PointerType>(fty.getReturnType()))
    return std::nullopt;

  cir::FuncOp bodyFn = fn;
  // On GCC libstdc++ `unordered_map::{at,operator[]}` forwards straight to
  // `std::__detail::_Map_base::{at,operator[]}`.
  {
    SmallVector<cir::CallOp> calls;
    bool bad = false;
    fn.getBody().walk([&](cir::CallOp c) {
      if (c.isIndirect() || c.getException() || !c.getCleanup().empty()) {
        bad = true;
        return;
      }
      calls.push_back(c);
    });
    if (bad)
      return std::nullopt;
    if (calls.size() == 1) {
      auto callee =
          symbols.lookup<cir::FuncOp>(calls[0].getCalleeAttr().getValue());
      if (callee && !callee.isDeclaration() &&
          !callee.getBody().empty()) { // debug-ops: body check
        const clang::FunctionDecl *cfd = getFunctionDecl(callee);
        if (auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(cfd);
            cmd && isInsideStdNamespace(cmd->getDeclContext()) &&
            ((cmd->getIdentifier() && cmd->getName() == "at") ||
             cmd->getOverloadedOperator() == clang::OO_Subscript))
          bodyFn = callee;
      }
    }
  }

  cir::FuncOp derefFn;
  bool derefTakesNodePtr = false;
  cir::PointerType derefArgPtrTy;
  std::optional<uint64_t> secondIdx;
  bool ambiguous = false;

  bodyFn.getBody().walk([&](cir::GetMemberOp gm) {
    if (gm.getName() != "second" || gm.getType() != fty.getReturnType())
      return;
    auto call = gm.getAddr().getDefiningOp<cir::CallOp>();
    if (!call || call.isIndirect() || call.getException() ||
        !call.getCleanup().empty() || call.getArgOperands().size() != 1)
      return;
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    if (!callee)
      return;
    const clang::FunctionDecl *cfd = getFunctionDecl(callee);
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(cfd);
    if (!cmd || cmd->isStatic() || !isInsideStdNamespace(cmd->getDeclContext()))
      return;
    auto argPtrTy =
        dyn_cast<cir::PointerType>(callee.getFunctionType().getInput(0));
    if (!argPtrTy)
      return;

    bool takesNode = false;
    if (cmd->getOverloadedOperator() == clang::OO_Arrow ||
        cmd->getOverloadedOperator() == clang::OO_Star) {
      if (!peelSinglePtrWrapper(argPtrTy.getPointee(), dl))
        return;
      takesNode = false;
    } else if (cmd->getIdentifier() && cmd->getName() == "__get_value") {
      // libc++ `map::at`: `derived_class_addr %base [0] -> !ptr<__tree_node>`
      // (possibly through a single-store local pointer slot) followed by
      // `__tree_node::__get_value()`.
      Value nodeArg = call.getArgOperands()[0];
      if (auto ld = nodeArg.getDefiningOp<cir::LoadOp>();
          ld && !ld.getIsVolatile() && !ld.getMemOrder()) {
        if (auto sl = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
          Value stored;
          if (isSingleStoreUnescapedSlot(sl, &stored))
            nodeArg = stored;
        }
      }
      auto dca = nodeArg.getDefiningOp<cir::DerivedClassAddrOp>();
      if (!dca || !dca.getOffset().isZero())
        return;
      takesNode = true;
    } else {
      return;
    }

    uint64_t idx = gm.getIndexAttr().getZExtValue();
    if (secondIdx && (*secondIdx != idx || derefFn != callee ||
                      derefTakesNodePtr != takesNode)) {
      ambiguous = true;
      return;
    }
    secondIdx = idx;
    derefFn = callee;
    derefTakesNodePtr = takesNode;
    derefArgPtrTy = argPtrTy;
  });

  if (ambiguous || !secondIdx || !derefFn || !derefArgPtrTy)
    return std::nullopt;

  F14AccessDesc desc;
  desc.isStdMap = true;
  desc.mapRecord = rd;
  desc.iterArrowFn = derefFn;
  desc.derefTakesNodePtr = derefTakesNodePtr;
  desc.derefArgPtrTy = derefArgPtrTy;
  desc.secondIdx = *secondIdx;
  desc.valPtrTy = fty.getReturnType();
  return desc;
}

bool isSingleStoreUnescapedSlot(cir::AllocaOp slot, Value *storedVal) {
  Value stored;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto st = dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder() || stored)
        return false;
      stored = st.getValue();
    } else if (auto ld = dyn_cast<cir::LoadOp>(u)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return false;
    } else if (!isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return false;
    }
  }
  if (!stored)
    return false;
  if (storedVal)
    *storedVal = stored;
  return true;
}

bool isUnescapedScalarSlot(cir::AllocaOp slot) {
  if (!isa<cir::BoolType, cir::IntType, cir::SingleType, cir::DoubleType>(
          slot.getAllocaType()))
    return false;
  for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
    if (auto st = dyn_cast<cir::StoreOp>(u)) {
      if (st.getAddr() != slot.getResult() || st.getIsVolatile() ||
          st.getMemOrder())
        return false;
    } else if (auto ld = dyn_cast<cir::LoadOp>(u)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return false;
    } else if (!isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
      return false;
    }
  }
  return true;
}

/// Canonicalize a map object pointer (stripping offset-0 `base_class_addr`,
/// `bitcast`, and single-store unescaped entry-param pointer slot loads).
Value canonicalObjVal(Value v, cir::AllocaOp *rootSlot = nullptr) {
  for (unsigned depth = 0; depth < 8 && v; ++depth) {
    if (auto bca = v.getDefiningOp<cir::BaseClassAddrOp>()) {
      if (bca.getOffset().isZero()) {
        v = bca.getDerivedAddr();
        continue;
      }
    }
    if (auto c = v.getDefiningOp<cir::CastOp>();
        c && c.getKind() == cir::CastKind::bitcast) {
      v = c.getSrc();
      continue;
    }
    if (auto ld = v.getDefiningOp<cir::LoadOp>();
        ld && !ld.getIsVolatile() && !ld.getMemOrder()) {
      if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>()) {
        Value stored;
        if (isSingleStoreUnescapedSlot(slot, &stored)) {
          v = stored;
          continue;
        }
      }
    }
    break;
  }
  if (rootSlot)
    *rootSlot = v ? v.getDefiningOp<cir::AllocaOp>() : cir::AllocaOp();
  return v;
}

/// Canonical key identity: either the same pointer/slot address (e.g. `&k`
/// passed to both `contains(k)` and `at(k)`), or two single-store unescaped
/// temp allocas holding the exact same SSA value.
struct KeyIdentity {
  Value addr;
  Value value; // non-null if `addr` is a single-store unescaped temp slot
  cir::AllocaOp slot;
};

KeyIdentity canonicalKey(Value keyArg) {
  KeyIdentity kid;
  Value v = canonicalObjVal(keyArg, &kid.slot);
  kid.addr = v;
  if (auto slot = v.getDefiningOp<cir::AllocaOp>()) {
    Value stored;
    if (isSingleStoreUnescapedSlot(slot, &stored))
      kid.value = stored;
  }
  return kid;
}

/// Fail-closed structural equality for pure map-object and key-address
/// expressions (`this->cache_`, `maps[i]`, `keys[i]`, `items[i].key`,
/// `req.user_id`). Every local `cir.alloca` read along either chain MUST be
/// unescaped and is recorded into `protectedSlots` so the intervening-quietness
/// check rejects any store to any slot in either chain (e.g. `++i` or
/// reseating `keys = other` between guard and access).
bool samePureExpr(
    Value a, Value b, SmallVectorImpl<cir::AllocaOp> &protectedSlots,
    SmallVectorImpl<std::pair<cir::LoadOp, cir::AllocaOp>> *loadsA = nullptr,
    SmallVectorImpl<std::pair<cir::LoadOp, cir::AllocaOp>> *loadsB = nullptr,
    unsigned depth = 0) {
  if (!a || !b || depth >= 16)
    return false;
  cir::AllocaOp slotA, slotB;
  Value ca = canonicalObjVal(a, &slotA);
  if (!ca)
    ca = a;
  Value cb = canonicalObjVal(b, &slotB);
  if (!cb)
    cb = b;
  if (!ca || !cb || ca.getType() != cb.getType())
    return false;
  if (ca == cb) {
    if (slotA)
      protectedSlots.push_back(slotA);
    return true;
  }
  Operation *opA = ca.getDefiningOp();
  Operation *opB = cb.getDefiningOp();
  if (!opA || !opB || opA->getName() != opB->getName())
    return false;

  if (auto cA = dyn_cast<cir::ConstantOp>(opA)) {
    auto cB = cast<cir::ConstantOp>(opB);
    return cA.getValue() == cB.getValue();
  }
  if (auto gA = dyn_cast<cir::GetGlobalOp>(opA)) {
    auto gB = cast<cir::GetGlobalOp>(opB);
    return gA.getName() == gB.getName() && isMemoryEffectFree(gA);
  }
  if (auto ldA = dyn_cast<cir::LoadOp>(opA)) {
    auto ldB = cast<cir::LoadOp>(opB);
    if (ldA.getIsVolatile() || ldB.getIsVolatile() || ldA.getMemOrder() ||
        ldB.getMemOrder())
      return false;
    auto aSlot = ldA.getAddr().getDefiningOp<cir::AllocaOp>();
    auto bSlot = ldB.getAddr().getDefiningOp<cir::AllocaOp>();
    if (!aSlot || aSlot != bSlot)
      return false;
    bool singleStore = isSingleStoreUnescapedSlot(aSlot);
    if (!singleStore && !isUnescapedScalarSlot(aSlot))
      return false;
    protectedSlots.push_back(aSlot);
    if (!singleStore) {
      if (loadsA)
        loadsA->push_back({ldA, aSlot});
      if (loadsB)
        loadsB->push_back({ldB, bSlot});
    }
    return true;
  }
  if (auto psA = dyn_cast<cir::PtrStrideOp>(opA)) {
    auto psB = cast<cir::PtrStrideOp>(opB);
    return samePureExpr(psA.getBase(), psB.getBase(), protectedSlots, loadsA,
                        loadsB, depth + 1) &&
           samePureExpr(psA.getStride(), psB.getStride(), protectedSlots,
                        loadsA, loadsB, depth + 1);
  }
  if (auto geA = dyn_cast<cir::GetElementOp>(opA)) {
    auto geB = cast<cir::GetElementOp>(opB);
    return samePureExpr(geA.getBase(), geB.getBase(), protectedSlots, loadsA,
                        loadsB, depth + 1) &&
           samePureExpr(geA.getIndex(), geB.getIndex(), protectedSlots, loadsA,
                        loadsB, depth + 1);
  }
  if (auto gmA = dyn_cast<cir::GetMemberOp>(opA)) {
    auto gmB = cast<cir::GetMemberOp>(opB);
    return gmA.getIndex() == gmB.getIndex() &&
           samePureExpr(gmA.getAddr(), gmB.getAddr(), protectedSlots, loadsA,
                        loadsB, depth + 1);
  }
  if (auto bcaA = dyn_cast<cir::BaseClassAddrOp>(opA)) {
    auto bcaB = cast<cir::BaseClassAddrOp>(opB);
    return bcaA.getOffset() == bcaB.getOffset() &&
           samePureExpr(bcaA.getDerivedAddr(), bcaB.getDerivedAddr(),
                        protectedSlots, loadsA, loadsB, depth + 1);
  }
  if (auto castA = dyn_cast<cir::CastOp>(opA)) {
    auto castB = cast<cir::CastOp>(opB);
    auto k = castA.getKind();
    if (k != castB.getKind() ||
        (k != cir::CastKind::bitcast && k != cir::CastKind::integral))
      return false;
    return samePureExpr(castA.getSrc(), castB.getSrc(), protectedSlots, loadsA,
                        loadsB, depth + 1);
  }
  return false;
}

/// True when no store (or lifetime reset) to `slot` occurs between a
/// multiply-stored load `ld` and `useOp` (reached only through single-block
/// `ScopeOp`/`IfOp`/`TernaryOp`, never crossing loop boundaries). Prevents
/// matching a pre-increment reference `const long &k = keys[i]; ++i;` with a
/// post-increment `keys[i]` when `quietBetween` starts only at the earlier
/// call.
bool slotUnmodifiedFromLoadToUse(cir::LoadOp ld, Operation *useOp,
                                 cir::AllocaOp slot) {
  Block *ldBlock = ld->getBlock();
  SmallVector<Operation *, 8> path;
  Operation *cur = useOp;
  while (cur && cur->getBlock() != ldBlock) {
    Operation *parent = cur->getParentOp();
    if (!parent || !isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(parent) ||
        !cur->getParentRegion()->hasOneBlock())
      return false;
    path.push_back(cur);
    cur = parent;
  }
  if (!cur || !ld->isBeforeInBlock(cur))
    return false;
  auto touchesSlot = [&](Operation *root) -> bool {
    bool hit = false;
    root->walk([&](Operation *op) {
      if (hit)
        return;
      if (auto st = dyn_cast<cir::StoreOp>(op)) {
        if (st.getAddr().getDefiningOp<cir::AllocaOp>() == slot)
          hit = true;
      } else if (auto ls = dyn_cast<cir::LifetimeStartOp>(op)) {
        if (ls.getAddr().getDefiningOp<cir::AllocaOp>() == slot)
          hit = true;
      } else if (auto le = dyn_cast<cir::LifetimeEndOp>(op)) {
        if (le.getAddr().getDefiningOp<cir::AllocaOp>() == slot)
          hit = true;
      }
    });
    return hit;
  };
  for (Operation *op = cir::nextNonDebugOp(ld); op && op != cur;
       op = cir::nextNonDebugOp(op))
    if (touchesSlot(op))
      return false;
  for (Operation *step : llvm::reverse(path)) {
    for (Operation &op : *step->getBlock()) {
      if (&op == step)
        break;
      if (touchesSlot(&op))
        return false;
    }
  }
  return true;
}

bool loadsFreshAtOps(ArrayRef<std::pair<cir::LoadOp, cir::AllocaOp>> loadsA,
                     Operation *opA,
                     ArrayRef<std::pair<cir::LoadOp, cir::AllocaOp>> loadsB,
                     Operation *opB) {
  for (auto [ld, slot] : loadsA)
    if (!slotUnmodifiedFromLoadToUse(ld, opA, slot))
      return false;
  for (auto [ld, slot] : loadsB)
    if (!slotUnmodifiedFromLoadToUse(ld, opB, slot))
      return false;
  return true;
}

bool sameKey(
    const KeyIdentity &a, const KeyIdentity &b,
    SmallVectorImpl<cir::AllocaOp> *protectedSlots = nullptr,
    SmallVectorImpl<std::pair<cir::LoadOp, cir::AllocaOp>> *loadsA = nullptr,
    SmallVectorImpl<std::pair<cir::LoadOp, cir::AllocaOp>> *loadsB = nullptr) {
  if (a.addr && a.addr == b.addr)
    return true;
  if (a.value && b.value && a.value == b.value)
    return true;
  if (protectedSlots) {
    if (a.addr && b.addr &&
        samePureExpr(a.addr, b.addr, *protectedSlots, loadsA, loadsB))
      return true;
    if (a.value && b.value &&
        samePureExpr(a.value, b.value, *protectedSlots, loadsA, loadsB))
      return true;
  }
  return false;
}

bool isInExceptionRegion(Operation *op) {
  for (Operation *p = op->getParentOp(); p && !isa<cir::FuncOp>(p);
       p = p->getParentOp())
    if (isa<cir::TryOp, cir::CleanupScopeOp>(p))
      return true;
  return false;
}

bool regionAlwaysExits(Region &r) {
  if (!r.hasOneBlock())
    return false;
  Operation *term = r.front().getTerminator(); // debug-ops: terminator
  if (isa<cir::ReturnOp, cir::UnreachableOp, cir::BreakOp, cir::ContinueOp>(
          term))
    return true;
  if (isa<cir::YieldOp>(term)) {
    if (Operation *prev = cir::prevNonDebugOp(term)) {
      if (auto sc = dyn_cast<cir::ScopeOp>(prev))
        return regionAlwaysExits(sc.getScopeRegion());
    }
  }
  return false;
}

/// Extracts guarded `cir::CallOp` facts proven true (`truth == true`) from a
/// Verified inline `cir.scope { m.find(k) != m.end() }` /
/// `cir.scope { m.find(k) == m.end() }` guard descriptor.
struct InlineFindEndGuard {
  cir::ScopeOp scope;
  cir::CallOp findCall;
  cir::CallOp endCall;
  cir::CallOp cmpCall;
  const clang::CXXRecordDecl *record = nullptr;
  clang::QualType keyParamTy;
  Type iterTy;
  // Value defined outside `scope`, or unescaped outer `cir.alloca` whose load
  // supplied the argument inside `scope`.
  Value outerMapVal;
  cir::AllocaOp outerMapSlot;
  cir::PointerType outerMapBcaTy;
  APInt outerMapBcaOffset;
  bool hasOuterMapBca = false;
  bool cloneMapFromScope = false;
  bool cloneKeyFromScope = false;
  Value outerKeyVal;
  cir::AllocaOp outerKeySlot;
  // True when `scope`'s `!cir.bool` result is `true` iff NOT FOUND (`find ==
  // end`).
  bool eqMeansNotFound = false;
  bool isF14 = false;
};

/// True when `fd` is a vetted iterator `operator==` or `operator!=` for
/// `iterRD` (either a member of `iterRD` or its base class, or a free operator
/// in `std`/inline-`std`/`std::__detail`/`folly` taking `iterRD` or a base).
bool isVettedIterEqOperator(const clang::FunctionDecl *fd,
                            const clang::CXXRecordDecl *iterRD) {
  if (!fd || !iterRD)
    return false;
  auto op = fd->getOverloadedOperator();
  if (op != clang::OO_EqualEqual && op != clang::OO_ExclaimEqual)
    return false;
  auto matchesIterRecord = [&](const clang::CXXRecordDecl *cand) -> bool {
    if (!cand)
      return false;
    const clang::CXXRecordDecl *cCan = cand->getCanonicalDecl();
    const clang::CXXRecordDecl *iCan = iterRD->getCanonicalDecl();
    return cCan == iCan || (iCan->hasDefinition() && cCan->hasDefinition() &&
                            iCan->isDerivedFrom(cCan));
  };
  if (const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd)) {
    if (!matchesIterRecord(md->getParent()))
      return false;
  } else {
    if (fd->getNumParams() != 2)
      return false;
    for (unsigned i = 0; i < 2; ++i) {
      clang::QualType pt = fd->getParamDecl(i)->getType().getNonReferenceType();
      if (!matchesIterRecord(pt->getAsCXXRecordDecl()))
        return false;
    }
  }
  const clang::DeclContext *dc = fd->getDeclContext();
  if (const auto *rd = llvm::dyn_cast<clang::CXXRecordDecl>(dc))
    dc = rd->getDeclContext();
  auto isNotExplicitSpec = [&](const clang::FunctionDecl *f) -> bool {
    if (f->getTemplateSpecializationKind() == clang::TSK_ExplicitSpecialization)
      return false;
    if (const auto *def = f->getDefinition();
        def && def->getTemplateSpecializationKind() ==
                   clang::TSK_ExplicitSpecialization)
      return false;
    if (const auto *spec =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(iterRD))
      if (!cir::stdlib::isPrimaryClassTemplateInstantiation(spec))
        return false;
    if (!llvm::isa<clang::CXXMethodDecl>(f) && f->getNumParams() == 2) {
      if (const auto *pRD = f->getParamDecl(0)
                                ->getType()
                                .getNonReferenceType()
                                ->getAsCXXRecordDecl()) {
        if (const auto *pSpec =
                llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(pRD))
          if (!cir::stdlib::isPrimaryClassTemplateInstantiation(pSpec))
            return false;
      }
    }
    return true;
  };
  if (isInStdOrInlineStdNamespace(dc))
    return isNotExplicitSpec(fd);
  if (const auto *ns = llvm::dyn_cast_or_null<clang::NamespaceDecl>(dc)) {
    if (ns->getIdentifier() && ns->getName() == "__detail" &&
        isInStdOrInlineStdNamespace(ns->getParent()))
      return isNotExplicitSpec(fd);
    if (isVettedFollyIterClassOp(fd, iterRD))
      return true;
  }
  return false;
}

bool canHoistValueFromScope(Value v, cir::ScopeOp scope,
                            const DenseSet<Operation *> &localAllocas,
                            unsigned depth = 0) {
  if (!v || depth >= 16)
    return false;
  Operation *def = v.getDefiningOp();
  if (!def || !scope->isAncestor(def))
    return true;
  if (localAllocas.contains(def))
    return false;
  if (isa<cir::ConstantOp>(def))
    return true;
  if (auto ld = dyn_cast<cir::LoadOp>(def)) {
    if (ld.getIsVolatile() || ld.getMemOrder())
      return false;
    auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
    return slot && !localAllocas.contains(slot) && !scope->isAncestor(slot) &&
           (isSingleStoreUnescapedSlot(slot) || isUnescapedScalarSlot(slot));
  }
  if (isa<cir::BaseClassAddrOp, cir::GetMemberOp, cir::GetElementOp,
          cir::PtrStrideOp, cir::CastOp>(def)) {
    for (Value operand : def->getOperands())
      if (!canHoistValueFromScope(operand, scope, localAllocas, depth + 1))
        return false;
    return true;
  }
  return false;
}

Value cloneValueBeforeScope(OpBuilder &builder, cir::ScopeOp scope, Value v,
                            IRMapping &mapping) {
  if (Value mapped = mapping.lookupOrNull(v))
    return mapped;
  Operation *def = v.getDefiningOp();
  if (!def || !scope->isAncestor(def))
    return v;
  for (Value operand : def->getOperands())
    cloneValueBeforeScope(builder, scope, operand, mapping);
  Operation *cloned = builder.clone(*def, mapping);
  return cloned->getResult(0);
}

std::optional<InlineFindEndGuard>
matchInlineFindEndScope(cir::ScopeOp scope, SymbolTable &symbols,
                        const LibraryModel *follyModel) {
  if (!scope || scope.getNumResults() != 1 ||
      !isa<cir::BoolType>(scope.getResult(0).getType()) ||
      !scope.getScopeRegion().hasOneBlock() || isInExceptionRegion(scope))
    return std::nullopt;

  Block &blk = scope.getScopeRegion().front();
  auto yield =
      dyn_cast<cir::YieldOp>(blk.getTerminator()); // debug-ops: terminator
  if (!yield || yield.getNumOperands() != 1)
    return std::nullopt;

  DenseSet<Operation *> localAllocas;
  cir::CallOp findCall, endCall, cmpCall;
  cir::FuncOp endCalleeFn, cmpCalleeFn;
  const clang::CXXMethodDecl *findMD = nullptr;
  const clang::FunctionDecl *cmpFD = nullptr;
  const clang::CXXRecordDecl *findRD = nullptr;
  clang::QualType findKeyParamTy;
  bool isF14 = false;
  bool cmpIsEq = false;

  for (Operation &op : blk) {
    if (cir::isDebugOp(&op) ||
        isa<cir::LifetimeStartOp, cir::LifetimeEndOp, cir::YieldOp>(&op))
      continue;
    if (auto alloca = dyn_cast<cir::AllocaOp>(&op)) {
      localAllocas.insert(alloca);
      continue;
    }
    if (auto un = dyn_cast<cir::UnaryOp>(&op)) {
      if (un.getKind() != cir::UnaryOpKind::Not)
        return std::nullopt;
      continue;
    }
    if (isa<cir::CastOp, cir::BaseClassAddrOp, cir::GetMemberOp,
            cir::GetElementOp, cir::PtrStrideOp, cir::ConstantOp>(&op))
      continue;
    if (auto ld = dyn_cast<cir::LoadOp>(&op)) {
      if (ld.getIsVolatile() || ld.getMemOrder())
        return std::nullopt;
      auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || !(isSingleStoreUnescapedSlot(slot, nullptr) ||
                     isUnescapedScalarSlot(slot)))
        return std::nullopt;
      continue;
    }
    if (auto st = dyn_cast<cir::StoreOp>(&op)) {
      if (st.getIsVolatile() || st.getMemOrder())
        return std::nullopt;
      Operation *dst = st.getAddr().getDefiningOp();
      if (!dst || !localAllocas.contains(dst))
        return std::nullopt;
      continue;
    }
    auto call = dyn_cast<cir::CallOp>(&op);
    if (!call || call.isIndirect() || call.getException() ||
        !call.getCleanup().empty())
      return std::nullopt;
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    const clang::FunctionDecl *fd = callee ? getFunctionDecl(callee) : nullptr;
    if (!fd)
      return std::nullopt;

    if (const auto *md = llvm::dyn_cast<clang::CXXMethodDecl>(fd);
        md && !md->isStatic() && md->getIdentifier()) {
      StringRef nm = md->getName();
      const clang::CXXRecordDecl *rd = md->getParent();
      if (nm == "find" && md->getNumParams() == 1 &&
          call.getArgOperands().size() == 2 && call.getNumResults() == 1 &&
          !findCall && isVettedUniqueAssocRecord(rd, follyModel != nullptr)) {
        clang::QualType paramTy = md->getParamDecl(0)->getType();
        bool f14 = isF14BasicMapRecord(rd) || isF14BasicSetRecord(rd);
        if (f14) {
          const clang::CXXRecordDecl *findOwner = nullptr;
          if (!follyModel ||
              !cir::stdlib::isPrimaryTemplateClassOp(fd, findOwner) ||
              findOwner->getCanonicalDecl() != rd->getCanonicalDecl())
            return std::nullopt;
          auto tag = follyModel->classify(fd, /*stage=*/false);
          if (!tag)
            return std::nullopt;
          StdCallInfo info{};
          info.callee = callee;
          info.family = tag->family;
          info.member = tag->member;
          if (!follyModel->runsNoProgramCode(info))
            return std::nullopt;
        }
        findCall = call;
        findMD = md;
        findRD = rd;
        findKeyParamTy = paramTy;
        isF14 = f14;
        continue;
      }
      bool isF14EndRec =
          follyModel && (isF14BasicMapRecord(rd) || isF14BasicSetRecord(rd) ||
                         isF14VectorImplRecord(rd));
      bool okEndRec =
          isVettedUniqueAssocRecord(rd, follyModel != nullptr) || isF14EndRec;
      if (okEndRec && isF14EndRec) {
        const clang::CXXRecordDecl *endOwner = nullptr;
        if (!cir::stdlib::isPrimaryTemplateClassOp(fd, endOwner) ||
            endOwner->getCanonicalDecl() != rd->getCanonicalDecl())
          okEndRec = false;
      }
      if ((nm == "end" || nm == "cend") && md->getNumParams() == 0 &&
          call.getArgOperands().size() == 1 && call.getNumResults() == 1 &&
          !endCall && okEndRec) {
        endCall = call;
        endCalleeFn = callee;
        continue;
      }
    }
    if (fd &&
        (fd->getOverloadedOperator() == clang::OO_EqualEqual ||
         fd->getOverloadedOperator() == clang::OO_ExclaimEqual) &&
        call.getArgOperands().size() == 2 && call.getNumResults() == 1 &&
        isa<cir::BoolType>(call.getResult().getType()) && !cmpCall) {
      cmpCall = call;
      cmpCalleeFn = callee;
      cmpFD = fd;
      cmpIsEq = (fd->getOverloadedOperator() == clang::OO_EqualEqual);
      continue;
    }
    return std::nullopt;
  }

  if (!findCall || !endCall || !cmpCall || !findRD || !findMD || !cmpFD)
    return std::nullopt;

  // Verify `cmpFD` is a vetted iterator equality operator for `findMD`'s exact
  // iterator record (not an unrelated operator in `std`/`folly`).
  const clang::CXXRecordDecl *iterRD =
      findMD->getReturnType()->getAsCXXRecordDecl();
  if (!isVettedIterEqOperator(cmpFD, iterRD))
    return std::nullopt;

  // Verify `endCall` belongs to the exact same container record and object, and
  // returns the exact same iterator type as `findCall`.
  const auto *endMD = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
      getFunctionDecl(endCalleeFn));
  if (!endMD)
    return std::nullopt;
  bool sameOrDerivedEnd =
      endMD->getParent()->getCanonicalDecl() == findRD->getCanonicalDecl() ||
      (isF14 && endMD->getParent()->hasDefinition() &&
       findRD->hasDefinition() && endMD->getParent()->isDerivedFrom(findRD));
  if (!sameOrDerivedEnd)
    return std::nullopt;
  if (isF14) {
    if (!follyModel)
      return std::nullopt;
    auto vetF14Fn = [&](const clang::FunctionDecl *fdecl,
                        cir::FuncOp fnOp) -> bool {
      auto tag = follyModel->classify(fdecl, /*stage=*/false);
      if (!tag)
        return false;
      StdCallInfo info{};
      info.callee = fnOp;
      info.family = tag->family;
      info.member = tag->member;
      return follyModel->runsNoProgramCode(info);
    };
    if (!vetF14Fn(endMD, endCalleeFn))
      return std::nullopt;
    // Identify `IteratorFacade`'s hidden friend or `F14*Iter`'s own member/
    // hidden friend by exact class ownership (never by namespace alone, so a
    // side-effecting `operator!=`/`==` in a reopened `folly::detail` or
    // `folly::f14::detail` cannot bypass `vetF14Fn`).
    bool isVettedF14IterCmp =
        cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            iterRD, {"folly", "f14", "detail"}) &&
        isVettedFollyIterClassOp(cmpFD, iterRD);
    if (!isVettedF14IterCmp && !vetF14Fn(cmpFD, cmpCalleeFn))
      return std::nullopt;
  }
  Type iterTy = findCall.getResult().getType();
  if (endCall.getResult().getType() != iterTy)
    return std::nullopt;
  if (!isF14 && findCall.getArgOperands()[0].getType() !=
                    endCall.getArgOperands()[0].getType())
    return std::nullopt;
  Value cFindMap = canonicalObjVal(findCall.getArgOperands()[0]);
  Value cEndMap = canonicalObjVal(endCall.getArgOperands()[0]);
  SmallVector<cir::AllocaOp, 4> ifeSlots;
  if (!cFindMap || (cFindMap != cEndMap &&
                    !samePureExpr(findCall.getArgOperands()[0],
                                  endCall.getArgOperands()[0], ifeSlots)))
    return std::nullopt;

  // Verify `cmpCall` compares the two scope-local unescaped temp allocas
  // holding `findCall` and `endCall` (in either order) and neither escapes.
  auto iterPtrTy = cir::PointerType::get(iterTy);
  Value c0 = cmpCall.getArgOperands()[0], c1 = cmpCall.getArgOperands()[1];
  if (c0.getType() != iterPtrTy || c1.getType() != iterPtrTy || c0 == c1)
    return std::nullopt;
  auto localTempHolds = [&](Value ptrVal, Value expected) -> bool {
    auto slot = ptrVal.getDefiningOp<cir::AllocaOp>();
    if (!slot || !localAllocas.contains(slot))
      return false;
    bool sawStore = false;
    bool sawCmp = false;
    for (Operation *u : cir::nonDebugUsers(slot.getResult())) {
      if (auto st = dyn_cast<cir::StoreOp>(u)) {
        if (st.getAddr() == slot.getResult() && st.getValue() == expected &&
            !sawStore)
          sawStore = true;
        else
          return false;
      } else if (u == cmpCall.getOperation()) {
        sawCmp = true;
      } else if (isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u)) {
        continue;
      } else {
        return false;
      }
    }
    return sawStore && sawCmp;
  };
  bool orderAB = localTempHolds(c0, findCall.getResult()) &&
                 localTempHolds(c1, endCall.getResult());
  bool orderBA = localTempHolds(c0, endCall.getResult()) &&
                 localTempHolds(c1, findCall.getResult());
  if (!orderAB && !orderBA)
    return std::nullopt;

  // Trace `yield` back through unary `not` to `cmpCall`.
  bool inverted = false;
  Value cur = yield.getOperand(0);
  while (auto un = cur.getDefiningOp<cir::UnaryOp>()) {
    if (un.getKind() != cir::UnaryOpKind::Not)
      return std::nullopt;
    inverted = !inverted;
    cur = un.getInput();
  }
  if (cur != cmpCall.getResult())
    return std::nullopt;
  bool eqMeansNotFound = cmpIsEq ? !inverted : inverted;

  // Verify `findCall`'s map and key operands can be hoisted outside `scope`.
  auto extractHoistable = [&](Value v, Value &outerVal,
                              cir::AllocaOp &outerSlot, cir::PointerType *bcaTy,
                              APInt *bcaOffset, bool *hasBca) -> bool {
    if (hasBca)
      *hasBca = false;
    Operation *def = v.getDefiningOp();
    if (!def || !scope->isAncestor(def)) {
      outerVal = v;
      outerSlot = {};
      return true;
    }
    if (auto bca = dyn_cast<cir::BaseClassAddrOp>(def);
        bca && bcaTy && bcaOffset && hasBca) {
      *bcaTy = cast<cir::PointerType>(bca.getType());
      *bcaOffset = bca.getOffset();
      *hasBca = true;
      v = bca.getDerivedAddr();
      def = v.getDefiningOp();
      if (!def || !scope->isAncestor(def)) {
        outerVal = v;
        outerSlot = {};
        return true;
      }
    }
    if (auto ld = dyn_cast<cir::LoadOp>(def)) {
      if (auto slot = ld.getAddr().getDefiningOp<cir::AllocaOp>();
          slot && !scope->isAncestor(slot)) {
        outerVal = {};
        outerSlot = slot;
        return true;
      }
    }
    return false;
  };

  InlineFindEndGuard g;
  g.scope = scope;
  g.findCall = findCall;
  g.endCall = endCall;
  g.cmpCall = cmpCall;
  g.record = findRD;
  g.keyParamTy = findKeyParamTy;
  g.iterTy = iterTy;
  g.eqMeansNotFound = eqMeansNotFound;
  g.isF14 = isF14;
  if (!extractHoistable(findCall.getArgOperands()[0], g.outerMapVal,
                        g.outerMapSlot, &g.outerMapBcaTy, &g.outerMapBcaOffset,
                        &g.hasOuterMapBca)) {
    if (!canHoistValueFromScope(findCall.getArgOperands()[0], scope,
                                localAllocas))
      return std::nullopt;
    g.cloneMapFromScope = true;
  }
  if (!extractHoistable(findCall.getArgOperands()[1], g.outerKeyVal,
                        g.outerKeySlot, nullptr, nullptr, nullptr)) {
    if (!canHoistValueFromScope(findCall.getArgOperands()[1], scope,
                                localAllocas))
      return std::nullopt;
    g.cloneKeyFromScope = true;
  }
  return g;
}

/// True when storing into a value pointer derived from `valPtrTy` (`V *`)
/// cannot modify the key `kArg` (canonical type `kParamTy`):
/// - True when `kSlot` is an unescaped local alloca (e.g. by-value key);
/// - True when `kParamTy` is a record type (`std::string`/`std::string_view`)
///   and `valPtrTy` points to a non-char scalar (`int16+`/`float`/`double`/
///   `bool`), or a struct whose members are all non-char scalars (cannot
///   contain or legally alias the key object).
bool isPureNonCharScalarOrStruct(Type ty, unsigned depth = 0) {
  if (depth >= 4)
    return false;
  if (auto it = dyn_cast<cir::IntType>(ty))
    return it.getWidth() >= 16;
  if (isa<cir::SingleType, cir::DoubleType, cir::BoolType>(ty))
    return true;
  if (auto rec = dyn_cast<cir::RecordType>(ty);
      rec && !rec.isUnion() && !rec.getMembers().empty()) {
    for (Type m : rec.getMembers())
      if (!isPureNonCharScalarOrStruct(m, depth + 1))
        return false;
    return true;
  }
  return false;
}

bool mapValWriteCannotModifyKey(Value domKeyArg, clang::QualType kParamTy,
                                Type valPtrTy) {
  if (kParamTy.isNull())
    return false;
  auto ptrTy = dyn_cast<cir::PointerType>(valPtrTy);
  if (!ptrTy)
    return false;
  clang::QualType kTy = kParamTy.getNonReferenceType().getCanonicalType();
  // Branch 1: `domKeyArg` is directly a local stack value `cir.alloca` holding
  // a pure built-in arithmetic or enum scalar (no pointer indirection, cannot
  // alias any external/heap mapped value; NEVER `std::string_view`,
  // `folly::Range`, `std::span`, pointers, or arbitrary structs). A vetted map
  // using `std::allocator` stores its mapped values on the heap, disjoint from
  // any local stack scalar alloca.
  if (auto keyAlloca = domKeyArg.getDefiningOp<cir::AllocaOp>();
      keyAlloca && !isa<cir::PointerType>(keyAlloca.getAllocaType()) &&
      (kTy->isArithmeticType() || kTy->isEnumeralType()))
    return true;
  // Branch 2 (for both local allocas and reference/indexed keys): safe ONLY
  // when `kTy` is a proven-owning string (`std::basic_string`,
  // `std::__cxx11::basic_string`, or `folly::basic_fbstring`) and `valPtrTy`
  // points to a pure non-char scalar (width >= 16) or a flat struct of
  // non-char scalars (cannot alias the string object or its owned buffer).
  const auto *kRD = kTy->getAsCXXRecordDecl();
  bool isOwningString =
      kRD && (primaryStdSpec(kTy, "basic_string") != nullptr ||
              cir::stdlib::isPrimaryClassTemplateInstInNamespace(
                  kRD, {"std", "__cxx11"}, "basic_string") ||
              cir::stdlib::isPrimaryClassTemplateInstInNamespace(
                  kRD, {"folly"}, "basic_fbstring"));
  return isOwningString && isPureNonCharScalarOrStruct(ptrTy.getPointee());
}

/// True when `addr` is derived purely from `rootPtr` (via `GetMemberOp`,
/// `BaseClassAddrOp`, `PtrStrideOp`, `GetElementOp`, `CastOp(bitcast)`).
bool isDerivedFromPtr(Value addr, Value rootPtr, unsigned depth = 0) {
  if (!addr || !rootPtr || depth >= 16)
    return false;
  if (addr == rootPtr)
    return true;
  Operation *def = addr.getDefiningOp();
  if (!def)
    return false;
  if (auto gm = dyn_cast<cir::GetMemberOp>(def))
    return isDerivedFromPtr(gm.getAddr(), rootPtr, depth + 1);
  if (auto bca = dyn_cast<cir::BaseClassAddrOp>(def))
    return isDerivedFromPtr(bca.getDerivedAddr(), rootPtr, depth + 1);
  if (auto ge = dyn_cast<cir::GetElementOp>(def))
    return isDerivedFromPtr(ge.getBase(), rootPtr, depth + 1);
  if (auto ps = dyn_cast<cir::PtrStrideOp>(def))
    return isDerivedFromPtr(ps.getBase(), rootPtr, depth + 1);
  if (auto c = dyn_cast<cir::CastOp>(def);
      c && c.getKind() == cir::CastKind::bitcast)
    return isDerivedFromPtr(c.getSrc(), rootPtr, depth + 1);
  return false;
}

/// Extracts all guard ops (either `contains`/`count` `cir.call` or inline
/// `cir.scope { find(k) != end() }`) proven positive by `cond == truth`.
void extractPositiveMapGuards(
    Value cond, bool truth, const DenseMap<Operation *, F14GuardDesc> &guards,
    const DenseMap<Operation *, InlineFindEndGuard> &inlineFindGuards,
    SmallVectorImpl<Operation *> &out, unsigned depth = 0) {
  if (depth > 8 || !cond)
    return;
  if (auto ex = cond.getDefiningOp<cir::ExpectOp>()) {
    extractPositiveMapGuards(ex.getVal(), truth, guards, inlineFindGuards, out,
                             depth + 1);
    return;
  }
  if (auto un = cond.getDefiningOp<cir::UnaryOp>();
      un && un.getKind() == cir::UnaryOpKind::Not) {
    extractPositiveMapGuards(un.getInput(), !truth, guards, inlineFindGuards,
                             out, depth + 1);
    return;
  }
  if (auto sc = cond.getDefiningOp<cir::ScopeOp>()) {
    if (auto it = inlineFindGuards.find(sc); it != inlineFindGuards.end()) {
      // `eqMeansNotFound`: `sc == false` proves FOUND; otherwise `sc == true`.
      if (truth == !it->second.eqMeansNotFound)
        out.push_back(sc);
    }
    return;
  }
  if (auto tern = cond.getDefiningOp<cir::TernaryOp>();
      tern && tern.getNumResults() == 1 &&
      isa<cir::BoolType>(tern.getResult().getType())) {
    if (truth && tern.getFalseRegion().hasOneBlock()) {
      auto fy =
          dyn_cast<cir::YieldOp>(tern.getFalseRegion()
                                     .front()
                                     .getTerminator()); // debug-ops: terminator
      if (fy && fy.getNumOperands() == 1) {
        if (auto c = fy.getOperand(0).getDefiningOp<cir::ConstantOp>()) {
          if (auto b = dyn_cast<cir::BoolAttr>(c.getValue());
              b && !b.getValue()) {
            // `A && B` is true => both `A` and `B` are true!
            extractPositiveMapGuards(tern.getCond(), true, guards,
                                     inlineFindGuards, out, depth + 1);
            if (tern.getTrueRegion().hasOneBlock()) {
              auto ty = dyn_cast<cir::YieldOp>(
                  tern.getTrueRegion()
                      .front()
                      .getTerminator()); // debug-ops: terminator
              if (ty && ty.getNumOperands() == 1)
                extractPositiveMapGuards(ty.getOperand(0), true, guards,
                                         inlineFindGuards, out, depth + 1);
            }
          }
        }
      }
    }
    return;
  }
  if (!truth) {
    // When `truth == false`, `count(k) == 0` / `count(k) <= 0` / `count(k) < 1`
    // being false proves `count(k) >= 1` (key is present!).
    if (auto cmp = cond.getDefiningOp<cir::CmpOp>()) {
      auto matchNegCountCmp = [&](Value callSide, Value constSide,
                                  cir::CmpOpKind k) -> cir::CallOp {
        auto call = callSide.getDefiningOp<cir::CallOp>();
        if (!call)
          return {};
        auto it = guards.find(call);
        if (it == guards.end() || !it->second.isCount)
          return {};
        auto c = constSide.getDefiningOp<cir::ConstantOp>();
        auto ia = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
        if (!ia)
          return {};
        int64_t val = ia.getValue().getSExtValue();
        if ((k == cir::CmpOpKind::eq && val == 0) ||
            (k == cir::CmpOpKind::le && val == 0) ||
            (k == cir::CmpOpKind::lt && val == 1))
          return call;
        return {};
      };
      auto flipKind = [](cir::CmpOpKind k) {
        switch (k) {
        case cir::CmpOpKind::lt:
          return cir::CmpOpKind::gt;
        case cir::CmpOpKind::le:
          return cir::CmpOpKind::ge;
        case cir::CmpOpKind::gt:
          return cir::CmpOpKind::lt;
        case cir::CmpOpKind::ge:
          return cir::CmpOpKind::le;
        default:
          return k;
        }
      };
      if (cir::CallOp c =
              matchNegCountCmp(cmp.getLhs(), cmp.getRhs(), cmp.getKind()))
        out.push_back(c);
      else if (cir::CallOp c = matchNegCountCmp(cmp.getRhs(), cmp.getLhs(),
                                                flipKind(cmp.getKind())))
        out.push_back(c);
    }
    return;
  }

  // Direct `m.contains(k)` call.
  if (auto call = cond.getDefiningOp<cir::CallOp>()) {
    if (auto it = guards.find(call); it != guards.end() && !it->second.isCount)
      out.push_back(call);
    return;
  }

  // `cir.cast int_to_bool %count` -> `count(k) != 0`.
  if (auto castOp = cond.getDefiningOp<cir::CastOp>();
      castOp && castOp.getKind() == cir::CastKind::int_to_bool) {
    if (auto call = castOp.getSrc().getDefiningOp<cir::CallOp>())
      if (auto it = guards.find(call); it != guards.end() && it->second.isCount)
        out.push_back(call);
    return;
  }

  // `count(k) != 0`, `count(k) > 0`, `count(k) == 1`, `0 < count(k)`, etc.
  if (auto cmp = cond.getDefiningOp<cir::CmpOp>()) {
    auto matchCountCmp = [&](Value callSide, Value constSide,
                             cir::CmpOpKind k) -> cir::CallOp {
      auto call = callSide.getDefiningOp<cir::CallOp>();
      if (!call)
        return {};
      auto it = guards.find(call);
      if (it == guards.end() || !it->second.isCount)
        return {};
      auto c = constSide.getDefiningOp<cir::ConstantOp>();
      auto ia = c ? dyn_cast<cir::IntAttr>(c.getValue()) : cir::IntAttr();
      if (!ia)
        return {};
      int64_t val = ia.getValue().getSExtValue();
      if ((k == cir::CmpOpKind::ne && val == 0) ||
          (k == cir::CmpOpKind::gt && val == 0) ||
          (k == cir::CmpOpKind::ge && val == 1) ||
          (k == cir::CmpOpKind::eq && val == 1))
        return call;
      return {};
    };
    auto flipKind = [](cir::CmpOpKind k) {
      switch (k) {
      case cir::CmpOpKind::lt:
        return cir::CmpOpKind::gt;
      case cir::CmpOpKind::le:
        return cir::CmpOpKind::ge;
      case cir::CmpOpKind::gt:
        return cir::CmpOpKind::lt;
      case cir::CmpOpKind::ge:
        return cir::CmpOpKind::le;
      default:
        return k;
      }
    };
    if (cir::CallOp c =
            matchCountCmp(cmp.getLhs(), cmp.getRhs(), cmp.getKind()))
      out.push_back(c);
    else if (cir::CallOp c = matchCountCmp(cmp.getRhs(), cmp.getLhs(),
                                           flipKind(cmp.getKind())))
      out.push_back(c);
  }
}

//===----------------------------------------------------------------------===//
// One `folly::F14` hash shared by lookups of one key in several containers
//===----------------------------------------------------------------------===//

struct F14PrehashDesc {
  SmallVector<cir::FuncOp, 4> chain;
  cir::FuncOp computeHashFn;
  cir::PointerType tablePtrTy;
  uint64_t tableIdx = 0;
  Type hashPairTy;
  clang::QualType canonKeyTy;
  clang::QualType canonHasherTy;
  clang::QualType canonLookupTy;
  bool isStaticAtHelper = false;
};

static bool isTotalStringishLookupType(clang::QualType qt) {
  if (qt.isNull())
    return false;
  const auto *rd = qt.getCanonicalType()->getAsCXXRecordDecl();
  if (!rd)
    return false;
  return primaryStdSpec(qt, "basic_string") != nullptr ||
         primaryStdSpec(qt, "basic_string_view") != nullptr ||
         cir::stdlib::isPrimaryClassTemplateInstInNamespace(
             rd, {"std", "__cxx11"}, "basic_string") ||
         cir::stdlib::isPrimaryClassTemplateInstInNamespace(rd, {"folly"},
                                                            "basic_fbstring") ||
         cir::stdlib::isPrimaryClassTemplateInstInNamespace(rd, {"folly"},
                                                            "Range");
}

static bool extractF14KeyAndHasher(const clang::CXXRecordDecl *mapOrSetRD,
                                   clang::QualType &outKey,
                                   clang::QualType &outHasher) {
  auto *spec = llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
      mapOrSetRD);
  if (!spec || spec->getTemplateArgs().size() < 1 ||
      spec->getTemplateArgs()[0].getKind() != clang::TemplateArgument::Type)
    return false;
  auto *polSpec =
      llvm::dyn_cast_or_null<clang::ClassTemplateSpecializationDecl>(
          spec->getTemplateArgs()[0].getAsType()->getAsCXXRecordDecl());
  if (!polSpec || polSpec->getTemplateArgs().size() < 4)
    return false;
  if (polSpec->getTemplateArgs()[0].getKind() !=
          clang::TemplateArgument::Type ||
      polSpec->getTemplateArgs()[2].getKind() != clang::TemplateArgument::Type)
    return false;
  outKey = polSpec->getTemplateArgs()[0]
               .getAsType()
               .getCanonicalType()
               .getUnqualifiedType();
  outHasher = polSpec->getTemplateArgs()[2]
                  .getAsType()
                  .getCanonicalType()
                  .getUnqualifiedType();
  return true;
}

static cir::FuncOp findSingleComputeHashInTableFind(cir::FuncOp tableFindFn,
                                                    SymbolTable &symbols) {
  if (tableFindFn.isDeclaration() ||
      tableFindFn.getBody().empty()) // debug-ops: body check
    return {};
  cir::FuncOp chFn;
  unsigned count = 0;
  tableFindFn.getBody().walk([&](cir::CallOp c) {
    if (!c.getCalleeAttr())
      return;
    auto callee = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!cmd || !cmd->getIdentifier() || cmd->getName() != "computeHash")
      return;
    if (!cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            cmd->getParent(), {"folly", "f14", "detail"}, "F14Table") ||
        !cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()))
      return;
    if (c.getArgOperands().size() == 2 && c.getNumResults() == 1) {
      chFn = callee;
      ++count;
    }
  });
  return count == 1 ? chFn : cir::FuncOp{};
}

static bool matchDirectTableFindCall(cir::FuncOp fn, SymbolTable &symbols,
                                     cir::FuncOp &outTableFind,
                                     cir::PointerType &outTablePtrTy,
                                     uint64_t &outTableIdx) {
  if (fn.isDeclaration() || fn.getBody().empty()) // debug-ops: body check
    return false;
  cir::FuncOp found;
  cir::PointerType tpt;
  uint64_t tidx = 0;
  unsigned nFind = 0;
  fn.getBody().walk([&](cir::CallOp c) {
    if (!c.getCalleeAttr())
      return;
    auto callee = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!cmd || !cmd->getIdentifier() || cmd->getName() != "find")
      return;
    if (!cir::stdlib::isPrimaryClassTemplateInstInNamespace(
            cmd->getParent(), {"folly", "f14", "detail"}, "F14Table") ||
        !cir::stdlib::isVettedLibraryMember(cmd, cmd->getParent()))
      return;
    if (c.getArgOperands().size() == 2 && c.getNumResults() == 1) {
      auto gm = c.getArgOperands()[0].getDefiningOp<cir::GetMemberOp>();
      if (gm && gm.getName() == "table_" && isParamValue(gm.getAddr(), fn, 0) &&
          isParamValue(c.getArgOperands()[1], fn, 1)) {
        found = callee;
        tpt = dyn_cast<cir::PointerType>(gm.getType());
        tidx = gm.getIndexAttr().getZExtValue();
        ++nFind;
      }
    }
  });
  if (nFind != 1 || !found || !tpt)
    return false;
  outTableFind = found;
  outTablePtrTy = tpt;
  outTableIdx = tidx;
  return true;
}

static bool traceToTableFind(cir::FuncOp cur, const clang::CXXRecordDecl *rd,
                             SymbolTable &symbols,
                             SmallVectorImpl<cir::FuncOp> &chain,
                             cir::PointerType &tablePtrTy, uint64_t &tableIdx,
                             unsigned depth = 0) {
  if (depth > 4 || cur.isDeclaration() ||
      cur.getBody().empty()) // debug-ops: body check
    return false;
  chain.push_back(cur);
  cir::FuncOp tf;
  if (matchDirectTableFindCall(cur, symbols, tf, tablePtrTy, tableIdx)) {
    chain.push_back(tf);
    return true;
  }
  cir::FuncOp nextFn;
  unsigned nNext = 0;
  cur.getBody().walk([&](cir::CallOp c) {
    if (!c.getCalleeAttr() || c.getArgOperands().size() != 2)
      return;
    auto callee = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
    auto *cmd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
        callee ? getFunctionDecl(callee) : nullptr);
    if (!cmd || !cmd->getIdentifier())
      return;
    llvm::StringRef nm = cmd->getName();
    if ((nm == "at" || nm == "find" || nm == "contains") &&
        cmd->getParent()->getCanonicalDecl() == rd->getCanonicalDecl() &&
        cir::stdlib::isVettedLibraryMember(cmd, rd)) {
      if (isParamValue(c.getArgOperands()[0], cur, 0) &&
          isParamValue(c.getArgOperands()[1], cur, 1)) {
        nextFn = callee;
        ++nNext;
      }
    }
  });
  if (nNext == 1 && nextFn &&
      traceToTableFind(nextFn, rd, symbols, chain, tablePtrTy, tableIdx,
                       depth + 1))
    return true;
  chain.pop_back();
  return false;
}

static std::optional<F14PrehashDesc>
extractF14PrehashDesc(cir::FuncOp fn, const LibraryModel *follyModel,
                      SymbolTable &symbols) {
  if (!follyModel || fn.isDeclaration() ||
      fn.getBody().empty()) // debug-ops: body check
    return std::nullopt;
  const clang::FunctionDecl *fd = getFunctionDecl(fn);
  auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
  if (!md || !md->getIdentifier() || md->isStatic() ||
      md->getNumParams() != 1 || fn.getFunctionType().getNumInputs() != 2)
    return std::nullopt;
  llvm::StringRef nm = md->getName();
  if (nm != "at" && nm != "find" && nm != "contains")
    return std::nullopt;
  const clang::CXXRecordDecl *rd = md->getParent();
  if (!isF14BasicMapRecord(rd) && !isF14BasicSetRecord(rd))
    return std::nullopt;
  if (!cir::stdlib::isVettedLibraryMember(fd, rd))
    return std::nullopt;

  clang::QualType lookupArg = md->getParamDecl(0)
                                  ->getType()
                                  .getNonReferenceType()
                                  .getCanonicalType()
                                  .getUnqualifiedType();
  if (!isTotalStringishLookupType(lookupArg))
    return std::nullopt;

  clang::QualType canonKey, canonHasher;
  if (!extractF14KeyAndHasher(rd, canonKey, canonHasher))
    return std::nullopt;
  if (!isTotalStringishLookupType(canonKey))
    return std::nullopt;

  F14PrehashDesc desc;
  if (!traceToTableFind(fn, rd, symbols, desc.chain, desc.tablePtrTy,
                        desc.tableIdx) ||
      desc.chain.size() < 2) {
    return std::nullopt;
  }
  cir::FuncOp directLookupFn = desc.chain[desc.chain.size() - 2];
  const clang::FunctionDecl *dfd = getFunctionDecl(directLookupFn);
  auto tag = dfd ? follyModel->classify(dfd, /*stage=*/false) : std::nullopt;
  if (!tag ||
      (tag->member != StdMember::Find && tag->member != StdMember::Contains &&
       tag->member != StdMember::Count))
    return std::nullopt;
  StdCallInfo info{};
  info.callee = directLookupFn;
  info.family = tag->family;
  info.member = tag->member;
  if (!follyModel->runsNoProgramCode(info))
    return std::nullopt;
  cir::FuncOp tableFindFn = desc.chain.back();
  cir::FuncOp chFn = findSingleComputeHashInTableFind(tableFindFn, symbols);
  if (!chFn)
    return std::nullopt;
  Type hpTy = chFn.getFunctionType().getReturnType();
  auto hpRec = dyn_cast<cir::RecordType>(hpTy);
  if (!hpRec || hpRec.getMembers().size() != 2)
    return std::nullopt;

  desc.computeHashFn = chFn;
  desc.hashPairTy = hpTy;
  desc.canonKeyTy = canonKey;
  desc.canonHasherTy = canonHasher;
  desc.canonLookupTy = lookupArg;
  return desc;
}

static cir::FuncOp cloneWithPrehashedArg(ModuleOp mod, SymbolTable &symbols,
                                         cir::FuncOp origFn, Type hpTy,
                                         cir::FuncOp targetCallee,
                                         cir::FuncOp replacementCallee,
                                         unsigned &counter) {
  auto cloned = cast<cir::FuncOp>(origFn->clone());
  std::string newName =
      ("__cir_f14_ph_" + std::to_string(counter++) + "_" + origFn.getSymName())
          .str();
  cloned.setSymName(newName);
  cloned.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
  cloned.setComdat(false);
  cloned.setDsoLocal(true);
  cloned->removeAttr("cir.ast");

  cir::FuncType origFT = cloned.getFunctionType();
  SmallVector<Type, 4> newInputs(origFT.getInputs().begin(),
                                 origFT.getInputs().end());
  newInputs.push_back(hpTy);
  auto newFT =
      cir::FuncType::get(newInputs, origFT.getReturnType(), origFT.isVarArg());
  cloned.setFunctionType(newFT);
  if (auto argAttrs = cloned.getArgAttrsAttr()) {
    SmallVector<Attribute, 4> attrs(argAttrs.begin(), argAttrs.end());
    attrs.push_back(DictionaryAttr::get(mod.getContext()));
    cloned.setArgAttrsAttr(ArrayAttr::get(mod.getContext(), attrs));
  }

  Block &entry = cloned.getBody().front();
  Value hpArg = entry.addArgument(hpTy, origFn.getLoc());

  SmallVector<cir::CallOp, 2> toReplace;
  cloned.getBody().walk([&](cir::CallOp c) {
    if (c.getCalleeAttr() &&
        c.getCalleeAttr().getValue() == targetCallee.getSymName())
      toReplace.push_back(c);
  });
  if (toReplace.size() != 1) {
    cloned->erase();
    return {};
  }
  cir::CallOp targetCall = toReplace[0];
  OpBuilder b(targetCall);
  if (!replacementCallee) {
    targetCall.getResult().replaceAllUsesWith(hpArg);
    cir::eraseWithDebugUses(targetCall);
  } else {
    SmallVector<Value, 4> args(targetCall.getArgOperands().begin(),
                               targetCall.getArgOperands().end());
    args.push_back(hpArg);
    auto newCall = cir::CallOp::create(
        b, targetCall.getLoc(),
        FlatSymbolRefAttr::get(replacementCallee.getSymNameAttr()),
        targetCall.getResult().getType(), args);
    targetCall.getResult().replaceAllUsesWith(newCall.getResult());
    cir::eraseWithDebugUses(targetCall);
  }

  // A clone that only forwards to the next clone in the chain must inline into
  // its caller, or the hash pair crosses a call boundary by value and the
  // shared hash costs more than it saves.
  if (cloned.getInlineKind() != cir::InlineKind::NoInline &&
      cloned.getBody().hasOneBlock()) {
    unsigned numOps = 0, numCalls = 0;
    bool hasRegions = false;
    for (Operation &op : cloned.getBody().front()) {
      if (cir::isDebugOp(&op))
        continue;
      ++numOps;
      if (auto call = dyn_cast<cir::CallOp>(op)) {
        ++numCalls;
        hasRegions |= !call.getCleanup().empty();
        continue;
      }
      hasRegions |= op.getNumRegions() != 0;
    }
    if (!hasRegions && numCalls == 1 && numOps <= 16)
      cloned.setInlineKind(cir::InlineKind::AlwaysInline);
  }

  OpBuilder modBuilder(mod.getContext());
  modBuilder.setInsertionPointToEnd(mod.getBody());
  modBuilder.insert(cloned);
  symbols.insert(cloned);
  return cloned;
}

class MapLookupOptPass : public impl::MapLookupOptBase<MapLookupOptPass> {
public:
  using impl::MapLookupOptBase<MapLookupOptPass>::MapLookupOptBase;
  explicit MapLookupOptPass(clang::ASTContext *ctx) : astCtx(ctx) {}

  void runOnOperation() override {
    ModuleOp module = getOperation();
    std::unique_ptr<LibraryModel> ownedFolly;
    const LibraryModel *follyModel = findFollyModel(ownedFolly);
    if (!follyModel)
      return;
    SymbolTable symbols(module);
    DataLayout dl(module);

    // Step 1: Discover verified F14 and std::{unordered_,}map `contains`/
    // `count` guard functions and `at`/`operator[]` access functions.
    DenseMap<Operation *, F14GuardDesc> guardFns;
    DenseMap<Operation *, F14AccessDesc> accessFns;

    SmallVector<cir::FuncOp> allFuncs;
    for (cir::FuncOp fn : module.getOps<cir::FuncOp>())
      if (!fn.isDeclaration())
        allFuncs.push_back(fn);

    // Pass 1a: `F14BasicMap::contains(key)` and `std::{unordered_,}map::
    // {contains,count}(key)`.
    DenseMap<Operation *, F14GuardDesc> containsFns;
    for (cir::FuncOp fn : allFuncs) {
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic())
        continue;
      if (follyModel && isF14BasicMapRecord(md->getParent())) {
        auto tag = follyModel->classify(fd, /*stage=*/false);
        if (!tag || tag->member != StdMember::Contains)
          continue;
        StdCallInfo info{};
        info.callee = fn;
        info.family = tag->family;
        info.member = tag->member;
        if (!follyModel->runsNoProgramCode(info))
          continue;
        if (auto desc = extractFromContains(fn, md->getParent(), symbols)) {
          containsFns[fn] = *desc;
          guardFns[fn] = *desc;
        }
      } else if (isVettedStdMapRecord(md->getParent()) &&
                 md->getNumParams() == 1 && md->getIdentifier() &&
                 cir::stdlib::isVettedLibraryMember(fd, md->getParent())) {
        llvm::StringRef nm = md->getName();
        if (nm == "contains" || nm == "count") {
          if (auto desc = extractStdMapGuard(fn, md->getParent(), nm == "count",
                                             symbols, dl))
            guardFns[fn] = *desc;
        }
      } else if (follyModel && isF14BasicSetRecord(md->getParent()) &&
                 md->getNumParams() == 1 && md->getIdentifier() &&
                 cir::stdlib::isVettedLibraryMember(fd, md->getParent())) {
        auto tag = follyModel->classify(fd, /*stage=*/false);
        if (tag && (tag->member == StdMember::Contains ||
                    tag->member == StdMember::Count)) {
          StdCallInfo info{};
          info.callee = fn;
          info.family = tag->family;
          info.member = tag->member;
          if (follyModel->runsNoProgramCode(info)) {
            F14GuardDesc cseSet;
            cseSet.isStdMap = false;
            cseSet.isCount = (tag->member == StdMember::Count);
            cseSet.mapRecord = md->getParent();
            guardFns[fn] = cseSet;
          }
        }
      } else if (isVettedStdSetRecord(md->getParent()) &&
                 md->getNumParams() == 1 && md->getIdentifier() &&
                 cir::stdlib::isVettedLibraryMember(fd, md->getParent())) {
        llvm::StringRef nm = md->getName();
        if (nm == "contains" || nm == "count") {
          F14GuardDesc cseSet;
          cseSet.isStdMap = true;
          cseSet.isCount = (nm == "count");
          cseSet.mapRecord = md->getParent();
          guardFns[fn] = cseSet;
        }
      }
    }

    // Pass 1b: `F14BasicMap::count(key)` delegating directly to a verified
    // `contains(key)`.
    if (!containsFns.empty()) {
      for (cir::FuncOp fn : allFuncs) {
        const clang::FunctionDecl *fd = getFunctionDecl(fn);
        auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
        if (!follyModel || !md || md->isStatic() ||
            !isF14BasicMapRecord(md->getParent()))
          continue;
        auto tag = follyModel->classify(fd, /*stage=*/false);
        if (!tag || tag->member != StdMember::Count)
          continue;
        StdCallInfo info{};
        info.callee = fn;
        info.family = tag->family;
        info.member = tag->member;
        if (!follyModel->runsNoProgramCode(info))
          continue;
        if (fn.getFunctionType().getNumInputs() != 2 ||
            !isa<cir::IntType>(fn.getFunctionType().getReturnType()))
          continue;
        cir::FuncOp targetContains;
        bool bad = false;
        fn.getBody().walk([&](cir::CallOp c) {
          if (c.isIndirect() || c.getException() || !c.getCleanup().empty()) {
            bad = true;
            return;
          }
          auto callee =
              symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
          if (callee && containsFns.contains(callee) && !targetContains &&
              c.getArgOperands().size() == 2 &&
              isParamValue(c.getArgOperands()[0], fn, 0) &&
              isParamValue(c.getArgOperands()[1], fn, 1)) {
            targetContains = callee;
          } else {
            bad = true;
          }
        });
        if (!bad && targetContains) {
          F14GuardDesc cd = containsFns[targetContains];
          cd.isCount = true;
          guardFns[fn] = cd;
        }
      }
    }

    // Pass 1c: `F14BasicMap` and `std::{unordered_,}map` `at(key)` and
    // `operator[](key)` (also used when a TU uses `find(k) != end()` with no
    // `contains`/`count` guards).
    for (cir::FuncOp fn : allFuncs) {
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || md->getNumParams() != 1)
        continue;
      bool isAt = md->getIdentifier() && md->getName() == "at";
      bool isSubscript = md->getOverloadedOperator() == clang::OO_Subscript;
      bool isFind = md->getIdentifier() && md->getName() == "find";
      if (!isAt && !isSubscript && !isFind)
        continue;
      if (isF14BasicMapRecord(md->getParent())) {
        if (cir::stdlib::isVettedLibraryMember(fd, md->getParent())) {
          if (isFind) {
            if (follyModel) {
              auto tag = follyModel->classify(fd, /*stage=*/false);
              if (tag && tag->member == StdMember::Find) {
                StdCallInfo info{};
                info.callee = fn;
                info.family = tag->family;
                info.member = tag->member;
                if (follyModel->runsNoProgramCode(info)) {
                  if (auto desc =
                          extractF14FindAccess(fn, md->getParent(), symbols))
                    accessFns[fn] = *desc;
                }
              }
            }
          } else if (auto desc =
                         extractAccessDesc(fn, md->getParent(), symbols)) {
            accessFns[fn] = *desc;
          } else if (follyModel) {
            auto tag = follyModel->classify(fd, /*stage=*/false);
            if (tag) {
              StdCallInfo info{};
              info.callee = fn;
              info.family = tag->family;
              info.member = tag->member;
              if (follyModel->runsNoProgramCode(info)) {
                F14AccessDesc cseOnly;
                cseOnly.isStdMap = false;
                cseOnly.mapRecord = md->getParent();
                cseOnly.valPtrTy = fn.getFunctionType().getReturnType();
                accessFns[fn] = cseOnly;
              }
            }
          }
        }
      } else if (isVettedStdMapRecord(md->getParent())) {
        if (cir::stdlib::isVettedLibraryMember(fd, md->getParent())) {
          if (isFind) {
            if (auto desc =
                    extractStdMapFindAccess(fn, md->getParent(), symbols, dl))
              accessFns[fn] = *desc;
          } else if (auto desc = extractStdMapAccess(fn, md->getParent(),
                                                     symbols, dl)) {
            accessFns[fn] = *desc;
          } else {
            F14AccessDesc cseOnly;
            cseOnly.isStdMap = true;
            cseOnly.mapRecord = md->getParent();
            cseOnly.valPtrTy = fn.getFunctionType().getReturnType();
            accessFns[fn] = cseOnly;
          }
        }
      }
    }

    // Pass 1d: Collect vetted unique-key associative container `contains`/
    // `count` guards and key-taking `erase(const key_type&)` methods for
    // conditional-erase fusion (`if (m.contains(k)) m.erase(k)` ->
    // `if (m.erase(k) != 0)`).
    DenseMap<Operation *, CondEraseGuardInfo> condEraseGuardFns;
    DenseMap<Operation *, CondEraseFnInfo> condEraseFns;
    for (cir::FuncOp fn : module.getOps<cir::FuncOp>()) {
      const clang::FunctionDecl *fd = getFunctionDecl(fn);
      auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(fd);
      if (!md || md->isStatic() || md->getNumParams() != 1 ||
          !md->getIdentifier() || fn.getFunctionType().getNumInputs() != 2)
        continue;
      const clang::CXXRecordDecl *rd = md->getParent();
      bool isStdUnique = isVettedStdMapRecord(rd) || isVettedStdSetRecord(rd);
      bool isF14Unique =
          follyModel && (isF14BasicMapRecord(rd) || isF14BasicSetRecord(rd));
      if (!isStdUnique && !isF14Unique)
        continue;
      if (!cir::stdlib::isVettedLibraryMember(fd, rd))
        continue;
      llvm::StringRef nm = md->getName();
      Type retTy = fn.getFunctionType().getReturnType();
      clang::QualType paramTy = md->getParamDecl(0)->getType();
      if (nm == "contains" && md->isConst() && isa<cir::BoolType>(retTy)) {
        if (isF14Unique) {
          auto tag = follyModel->classify(fd, /*stage=*/false);
          if (!tag || tag->member != StdMember::Contains)
            continue;
          StdCallInfo info{};
          info.callee = fn;
          info.family = tag->family;
          info.member = tag->member;
          if (!follyModel->runsNoProgramCode(info))
            continue;
        }
        condEraseGuardFns[fn] = {rd, paramTy, /*isCount=*/false};
      } else if (nm == "count" && md->isConst()) {
        auto it = dyn_cast<cir::IntType>(retTy);
        if (!it || it.isSigned())
          continue;
        if (isF14Unique) {
          auto tag = follyModel->classify(fd, /*stage=*/false);
          if (!tag || tag->member != StdMember::Count)
            continue;
          StdCallInfo info{};
          info.callee = fn;
          info.family = tag->family;
          info.member = tag->member;
          if (!follyModel->runsNoProgramCode(info))
            continue;
        }
        condEraseGuardFns[fn] = {rd, paramTy, /*isCount=*/true};
      } else if (nm == "erase" && !md->isConst()) {
        auto it = dyn_cast<cir::IntType>(retTy);
        if (!it || it.isSigned())
          continue;
        // Key-taking `erase(const key_type&)` returns `size_type` (unsigned
        // integer), whereas iterator-taking `erase(iterator)` returns an
        // iterator record (already excluded by `isa<cir::IntType>(retTy)`).
        condEraseFns[fn] = {rd, paramTy, /*isSetInsert=*/false};
      } else if (nm == "insert" && !md->isConst() &&
                 (isVettedStdSetRecord(rd) ||
                  (follyModel && isF14BasicSetRecord(rd)))) {
        // Unique-key set `insert(const key_type&)` returns
        // `std::pair<iterator, bool>` where member 1 (`second`) is `!cir.bool`
        // (optionally followed by trailing padding; zero allocation/mutation
        // when present).
        const clang::CXXRecordDecl *retRD =
            md->getReturnType()->getAsCXXRecordDecl();
        if (!retRD || !retRD->getIdentifier() || retRD->getName() != "pair" ||
            !isInStdOrInlineStdNamespace(retRD->getDeclContext()))
          continue;
        auto recTy = dyn_cast<cir::RecordType>(retTy);
        if (!recTy || !recTy.isComplete() || recTy.isUnion())
          continue;
        auto members = recTy.getMembers();
        bool layoutOk = (members.size() == 2 ||
                         (members.size() == 3 && recTy.getPadded())) &&
                        isa<cir::BoolType>(members[1]);
        if (!layoutOk)
          continue;
        if (isF14BasicSetRecord(rd)) {
          if (!follyModel)
            continue;
          auto tag = follyModel->classify(fd, /*stage=*/false);
          if (!tag)
            continue;
          StdCallInfo info{};
          info.callee = fn;
          info.family = tag->family;
          info.member = tag->member;
          if (!follyModel->runsNoProgramCode(info))
            continue;
        }
        condEraseFns[fn] = {rd, paramTy, /*isSetInsert=*/true};
      }
    }

    DenseMap<Operation *, F14PrehashDesc> prehashFns;
    for (cir::FuncOp fn : allFuncs) {
      if (auto desc = extractF14PrehashDesc(fn, follyModel, symbols))
        prehashFns[fn] = std::move(*desc);
    }
    DenseMap<Operation *, cir::FuncOp> prehashWrapperCache;
    unsigned prehashCloneCounter = 0;

    bool haveLookupFusion =
        !accessFns.empty() || !guardFns.empty() || prehashFns.size() >= 2;
    bool haveCondErase = !condEraseFns.empty();
    if (!haveLookupFusion && !haveCondErase)
      return;

    // Step 2: Fuse conditional erases and dominated double lookups inside every
    // non-optnone function.
    for (cir::FuncOp fn : allFuncs) {
      if (fn.getOptNone() || guardFns.contains(fn) || accessFns.contains(fn) ||
          condEraseGuardFns.contains(fn) || condEraseFns.contains(fn))
        continue;
      if (cir::findUnmodeledControlFlowOrReturnsTwice(fn))
        continue;
      if (haveCondErase)
        fuseConditionalErases(fn, symbols, follyModel, condEraseGuardFns,
                              condEraseFns);
      if (haveLookupFusion) {
        optimizeFunction(fn, symbols, dl, follyModel, guardFns, accessFns);
        if (prehashFns.size() >= 2)
          shareCrossMapF14Prehash(fn, symbols, prehashFns, prehashWrapperCache,
                                  prehashCloneCounter);
      }
    }
  }

private:
  clang::ASTContext *astCtx = nullptr;

  void fuseConditionalErases(
      cir::FuncOp fn, SymbolTable &symbols, const LibraryModel *follyModel,
      const DenseMap<Operation *, CondEraseGuardInfo> &condEraseGuardFns,
      const DenseMap<Operation *, CondEraseFnInfo> &condEraseFns);

  void optimizeFunction(cir::FuncOp fn, SymbolTable &symbols,
                        const DataLayout &dl, const LibraryModel *follyModel,
                        const DenseMap<Operation *, F14GuardDesc> &guardFns,
                        const DenseMap<Operation *, F14AccessDesc> &accessFns);
  void shareCrossMapF14Prehash(
      cir::FuncOp fn, SymbolTable &symbols,
      const DenseMap<Operation *, F14PrehashDesc> &prehashFns,
      DenseMap<Operation *, cir::FuncOp> &prehashWrapperCache,
      unsigned &prehashCloneCounter);
};

void MapLookupOptPass::fuseConditionalErases(
    cir::FuncOp fn, SymbolTable &symbols, const LibraryModel *follyModel,
    const DenseMap<Operation *, CondEraseGuardInfo> &condEraseGuardFns,
    const DenseMap<Operation *, CondEraseFnInfo> &condEraseFns) {
  DenseMap<Operation *, CondEraseGuardInfo> guardCalls;
  DenseMap<Operation *, InlineFindEndGuard> inlineFindGuards;
  fn.getBody().walk([&](Operation *op) {
    if (auto call = dyn_cast<cir::CallOp>(op)) {
      if (call.isIndirect() || call.getException() ||
          !call.getCleanup().empty() || isInExceptionRegion(call) ||
          call.getArgOperands().size() != 2)
        return;
      auto callee =
          symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
      if (auto it = condEraseGuardFns.find(callee);
          it != condEraseGuardFns.end())
        guardCalls[call] = it->second;
      return;
    }
    if (auto sc = dyn_cast<cir::ScopeOp>(op)) {
      if (auto g = matchInlineFindEndScope(sc, symbols, follyModel))
        inlineFindGuards[sc] = *g;
    }
  });
  if (guardCalls.empty() && inlineFindGuards.empty())
    return;

  struct EraseFusion {
    cir::CallOp gcall;
    CondEraseGuardInfo ginfo;
    std::optional<InlineFindEndGuard> inlineGuard;
    cir::CallOp ecall;
    bool isSetInsert = false;
  };
  SmallVector<EraseFusion> fusions;
  DenseSet<Operation *> matchedGuards;
  DenseSet<Operation *> matchedErases;

  auto findLeadingMutInBlock = [&](Block &blk, Operation *startAfter,
                                   bool wantInsert) -> cir::CallOp {
    Operation *cur = startAfter ? cir::nextNonDebugOp(startAfter)
                                : cir::firstNonDebugOp(blk);
    // Unwrap a single leading `cir.scope` in a `cir.if` `then` region when no
    // non-pure op precedes it.
    if (!startAfter && cur) {
      if (auto sc = dyn_cast<cir::ScopeOp>(cur);
          sc && sc.getScopeRegion().hasOneBlock()) {
        cur = cir::firstNonDebugOp(sc.getScopeRegion().front());
      }
    }
    for (; cur; cur = cir::nextNonDebugOp(cur)) {
      if (auto call = dyn_cast<cir::CallOp>(cur)) {
        if (call.isIndirect() || call.getException() ||
            !call.getCleanup().empty() || isInExceptionRegion(call) ||
            call.getArgOperands().size() != 2)
          return {};
        auto callee =
            symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
        auto it = condEraseFns.find(callee);
        if (it != condEraseFns.end() && it->second.isSetInsert == wantInsert)
          return call;
        return {};
      }
      if (!isCondErasePureOp(cur))
        return {};
    }
    return {};
  };

  auto pureBetweenInBlock = [&](Operation *from, Operation *to) -> bool {
    if (from->getBlock() != to->getBlock())
      return false;
    for (Operation *cur = cir::nextNonDebugOp(from); cur;
         cur = cir::nextNonDebugOp(cur)) {
      if (cur == to)
        return true;
      if (!isCondErasePureOp(cur))
        return false;
    }
    return false;
  };

  fn.getBody().walk([&](cir::IfOp ifOp) {
    bool negated = false;
    cir::CallOp gcall =
        matchDirectCondEraseGuard(ifOp.getCondition(), guardCalls, negated);
    std::optional<InlineFindEndGuard> inlineG;
    Operation *guardOp = gcall ? gcall.getOperation() : nullptr;

    if (!guardOp && !inlineFindGuards.empty()) {
      Value c = ifOp.getCondition();
      bool inv = false;
      while (c) {
        if (auto ex = c.getDefiningOp<cir::ExpectOp>()) {
          c = ex.getVal();
          continue;
        }
        if (auto un = c.getDefiningOp<cir::UnaryOp>();
            un && un.getKind() == cir::UnaryOpKind::Not) {
          c = un.getInput();
          inv = !inv;
          continue;
        }
        break;
      }
      if (auto sc = c ? c.getDefiningOp<cir::ScopeOp>() : cir::ScopeOp()) {
        if (auto it = inlineFindGuards.find(sc); it != inlineFindGuards.end()) {
          inlineG = it->second;
          guardOp = sc.getOperation();
          negated = inlineG->eqMeansNotFound ? !inv : inv;
        }
      }
    }

    if (!guardOp || matchedGuards.contains(guardOp))
      return;
    if (!pureBetweenInBlock(guardOp, ifOp))
      return;

    cir::CallOp ecall;
    bool isSetInsert = false;
    if (!negated) {
      // Positive guard (key PRESENT in `then`, ABSENT after exiting `then`):
      // - `if (m.contains(k)) { m.erase(k); ... }`
      // - `if (s.contains(k)) return ...; s.insert(k);`
      if (ifOp.getThenRegion().hasOneBlock())
        ecall = findLeadingMutInBlock(ifOp.getThenRegion().front(), nullptr,
                                      /*wantInsert=*/false);
      if (!ecall && ifOp.getElseRegion().empty() &&
          regionAlwaysExits(ifOp.getThenRegion())) {
        ecall = findLeadingMutInBlock(*ifOp->getBlock(), ifOp,
                                      /*wantInsert=*/true);
        isSetInsert = bool(ecall);
      }
    } else {
      // Negated guard (key ABSENT in `then`, PRESENT after exiting `then`):
      // - `if (!s.contains(k)) { s.insert(k); ... }`
      // - `if (!m.contains(k)) return ...; m.erase(k);`
      if (ifOp.getThenRegion().hasOneBlock()) {
        ecall = findLeadingMutInBlock(ifOp.getThenRegion().front(), nullptr,
                                      /*wantInsert=*/true);
        isSetInsert = bool(ecall);
      }
      if (!ecall && ifOp.getElseRegion().empty() &&
          regionAlwaysExits(ifOp.getThenRegion())) {
        ecall = findLeadingMutInBlock(*ifOp->getBlock(), ifOp,
                                      /*wantInsert=*/false);
        isSetInsert = false;
      }
    }
    if (!ecall || matchedErases.contains(ecall))
      return;

    const clang::CXXRecordDecl *gRecord =
        inlineG ? inlineG->record : guardCalls[gcall].record;
    clang::QualType gKeyParamTy =
        inlineG ? inlineG->keyParamTy : guardCalls[gcall].keyParamTy;
    auto eCallee =
        symbols.lookup<cir::FuncOp>(ecall.getCalleeAttr().getValue());
    const CondEraseFnInfo &einfo = condEraseFns.lookup(eCallee);
    if (gRecord != einfo.record || einfo.isSetInsert != isSetInsert)
      return;
    clang::ASTContext &ast = gRecord->getASTContext();
    if (!ast.hasSameType(gKeyParamTy.getCanonicalType(),
                         einfo.keyParamTy.getCanonicalType()))
      return;

    Value gMap = inlineG ? inlineG->findCall.getArgOperands()[0]
                         : gcall.getArgOperands()[0];
    Value gKey = inlineG ? inlineG->findCall.getArgOperands()[1]
                         : gcall.getArgOperands()[1];
    Value eMap = ecall.getArgOperands()[0];
    Value eKey = ecall.getArgOperands()[1];
    if (gMap.getType() != eMap.getType() || gKey.getType() != eKey.getType())
      return;
    Value cMapG = canonicalObjVal(gMap);
    Value cMapE = canonicalObjVal(eMap);
    if (!cMapG || cMapG != cMapE)
      return;
    KeyIdentity gk = canonicalKey(gKey);
    KeyIdentity ek = canonicalKey(eKey);
    if (!sameKey(gk, ek))
      return;

    matchedGuards.insert(guardOp);
    matchedErases.insert(ecall);
    if (inlineG)
      fusions.push_back({{}, {}, inlineG, ecall, isSetInsert});
    else
      fusions.push_back(
          {gcall, guardCalls[gcall], std::nullopt, ecall, isSetInsert});
  });

  if (fusions.empty())
    return;

  OpBuilder builder(fn.getContext());
  for (EraseFusion &f : fusions) {
    if (f.inlineGuard) {
      InlineFindEndGuard &g = *f.inlineGuard;
      builder.setInsertionPoint(g.scope);
      Location gloc = g.scope.getLoc();
      auto materializeArg =
          [&](Value orig, Value outerVal, cir::AllocaOp outerSlot, bool hasBca,
              cir::PointerType bcaTy, const APInt &bcaOffset) -> Value {
        Value base = outerVal;
        if (!base) {
          Type loadTy = hasBca ? outerSlot.getAllocaType() : orig.getType();
          base =
              cir::LoadOp::create(builder, gloc, loadTy, outerSlot.getResult())
                  .getResult();
        }
        if (hasBca)
          base =
              cir::BaseClassAddrOp::create(builder, gloc, bcaTy, base,
                                           bcaOffset, /*dynamicOffset=*/false)
                  .getResult();
        return base;
      };
      IRMapping hoistMap;
      Value mapArg =
          g.cloneMapFromScope
              ? cloneValueBeforeScope(builder, g.scope,
                                      g.findCall.getArgOperands()[0], hoistMap)
              : materializeArg(g.findCall.getArgOperands()[0], g.outerMapVal,
                               g.outerMapSlot, g.hasOuterMapBca,
                               g.outerMapBcaTy, g.outerMapBcaOffset);
      Value keyArg =
          g.cloneKeyFromScope
              ? cloneValueBeforeScope(builder, g.scope,
                                      g.findCall.getArgOperands()[1], hoistMap)
              : materializeArg(g.findCall.getArgOperands()[1], g.outerKeyVal,
                               g.outerKeySlot, false, {}, APInt());
      Type mutRetTy = f.ecall.getResult().getType();
      auto newMut = cir::CallOp::create(builder, gloc, f.ecall.getCalleeAttr(),
                                        mutRetTy, ValueRange{mapArg, keyArg});
      Value guardRepl;
      if (f.isSetInsert) {
        Value inserted = cir::ExtractMemberOp::create(
                             builder, gloc, cir::BoolType::get(fn.getContext()),
                             newMut.getResult(), /*index=*/1)
                             .getResult();
        guardRepl =
            g.eqMeansNotFound
                ? inserted
                : cir::UnaryOp::create(builder, gloc,
                                       cir::BoolType::get(fn.getContext()),
                                       cir::UnaryOpKind::Not, inserted)
                      .getResult();
      } else {
        auto zero = cir::ConstantOp::create(
            builder, gloc, cir::IntAttr::get(cast<cir::IntType>(mutRetTy), 0));
        auto cmpKind =
            g.eqMeansNotFound ? cir::CmpOpKind::eq : cir::CmpOpKind::ne;
        guardRepl = cir::CmpOp::create(
                        builder, gloc, cir::BoolType::get(fn.getContext()),
                        cmpKind, newMut.getResult(), zero.getResult())
                        .getResult();
      }
      f.ecall.getResult().replaceAllUsesWith(newMut.getResult());
      cir::eraseWithDebugUses(f.ecall);
      g.scope.getResult(0).replaceAllUsesWith(guardRepl);
      cir::eraseWithDebugUses(g.scope);
      ++numGuardsRewritten;
      ++numAccessesFused;
      continue;
    }

    builder.setInsertionPoint(f.gcall);
    Location gloc = f.gcall.getLoc();
    Type mutRetTy = f.ecall.getResult().getType();
    auto newMut = cir::CallOp::create(
        builder, gloc, f.ecall.getCalleeAttr(), mutRetTy,
        ValueRange{f.gcall.getArgOperands()[0], f.gcall.getArgOperands()[1]});

    Value guardRepl;
    if (f.isSetInsert) {
      Value inserted = cir::ExtractMemberOp::create(
                           builder, gloc, cir::BoolType::get(fn.getContext()),
                           newMut.getResult(), /*index=*/1)
                           .getResult();
      Value wasPresent = cir::UnaryOp::create(
                             builder, gloc, cir::BoolType::get(fn.getContext()),
                             cir::UnaryOpKind::Not, inserted)
                             .getResult();
      if (f.ginfo.isCount) {
        guardRepl =
            cir::CastOp::create(builder, gloc, f.gcall.getResult().getType(),
                                cir::CastKind::bool_to_int, wasPresent)
                .getResult();
      } else {
        guardRepl = wasPresent;
      }
    } else if (f.ginfo.isCount) {
      Type gRetTy = f.gcall.getResult().getType();
      guardRepl = newMut.getResult();
      if (gRetTy != mutRetTy)
        guardRepl = cir::CastOp::create(builder, gloc, gRetTy,
                                        cir::CastKind::integral, guardRepl)
                        .getResult();
    } else {
      auto zero = cir::ConstantOp::create(
          builder, gloc, cir::IntAttr::get(cast<cir::IntType>(mutRetTy), 0));
      guardRepl = cir::CmpOp::create(
                      builder, gloc, cir::BoolType::get(fn.getContext()),
                      cir::CmpOpKind::ne, newMut.getResult(), zero.getResult())
                      .getResult();
    }

    f.ecall.getResult().replaceAllUsesWith(newMut.getResult());
    cir::eraseWithDebugUses(f.ecall);
    f.gcall.getResult().replaceAllUsesWith(guardRepl);
    cir::eraseWithDebugUses(f.gcall);
    ++numGuardsRewritten;
    ++numAccessesFused;
  }
}

void MapLookupOptPass::optimizeFunction(
    cir::FuncOp fn, SymbolTable &symbols, const DataLayout &dl,
    const LibraryModel *follyModel,
    const DenseMap<Operation *, F14GuardDesc> &guardFns,
    const DenseMap<Operation *, F14AccessDesc> &accessFns) {
  // Collect all guard calls (`contains`/`count`), inline `find(k) != end()`
  // scopes, and access calls (`at`/`[]`) in this function.
  DenseMap<Operation *, F14GuardDesc> guardCallDesc;
  SmallVector<std::pair<cir::CallOp, F14GuardDesc>> guardCalls;
  DenseMap<Operation *, InlineFindEndGuard> inlineFindGuards;
  SmallVector<std::pair<cir::CallOp, F14AccessDesc>> accessCalls;

  fn.getBody().walk([&](Operation *op) {
    if (auto sc = dyn_cast<cir::ScopeOp>(op)) {
      if (auto g = matchInlineFindEndScope(sc, symbols, follyModel);
          g && ((g->isF14 && isF14BasicMapRecord(g->record)) ||
                (!g->isF14 && isVettedStdMapRecord(g->record) &&
                 peelSinglePtrWrapper(g->iterTy, dl))))
        inlineFindGuards[sc] = *g;
      return;
    }
    auto call = dyn_cast<cir::CallOp>(op);
    if (!call || call.isIndirect() || call.getException() ||
        !call.getCleanup().empty() || isInExceptionRegion(call) ||
        call.getArgOperands().size() != 2)
      return;
    auto callee = symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue());
    if (!callee)
      return;
    if (auto it = guardFns.find(callee); it != guardFns.end()) {
      guardCallDesc[call] = it->second;
      guardCalls.emplace_back(call, it->second);
    } else if (auto it = accessFns.find(callee); it != accessFns.end())
      accessCalls.emplace_back(call, it->second);
  });

  if (accessCalls.empty() && guardCallDesc.size() < 2)
    return;
  if (!accessCalls.empty() && accessCalls.size() < 2 && guardCallDesc.empty() &&
      inlineFindGuards.empty())
    return;

  // Map each guard op (`contains`/`count` call or inline `find != end` scope)
  // to its matched dominated access calls (deterministic order).
  SmallVector<Operation *> fusedGuardOrder;
  DenseMap<Operation *, SmallVector<std::pair<cir::CallOp, F14AccessDesc>>>
      fusedMap;
  DenseSet<Operation *> alreadyMatchedAccess;

  DenseSet<Operation *> inlineFindCalls;
  for (auto &[scOp, g] : inlineFindGuards) {
    inlineFindCalls.insert(g.findCall);
    inlineFindCalls.insert(g.endCall);
    inlineFindCalls.insert(g.cmpCall);
  }

  // Strict allowlist quietness check between guard call and dominated access.
  auto isQuietOp = [&](Operation *op,
                       ArrayRef<cir::AllocaOp> protectedSlots) -> bool {
    if (cir::isDebugOp(op))
      return true;
    // A `cir.get_global` with memory effects stands for the initializer call
    // that LoweringPrepare puts in front of it.
    if (isa<cir::GetGlobalOp>(op))
      return isMemoryEffectFree(op);
    if (isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
            cir::BinOp, cir::CmpOp, cir::SelectOp, cir::ExpectOp,
            cir::GetMemberOp, cir::GetElementOp, cir::BaseClassAddrOp,
            cir::PtrStrideOp, cir::ScopeOp, cir::TernaryOp, cir::YieldOp,
            cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
      return true;
    if (auto ld = dyn_cast<cir::LoadOp>(op))
      return !ld.getIsVolatile() && !ld.getMemOrder();
    if (auto st = dyn_cast<cir::StoreOp>(op)) {
      if (st.getIsVolatile() || st.getMemOrder())
        return false;
      auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!slot || llvm::is_contained(protectedSlots, slot))
        return false;
      return isSingleStoreUnescapedSlot(slot) || isUnescapedScalarSlot(slot);
    }
    if (auto c = dyn_cast<cir::CallOp>(op)) {
      if (c.isIndirect() || c.getException() || !c.getCleanup().empty())
        return false;
      if (guardCallDesc.contains(c) || alreadyMatchedAccess.contains(c) ||
          inlineFindCalls.contains(c))
        return true;
      return false;
    }
    return false;
  };

  auto walkSubtreeQuiet = [&](Operation *root,
                              ArrayRef<cir::AllocaOp> protectedSlots) -> bool {
    bool ok = true;
    auto visit = [&](auto &&self, Operation *op) -> void {
      if (!ok)
        return;
      if (auto ifOp = dyn_cast<cir::IfOp>(op)) {
        if (ifOp.getElseRegion().empty() &&
            regionAlwaysExits(ifOp.getThenRegion()))
          return;
        for (Region &r : ifOp->getRegions()) {
          if (r.empty()) // debug-ops: region presence
            continue;
          if (!r.hasOneBlock()) {
            ok = false;
            return;
          }
          for (Operation &inner : r.front())
            self(self, &inner);
        }
        return;
      }
      if (!isQuietOp(op, protectedSlots)) {
        ok = false;
        return;
      }
      for (Region &r : op->getRegions()) {
        if (r.empty()) // debug-ops: region presence
          continue;
        if (!r.hasOneBlock()) {
          ok = false;
          return;
        }
        for (Operation &inner : r.front())
          self(self, &inner);
      }
    };
    visit(visit, root);
    return ok;
  };

  auto quietBetween = [&](Operation *from, Operation *to,
                          ArrayRef<cir::AllocaOp> protectedSlots) -> bool {
    if (from == to)
      return true;
    Block *fromBlock = from->getBlock();
    SmallVector<Operation *, 8> path;
    Operation *cur = to;
    while (cur && cur->getBlock() != fromBlock) {
      Operation *parent = cur->getParentOp();
      if (!parent || !isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(parent) ||
          !cur->getParentRegion()->hasOneBlock())
        return false;
      path.push_back(cur);
      cur = parent;
    }
    if (!cur || !from->isBeforeInBlock(cur))
      return false;
    for (Operation *op = cir::nextNonDebugOp(from); op && op != cur;
         op = cir::nextNonDebugOp(op))
      if (!walkSubtreeQuiet(op, protectedSlots))
        return false;
    for (Operation *step : llvm::reverse(path)) {
      for (Operation &op : *step->getBlock()) {
        if (&op == step)
          break;
        if (!walkSubtreeQuiet(&op, protectedSlots))
          return false;
      }
    }
    return true;
  };

  auto quietFromGuardToOp =
      [&](Operation *from, Operation *to,
          ArrayRef<cir::AllocaOp> protectedSlots) -> bool {
    Operation *cur = from;
    while (cur && cur->getBlock() != to->getBlock()) {
      Operation *parent = cur->getParentOp();
      if (!parent || parent->isProperAncestor(to))
        break;
      if (!isa<cir::TernaryOp, cir::ScopeOp>(parent) ||
          !cur->getParentRegion()->hasOneBlock())
        return false;
      for (Operation *op = cir::nextNonDebugOp(cur); op;
           op = cir::nextNonDebugOp(op))
        if (!walkSubtreeQuiet(op, protectedSlots))
          return false;
      cur = parent;
    }
    return cur && quietBetween(cur, to, protectedSlots);
  };

  // Step 2a-guard: Same-key redundant `contains(k)` / `count(k)` CSE.
  if (guardCalls.size() >= 2) {
    SmallVector<std::pair<cir::CallOp, std::pair<cir::CallOp, bool>>, 4>
        guardCseRepls;
    DenseSet<Operation *> erasedGuardDup;
    for (size_t i = 0; i < guardCalls.size(); ++i) {
      cir::CallOp domG = guardCalls[i].first;
      if (erasedGuardDup.contains(domG))
        continue;
      const F14GuardDesc &domDesc = guardCalls[i].second;
      cir::AllocaOp domMapSlot;
      Value domMap = canonicalObjVal(domG.getArgOperands()[0], &domMapSlot);
      KeyIdentity domKey = canonicalKey(domG.getArgOperands()[1]);
      for (size_t j = i + 1; j < guardCalls.size(); ++j) {
        cir::CallOp dupG = guardCalls[j].first;
        if (erasedGuardDup.contains(dupG))
          continue;
        const F14GuardDesc &dupDesc = guardCalls[j].second;
        if (domDesc.isStdMap != dupDesc.isStdMap ||
            domDesc.mapRecord != dupDesc.mapRecord ||
            domG.getArgOperands()[1].getType() !=
                dupG.getArgOperands()[1].getType())
          continue;
        SmallVector<cir::AllocaOp, 6> protectedSlots;
        SmallVector<std::pair<cir::LoadOp, cir::AllocaOp>, 4> loadsA, loadsB;
        cir::AllocaOp dupMapSlot;
        Value dupMap = canonicalObjVal(dupG.getArgOperands()[0], &dupMapSlot);
        bool mapMatch =
            (domMap && dupMap && domMap == dupMap) ||
            samePureExpr(domG.getArgOperands()[0], dupG.getArgOperands()[0],
                         protectedSlots, &loadsA, &loadsB);
        if (!mapMatch)
          continue;
        if (domMapSlot)
          protectedSlots.push_back(domMapSlot);
        if (dupMapSlot && dupMapSlot != domMapSlot)
          protectedSlots.push_back(dupMapSlot);
        KeyIdentity dupKey = canonicalKey(dupG.getArgOperands()[1]);
        if (!sameKey(domKey, dupKey, &protectedSlots, &loadsA, &loadsB))
          continue;
        if (!loadsFreshAtOps(loadsA, domG, loadsB, dupG))
          continue;
        if (domKey.slot)
          protectedSlots.push_back(domKey.slot);
        if (dupKey.slot && dupKey.slot != domKey.slot)
          protectedSlots.push_back(dupKey.slot);
        if (!quietBetween(domG, dupG, protectedSlots))
          continue;
        guardCseRepls.push_back(
            {dupG, {domG, domDesc.isCount != dupDesc.isCount}});
        erasedGuardDup.insert(dupG);
      }
    }
    if (!guardCseRepls.empty()) {
      OpBuilder b(fn.getContext());
      for (auto &[dupG, domInfo] : guardCseRepls) {
        cir::CallOp domG = domInfo.first;
        Value repl = domG.getResult();
        if (domInfo.second) {
          b.setInsertionPoint(dupG);
          auto castKind = isa<cir::BoolType>(dupG.getResult().getType())
                              ? cir::CastKind::int_to_bool
                              : cir::CastKind::bool_to_int;
          repl = cir::CastOp::create(b, dupG.getLoc(),
                                     dupG.getResult().getType(), castKind, repl)
                     .getResult();
        }
        dupG.getResult().replaceAllUsesWith(repl);
        guardCallDesc.erase(dupG);
        cir::eraseWithDebugUses(dupG);
        ++numGuardsRewritten;
      }
    }
  }

  // Step 2a: Same-key redundant `at(k)` / `operator[](k)` CSE.
  // When a vetted map access `domCall` (`m[k]` or `m.at(k)`) dominates a later
  // vetted access `dupCall` on the exact same map and key with only quiet ops
  // (plus stores strictly through `domCall`'s returned `V *` when those stores
  // provably cannot modify `k`) in between, reuse `domCall`'s `V *` directly.
  {
    SmallVector<std::pair<cir::CallOp, cir::CallOp>, 4> cseReplacements;
    DenseMap<Value, Value> dupToDomVal;
    DenseSet<Operation *> erasedDup;
    auto isQuietOpForCSE = [&](Operation *op,
                               ArrayRef<cir::AllocaOp> protectedSlots,
                               Value allowedValPtr) -> bool {
      if (cir::isDebugOp(op))
        return true;
      if (isa<cir::GetGlobalOp>(op))
        return isMemoryEffectFree(op);
      if (isa<cir::AllocaOp, cir::ConstantOp, cir::CastOp, cir::UnaryOp,
              cir::BinOp, cir::CmpOp, cir::SelectOp, cir::ExpectOp,
              cir::GetMemberOp, cir::GetElementOp, cir::BaseClassAddrOp,
              cir::PtrStrideOp, cir::ScopeOp, cir::TernaryOp, cir::YieldOp,
              cir::LifetimeStartOp, cir::LifetimeEndOp>(op))
        return true;
      if (auto ld = dyn_cast<cir::LoadOp>(op))
        return !ld.getIsVolatile() && !ld.getMemOrder();
      if (auto st = dyn_cast<cir::StoreOp>(op)) {
        if (st.getIsVolatile() || st.getMemOrder())
          return false;
        if (allowedValPtr) {
          if (isDerivedFromPtr(st.getAddr(), allowedValPtr))
            return true;
          // Also allow stores through an already-CSE'd duplicate of
          // `allowedValPtr`.
          for (auto &[dupV, domV] : dupToDomVal)
            if (domV == allowedValPtr && isDerivedFromPtr(st.getAddr(), dupV))
              return true;
        }
        auto slot = st.getAddr().getDefiningOp<cir::AllocaOp>();
        if (!slot || llvm::is_contained(protectedSlots, slot))
          return false;
        return isSingleStoreUnescapedSlot(slot) || isUnescapedScalarSlot(slot);
      }
      if (auto c = dyn_cast<cir::CallOp>(op); c && erasedDup.contains(c))
        return true;
      return false;
    };
    auto quietBetweenCSE = [&](Operation *from, Operation *to,
                               ArrayRef<cir::AllocaOp> protectedSlots,
                               Value allowedValPtr) -> bool {
      if (from == to)
        return false;
      Block *fromBlock = from->getBlock();
      SmallVector<Operation *, 8> path;
      Operation *cur = to;
      while (cur && cur->getBlock() != fromBlock) {
        Operation *parent = cur->getParentOp();
        if (!parent || !isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(parent) ||
            !cur->getParentRegion()->hasOneBlock())
          return false;
        path.push_back(cur);
        cur = parent;
      }
      if (!cur || !from->isBeforeInBlock(cur))
        return false;
      auto walkSub = [&](Operation *root) -> bool {
        bool ok = true;
        auto visit = [&](auto &&self, Operation *op) -> void {
          if (!ok)
            return;
          if (auto ifOp = dyn_cast<cir::IfOp>(op)) {
            if (ifOp.getElseRegion().empty() &&
                regionAlwaysExits(ifOp.getThenRegion()))
              return;
            for (Region &r : ifOp->getRegions()) {
              if (r.empty()) // debug-ops: region presence
                continue;
              if (!r.hasOneBlock()) {
                ok = false;
                return;
              }
              for (Operation &inner : r.front())
                self(self, &inner);
            }
            return;
          }
          if (!isQuietOpForCSE(op, protectedSlots, allowedValPtr)) {
            ok = false;
            return;
          }
          for (Region &r : op->getRegions()) {
            if (r.empty()) // debug-ops: region presence
              continue;
            if (!r.hasOneBlock()) {
              ok = false;
              return;
            }
            for (Operation &inner : r.front())
              self(self, &inner);
          }
        };
        visit(visit, root);
        return ok;
      };
      for (Operation *op = cir::nextNonDebugOp(from); op && op != cur;
           op = cir::nextNonDebugOp(op))
        if (!walkSub(op))
          return false;
      for (Operation *step : llvm::reverse(path)) {
        for (Operation &op : *step->getBlock()) {
          if (&op == step)
            break;
          if (!walkSub(&op))
            return false;
        }
      }
      return true;
    };

    for (size_t i = 0; i < accessCalls.size(); ++i) {
      auto keyParamIsNonMutating = [&](cir::CallOp c) -> bool {
        if (!c.getCalleeAttr())
          return false;
        auto callee = symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue());
        auto *md = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            callee ? getFunctionDecl(callee) : nullptr);
        if (!md || md->getNumParams() != 1)
          return false;
        clang::QualType pt = md->getParamDecl(0)->getType();
        if (pt->isLValueReferenceType() &&
            pt.getNonReferenceType().isConstQualified())
          return true;
        return pt.getNonReferenceType().isTriviallyCopyableType(
            md->getASTContext());
      };
      cir::CallOp domCall = accessCalls[i].first;
      if (erasedDup.contains(domCall) || !keyParamIsNonMutating(domCall))
        continue;
      const F14AccessDesc &domDesc = accessCalls[i].second;
      cir::AllocaOp domMapSlot;
      Value domMap = canonicalObjVal(domCall.getArgOperands()[0], &domMapSlot);
      KeyIdentity domKey = canonicalKey(domCall.getArgOperands()[1]);
      auto domCallee =
          symbols.lookup<cir::FuncOp>(domCall.getCalleeAttr().getValue());
      auto *domMD = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
          domCallee ? getFunctionDecl(domCallee) : nullptr);
      clang::QualType domKeyParamTy = (domMD && domMD->getNumParams() == 1)
                                          ? domMD->getParamDecl(0)->getType()
                                          : clang::QualType();

      for (size_t j = i + 1; j < accessCalls.size(); ++j) {
        cir::CallOp dupCall = accessCalls[j].first;
        if (erasedDup.contains(dupCall) || !keyParamIsNonMutating(dupCall))
          continue;
        const F14AccessDesc &dupDesc = accessCalls[j].second;
        if (domDesc.isStdMap != dupDesc.isStdMap || domDesc.isFindAccess ||
            dupDesc.isFindAccess || domDesc.mapRecord != dupDesc.mapRecord ||
            domCall.getResult().getType() != dupCall.getResult().getType() ||
            domCall.getArgOperands()[1].getType() !=
                dupCall.getArgOperands()[1].getType())
          continue;
        SmallVector<cir::AllocaOp, 6> protectedSlots;
        SmallVector<std::pair<cir::LoadOp, cir::AllocaOp>, 4> loadsA, loadsB;
        cir::AllocaOp dupMapSlot;
        Value dupMap =
            canonicalObjVal(dupCall.getArgOperands()[0], &dupMapSlot);
        bool mapMatch = (domMap && dupMap && domMap == dupMap) ||
                        samePureExpr(domCall.getArgOperands()[0],
                                     dupCall.getArgOperands()[0],
                                     protectedSlots, &loadsA, &loadsB);
        if (!mapMatch)
          continue;
        if (domMapSlot)
          protectedSlots.push_back(domMapSlot);
        if (dupMapSlot && dupMapSlot != domMapSlot)
          protectedSlots.push_back(dupMapSlot);
        KeyIdentity dupKey = canonicalKey(dupCall.getArgOperands()[1]);
        if (!sameKey(domKey, dupKey, &protectedSlots, &loadsA, &loadsB))
          continue;
        if (!loadsFreshAtOps(loadsA, domCall, loadsB, dupCall))
          continue;
        if (domKey.slot)
          protectedSlots.push_back(domKey.slot);
        if (dupKey.slot && dupKey.slot != domKey.slot)
          protectedSlots.push_back(dupKey.slot);
        Value allowedValPtr = mapValWriteCannotModifyKey(
                                  domCall.getArgOperands()[1], domKeyParamTy,
                                  domCall.getResult().getType())
                                  ? domCall.getResult()
                                  : Value();
        if (!quietBetweenCSE(domCall, dupCall, protectedSlots, allowedValPtr))
          continue;
        cseReplacements.push_back({dupCall, domCall});
        erasedDup.insert(dupCall);
        dupToDomVal[dupCall.getResult()] = domCall.getResult();
      }
    }
    for (auto &[dupCall, domCall] : cseReplacements) {
      dupCall.getResult().replaceAllUsesWith(domCall.getResult());
      cir::eraseWithDebugUses(dupCall);
      ++numAccessesFused;
    }
    if (!erasedDup.empty()) {
      llvm::erase_if(accessCalls, [&](const auto &p) {
        return erasedDup.contains(p.first);
      });
    }
  }

  // Match each `accessCall` to a dominating enclosing `cir.if` or preceding
  // early-exit `cir.if` guard.
  for (auto &[accessCall, adesc] : accessCalls) {
    if (!adesc.iterArrowFn && !adesc.isFindAccess)
      continue;
    if (accessCall.getCalleeAttr()) {
      auto aCallee =
          symbols.lookup<cir::FuncOp>(accessCall.getCalleeAttr().getValue());
      auto *amd = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
          aCallee ? getFunctionDecl(aCallee) : nullptr);
      if (!amd || amd->getNumParams() != 1)
        continue;
      clang::QualType apt = amd->getParamDecl(0)->getType();
      bool nonMut = (apt->isLValueReferenceType() &&
                     apt.getNonReferenceType().isConstQualified()) ||
                    apt.getNonReferenceType().isTriviallyCopyableType(
                        amd->getASTContext());
      if (!nonMut)
        continue;
    }
    cir::AllocaOp accessMapSlot;
    Value accessMap =
        canonicalObjVal(accessCall.getArgOperands()[0], &accessMapSlot);
    KeyIdentity accessKey = canonicalKey(accessCall.getArgOperands()[1]);

    Operation *matchedGuard = nullptr;
    auto tryGuardBranch = [&](Operation *branchOp, Value condVal,
                              bool branchTruth, Region *branchReg,
                              Operation *pathStart) -> bool {
      SmallVector<Operation *, 4> candGuards;
      extractPositiveMapGuards(condVal, branchTruth, guardCallDesc,
                               inlineFindGuards, candGuards);
      for (Operation *gop : candGuards) {
        auto gcall = dyn_cast<cir::CallOp>(gop);
        InlineFindEndGuard *inlineG = nullptr;
        bool isStdMap = false;
        const clang::CXXRecordDecl *gRecord = nullptr;
        Type gIterTy;
        Type gTablePtrTy;
        cir::FuncOp gStdFindFn;
        bool gHasRecvMember = false;
        uint64_t gRecvMemberIdx = 0;
        Value gMapArg, gKeyArg;
        if (gcall) {
          const F14GuardDesc &gdesc = guardCallDesc[gcall];
          if (!gdesc.tableFindFn && !gdesc.stdFindFn)
            continue;
          isStdMap = gdesc.isStdMap;
          gStdFindFn = gdesc.stdFindFn;
          gHasRecvMember = gdesc.hasRecvMember;
          gRecvMemberIdx = gdesc.recvMemberIdx;
          gRecord = gdesc.mapRecord;
          gIterTy = gdesc.itemIterTy;
          gTablePtrTy = gdesc.tablePtrTy;
          gMapArg = gcall.getArgOperands()[0];
          gKeyArg = gcall.getArgOperands()[1];
        } else {
          auto it = inlineFindGuards.find(gop);
          if (it == inlineFindGuards.end())
            continue;
          inlineG = &it->second;
          isStdMap = !inlineG->isF14;
          gRecord = inlineG->record;
          gIterTy = inlineG->iterTy;
          gMapArg = inlineG->findCall.getArgOperands()[0];
          gKeyArg = inlineG->findCall.getArgOperands()[1];
        }

        if (isStdMap != adesc.isStdMap || gRecord != adesc.mapRecord)
          continue;
        if (!isStdMap) {
          if (inlineG) {
            if (gIterTy != adesc.iterTy)
              continue;
          } else if (gIterTy != adesc.itemIterTy ||
                     gTablePtrTy != adesc.tablePtrTy) {
            continue;
          }
        } else {
          if (adesc.isFindAccess) {
            // The fused iterator comes from the same lookup the access
            // would do: the guard's inner `find` on the same receiver, or
            // for an inline `find != end` guard, the same `find` member.
            if (gIterTy != adesc.iterTy)
              continue;
            bool sameLookup =
                inlineG ? inlineG->findCall.getCalleeAttr() ==
                              accessCall.getCalleeAttr()
                        : gStdFindFn == adesc.stdInnerFindFn &&
                              gHasRecvMember == adesc.stdInnerHasRecvMember &&
                              gRecvMemberIdx == adesc.stdInnerRecvMemberIdx;
            if (!sameLookup)
              continue;
          } else {
            cir::PointerType gPeeled = peelSinglePtrWrapper(gIterTy, dl);
            if (!gPeeled)
              continue;
            if (!adesc.derefTakesNodePtr) {
              cir::PointerType aPeeled =
                  peelSinglePtrWrapper(adesc.derefArgPtrTy.getPointee(), dl);
              if (!aPeeled || gPeeled != aPeeled)
                continue;
            } else {
              if (!isOffsetZeroBaseOrSameRecord(
                      adesc.derefArgPtrTy.getPointee(), gPeeled.getPointee()))
                continue;
            }
          }
        }
        if (gKeyArg.getType() != accessCall.getArgOperands()[1].getType())
          continue;
        SmallVector<cir::AllocaOp, 6> protectedSlots;
        SmallVector<std::pair<cir::LoadOp, cir::AllocaOp>, 4> loadsA, loadsB;
        cir::AllocaOp guardMapSlot;
        Value guardMap = canonicalObjVal(gMapArg, &guardMapSlot);
        bool mapMatch = (guardMap && accessMap && guardMap == accessMap) ||
                        samePureExpr(gMapArg, accessCall.getArgOperands()[0],
                                     protectedSlots, &loadsA, &loadsB);
        if (!mapMatch)
          continue;
        if (accessMapSlot)
          protectedSlots.push_back(accessMapSlot);
        if (guardMapSlot && guardMapSlot != accessMapSlot)
          protectedSlots.push_back(guardMapSlot);
        KeyIdentity guardKey = canonicalKey(gKeyArg);
        if (!sameKey(guardKey, accessKey, &protectedSlots, &loadsA, &loadsB))
          continue;
        if (!loadsFreshAtOps(loadsA, gop, loadsB, accessCall))
          continue;
        if (accessKey.slot)
          protectedSlots.push_back(accessKey.slot);
        if (guardKey.slot && guardKey.slot != accessKey.slot)
          protectedSlots.push_back(guardKey.slot);
        if (!quietFromGuardToOp(gop, branchOp, protectedSlots))
          continue;
        if (pathStart) {
          // For an early-exit `cir.if` whose non-exiting arm (`branchReg`)
          // falls through to `accessCall`, every operation inside that
          // fallthrough arm must also be quiet with respect to map and key.
          if (branchReg) {
            if (!branchReg->hasOneBlock())
              continue;
            bool fallthroughQuiet = true;
            for (Operation &op : branchReg->front()) {
              if (!walkSubtreeQuiet(&op, protectedSlots)) {
                fallthroughQuiet = false;
                break;
              }
            }
            if (!fallthroughQuiet)
              continue;
          }
          if (!quietBetween(pathStart, accessCall.getOperation(),
                            protectedSlots))
            continue;
        } else {
          if (!branchReg || !branchReg->hasOneBlock())
            continue;
          SmallVector<Operation *, 8> path;
          Operation *cur = accessCall.getOperation();
          while (cur && cur->getBlock() != &branchReg->front()) {
            Operation *parent = cur->getParentOp();
            if (!parent ||
                !isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp>(parent) ||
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
          for (Operation &op : branchReg->front()) {
            if (&op == cur)
              break;
            if (!walkSubtreeQuiet(&op, protectedSlots)) {
              quiet = false;
              break;
            }
          }
          for (Operation *step : llvm::reverse(path)) {
            if (!quiet)
              break;
            for (Operation &op : *step->getBlock()) {
              if (&op == step)
                break;
              if (!walkSubtreeQuiet(&op, protectedSlots)) {
                quiet = false;
                break;
              }
            }
          }
          if (!quiet)
            continue;
        }
        matchedGuard = gop;
        return true;
      }
      return false;
    };

    // Walk up enclosing regions checking enclosing `cir.if` branches and
    // preceding early-exit `cir.if` statements.
    Operation *cur = accessCall.getOperation();
    while (!matchedGuard && cur && !isa<cir::FuncOp>(cur)) {
      // Check preceding early-exit `cir.if`s in the same block.
      for (Operation *prev = cir::prevNonDebugOp(cur); prev && !matchedGuard;
           prev = cir::prevNonDebugOp(prev)) {
        auto ifOp = dyn_cast<cir::IfOp>(prev);
        if (!ifOp)
          continue;
        if (ifOp.getElseRegion().empty() &&
            regionAlwaysExits(ifOp.getThenRegion())) {
          // `if (!m.contains(k)) return;` => `!cond` holds after `ifOp`!
          tryGuardBranch(ifOp.getOperation(), ifOp.getCondition(),
                         /*branchTruth=*/false, nullptr, ifOp.getOperation());
        } else if (!ifOp.getElseRegion().empty() &&
                   regionAlwaysExits(ifOp.getElseRegion())) {
          // `if (m.contains(k)) { ... } else { return; }` => `then` falls
          // through and must be checked for quietness too!
          tryGuardBranch(ifOp.getOperation(), ifOp.getCondition(),
                         /*branchTruth=*/true, &ifOp.getThenRegion(),
                         ifOp.getOperation());
        }
      }
      if (matchedGuard)
        break;
      Operation *parent = cur->getParentOp();
      if (auto ifOp = dyn_cast<cir::IfOp>(parent)) {
        Region *r = cur->getParentRegion();
        if (r == &ifOp.getThenRegion())
          tryGuardBranch(ifOp.getOperation(), ifOp.getCondition(),
                         /*branchTruth=*/true, r, nullptr);
        else if (r == &ifOp.getElseRegion())
          tryGuardBranch(ifOp.getOperation(), ifOp.getCondition(),
                         /*branchTruth=*/false, r, nullptr);
      } else if (auto ternOp = dyn_cast<cir::TernaryOp>(parent)) {
        Region *r = cur->getParentRegion();
        if (r == &ternOp.getTrueRegion())
          tryGuardBranch(ternOp.getOperation(), ternOp.getCond(),
                         /*branchTruth=*/true, r, nullptr);
        else if (r == &ternOp.getFalseRegion())
          tryGuardBranch(ternOp.getOperation(), ternOp.getCond(),
                         /*branchTruth=*/false, r, nullptr);
      } else if (!isa<cir::ScopeOp>(parent)) {
        break;
      }
      cur = parent;
    }

    if (matchedGuard) {
      if (!fusedMap.contains(matchedGuard))
        fusedGuardOrder.push_back(matchedGuard);
      fusedMap[matchedGuard].emplace_back(accessCall, adesc);
      alreadyMatchedAccess.insert(accessCall);
    }
  }

  if (fusedGuardOrder.empty())
    return;

  // Step 3: Emit fused single-lookup IR in deterministic order.
  OpBuilder builder(fn.getContext());
  Block &entryBlock = fn.getBody().front();

  for (Operation *gop : fusedGuardOrder) {
    if (auto sc = dyn_cast<cir::ScopeOp>(gop)) {
      InlineFindEndGuard &g = inlineFindGuards[sc];
      Location gloc = g.findCall.getLoc();
      uint64_t iterAlign =
          std::max<uint64_t>(1, dl.getTypeABIAlignment(g.iterTy));
      mlir::IntegerAttr alignAttr =
          builder.getI64IntegerAttr(static_cast<int64_t>(iterAlign));
      auto iterSlotPtrTy = cir::PointerType::get(g.iterTy);
      builder.setInsertionPointToStart(&entryBlock);
      auto iterSlot = cir::AllocaOp::create(
          builder, gloc, iterSlotPtrTy, g.iterTy,
          builder.getStringAttr("__map_find_iter"), alignAttr);
      builder.setInsertionPointAfter(g.findCall);
      cir::StoreOp::create(builder, gloc, g.findCall.getResult(),
                           iterSlot.getResult(), /*isVolatile=*/false,
                           /*isNontemporal=*/false, alignAttr, /*syncScope=*/{},
                           /*memOrder=*/{}, /*tbaa=*/{});
      ++numGuardsRewritten;

      for (auto &[acall, adesc] : fusedMap[gop]) {
        Location aloc = acall.getLoc();
        builder.setInsertionPoint(acall);
        if (adesc.isFindAccess) {
          auto loadedIter = cir::LoadOp::create(builder, aloc, adesc.iterTy,
                                                iterSlot.getResult());
          loadedIter.setAlignmentAttr(alignAttr);
          acall.getResult().replaceAllUsesWith(loadedIter.getResult());
          cir::eraseWithDebugUses(acall);
          ++numAccessesFused;
          continue;
        }
        Value derefArg;
        if (g.isF14) {
          derefArg = iterSlot.getResult();
          if (adesc.hasArrowBase) {
            derefArg = cir::BaseClassAddrOp::create(
                           builder, aloc, adesc.arrowRecvPtrTy, derefArg,
                           adesc.arrowBaseOffset, /*dynamicOffset=*/false)
                           .getResult();
          }
        } else if (!adesc.derefTakesNodePtr) {
          derefArg = iterSlot.getResult();
          if (derefArg.getType() != adesc.derefArgPtrTy) {
            derefArg = cir::CastOp::create(builder, aloc, adesc.derefArgPtrTy,
                                           cir::CastKind::bitcast, derefArg)
                           .getResult();
          }
        } else {
          auto voidPtrTy =
              cir::PointerType::get(cir::VoidType::get(fn.getContext()));
          auto ptrToVoidPtrTy = cir::PointerType::get(voidPtrTy);
          Value rawSlot =
              cir::CastOp::create(builder, aloc, ptrToVoidPtrTy,
                                  cir::CastKind::bitcast, iterSlot.getResult())
                  .getResult();
          auto rawLoad = cir::LoadOp::create(builder, aloc, voidPtrTy, rawSlot);
          rawLoad.setAlignmentAttr(alignAttr);
          Value rawNode = rawLoad.getResult();
          derefArg = cir::CastOp::create(builder, aloc, adesc.derefArgPtrTy,
                                         cir::CastKind::bitcast, rawNode)
                         .getResult();
        }
        auto pairPtr = cir::CallOp::create(
            builder, aloc,
            FlatSymbolRefAttr::get(adesc.iterArrowFn.getSymNameAttr()),
            adesc.iterArrowFn.getFunctionType().getReturnType(),
            ValueRange{derefArg});
        auto valPtr = cir::GetMemberOp::create(
            builder, aloc, adesc.valPtrTy, pairPtr.getResult(),
            builder.getStringAttr("second"),
            builder.getIndexAttr(adesc.secondIdx));
        acall.getResult().replaceAllUsesWith(valPtr.getResult());
        cir::eraseWithDebugUses(acall);
        ++numAccessesFused;
      }
      continue;
    }

    auto gcall = cast<cir::CallOp>(gop);
    F14GuardDesc &gdesc = guardCallDesc[gcall];
    Location gloc = gcall.getLoc();
    Value guardMap = gcall.getArgOperands()[0];
    Value guardKey = gcall.getArgOperands()[1];

    if (gdesc.isStdMap) {
      uint64_t iterAlign =
          std::max<uint64_t>(1, dl.getTypeABIAlignment(gdesc.itemIterTy));
      mlir::IntegerAttr alignAttr =
          builder.getI64IntegerAttr(static_cast<int64_t>(iterAlign));
      auto iterSlotPtrTy = cir::PointerType::get(gdesc.itemIterTy);

      builder.setInsertionPointToStart(&entryBlock);
      auto iterSlot = cir::AllocaOp::create(
          builder, gloc, iterSlotPtrTy, gdesc.itemIterTy,
          builder.getStringAttr("__map_fused_iter"), alignAttr);
      cir::AllocaOp endSlot;
      if (gdesc.stdEndFn) {
        endSlot = cir::AllocaOp::create(
            builder, gloc, iterSlotPtrTy, gdesc.itemIterTy,
            builder.getStringAttr("__map_fused_end"), alignAttr);
      }

      builder.setInsertionPoint(gcall);
      Value recv = guardMap;
      if (gdesc.hasRecvMember) {
        recv = cir::GetMemberOp::create(
                   builder, gloc, gdesc.recvPtrTy, guardMap,
                   builder.getStringAttr(gdesc.recvMemberName),
                   builder.getIndexAttr(gdesc.recvMemberIdx))
                   .getResult();
      }
      auto findCall = cir::CallOp::create(
          builder, gloc,
          FlatSymbolRefAttr::get(gdesc.stdFindFn.getSymNameAttr()),
          gdesc.itemIterTy, ValueRange{recv, guardKey});
      cir::StoreOp::create(builder, gloc, findCall.getResult(),
                           iterSlot.getResult(), /*isVolatile=*/false,
                           /*isNontemporal=*/false, alignAttr, /*syncScope=*/{},
                           /*memOrder=*/{}, /*tbaa=*/{});
      Value foundVal;
      if (gdesc.stdEndFn) {
        auto endCall = cir::CallOp::create(
            builder, gloc,
            FlatSymbolRefAttr::get(gdesc.stdEndFn.getSymNameAttr()),
            gdesc.itemIterTy, ValueRange{recv});
        cir::StoreOp::create(builder, gloc, endCall.getResult(),
                             endSlot.getResult(), /*isVolatile=*/false,
                             /*isNontemporal=*/false, alignAttr,
                             /*syncScope=*/{}, /*memOrder=*/{}, /*tbaa=*/{});
        Value cmpL = iterSlot.getResult();
        Value cmpR = endSlot.getResult();
        auto cmpArgTy = cast<cir::PointerType>(
            gdesc.stdCmpFn.getFunctionType().getInput(0));
        if (cmpL.getType() != cmpArgTy) {
          APInt zeroOff(64, 0);
          cmpL = cir::BaseClassAddrOp::create(builder, gloc, cmpArgTy, cmpL,
                                              zeroOff, /*dynamicOffset=*/false)
                     .getResult();
          cmpR = cir::BaseClassAddrOp::create(builder, gloc, cmpArgTy, cmpR,
                                              zeroOff, /*dynamicOffset=*/false)
                     .getResult();
        }
        auto cmpCall = cir::CallOp::create(
            builder, gloc,
            FlatSymbolRefAttr::get(gdesc.stdCmpFn.getSymNameAttr()),
            cir::BoolType::get(fn.getContext()), ValueRange{cmpL, cmpR});
        foundVal = cmpCall.getResult();
        if (gdesc.eqMeansNotFound) {
          foundVal = cir::UnaryOp::create(builder, gloc,
                                          cir::BoolType::get(fn.getContext()),
                                          cir::UnaryOpKind::Not, foundVal)
                         .getResult();
        }
      } else {
        // Direct null-pointer check on the verified single-pointer iterator
        // (e.g. libstdc++ `_Hashtable::count` testing `_M_cur != nullptr`).
        auto voidPtrTy =
            cir::PointerType::get(cir::VoidType::get(fn.getContext()));
        auto ptrToVoidPtrTy = cir::PointerType::get(voidPtrTy);
        Value rawSlot =
            cir::CastOp::create(builder, gloc, ptrToVoidPtrTy,
                                cir::CastKind::bitcast, iterSlot.getResult())
                .getResult();
        auto rawLoad = cir::LoadOp::create(builder, gloc, voidPtrTy, rawSlot);
        rawLoad.setAlignmentAttr(alignAttr);
        foundVal = cir::CastOp::create(
                       builder, gloc, cir::BoolType::get(fn.getContext()),
                       cir::CastKind::ptr_to_bool, rawLoad.getResult())
                       .getResult();
      }
      Value guardRepl = foundVal;
      if (gdesc.isCount) {
        guardRepl =
            cir::CastOp::create(builder, gloc, gcall.getResult().getType(),
                                cir::CastKind::bool_to_int, guardRepl)
                .getResult();
      }
      gcall.getResult().replaceAllUsesWith(guardRepl);
      cir::eraseWithDebugUses(gcall);
      ++numGuardsRewritten;

      for (auto &[acall, adesc] : fusedMap[gcall]) {
        Location aloc = acall.getLoc();
        builder.setInsertionPoint(acall);
        if (adesc.isFindAccess) {
          auto loadedIter = cir::LoadOp::create(builder, aloc, adesc.iterTy,
                                                iterSlot.getResult());
          loadedIter.setAlignmentAttr(alignAttr);
          acall.getResult().replaceAllUsesWith(loadedIter.getResult());
          cir::eraseWithDebugUses(acall);
          ++numAccessesFused;
          continue;
        }
        Value derefArg;
        if (!adesc.derefTakesNodePtr) {
          derefArg = iterSlot.getResult();
          if (derefArg.getType() != adesc.derefArgPtrTy) {
            derefArg = cir::CastOp::create(builder, aloc, adesc.derefArgPtrTy,
                                           cir::CastKind::bitcast, derefArg)
                           .getResult();
          }
        } else {
          auto voidPtrTy =
              cir::PointerType::get(cir::VoidType::get(fn.getContext()));
          auto ptrToVoidPtrTy = cir::PointerType::get(voidPtrTy);
          Value rawSlot =
              cir::CastOp::create(builder, aloc, ptrToVoidPtrTy,
                                  cir::CastKind::bitcast, iterSlot.getResult())
                  .getResult();
          auto rawLoad = cir::LoadOp::create(builder, aloc, voidPtrTy, rawSlot);
          rawLoad.setAlignmentAttr(alignAttr);
          Value rawNode = rawLoad.getResult();
          derefArg = cir::CastOp::create(builder, aloc, adesc.derefArgPtrTy,
                                         cir::CastKind::bitcast, rawNode)
                         .getResult();
        }
        auto pairPtr = cir::CallOp::create(
            builder, aloc,
            FlatSymbolRefAttr::get(adesc.iterArrowFn.getSymNameAttr()),
            adesc.iterArrowFn.getFunctionType().getReturnType(),
            ValueRange{derefArg});
        auto valPtr = cir::GetMemberOp::create(
            builder, aloc, adesc.valPtrTy, pairPtr.getResult(),
            builder.getStringAttr("second"),
            builder.getIndexAttr(adesc.secondIdx));
        acall.getResult().replaceAllUsesWith(valPtr.getResult());
        cir::eraseWithDebugUses(acall);
        ++numAccessesFused;
      }
      continue;
    }

    // Hoist the `F14ItemIter` slot to the function entry block so loops never
    // grow the stack dynamically.
    builder.setInsertionPointToStart(&entryBlock);
    auto itemSlotPtrTy = cir::PointerType::get(gdesc.itemIterTy);
    auto itemSlot =
        cir::AllocaOp::create(builder, gloc, itemSlotPtrTy, gdesc.itemIterTy,
                              builder.getStringAttr("__f14_fused_item"),
                              builder.getI64IntegerAttr(8));

    // Replace `contains(k)` / `count(k)` with `table_.find(k)` + `!atEnd()`.
    builder.setInsertionPoint(gcall);
    auto tblPtr = cir::GetMemberOp::create(
        builder, gloc, gdesc.tablePtrTy, guardMap,
        builder.getStringAttr("table_"), builder.getIndexAttr(gdesc.tableIdx));
    auto findCall = cir::CallOp::create(
        builder, gloc,
        FlatSymbolRefAttr::get(gdesc.tableFindFn.getSymNameAttr()),
        gdesc.itemIterTy, ValueRange{tblPtr.getResult(), guardKey});
    cir::StoreOp::create(builder, gloc, findCall.getResult(),
                         itemSlot.getResult(), /*isVolatile=*/false,
                         /*isNontemporal=*/false, builder.getI64IntegerAttr(8),
                         /*syncScope=*/{}, /*memOrder=*/{}, /*tbaa=*/{});
    auto atEndCall = cir::CallOp::create(
        builder, gloc, FlatSymbolRefAttr::get(gdesc.atEndFn.getSymNameAttr()),
        cir::BoolType::get(fn.getContext()), ValueRange{itemSlot.getResult()});
    auto foundBool =
        cir::UnaryOp::create(builder, gloc, cir::BoolType::get(fn.getContext()),
                             cir::UnaryOpKind::Not, atEndCall.getResult());
    Value guardRepl = foundBool.getResult();
    if (gdesc.isCount) {
      guardRepl =
          cir::CastOp::create(builder, gloc, gcall.getResult().getType(),
                              cir::CastKind::bool_to_int, guardRepl)
              .getResult();
    }
    gcall.getResult().replaceAllUsesWith(guardRepl);
    cir::eraseWithDebugUses(gcall);
    ++numGuardsRewritten;

    // Replace each dominated `at(k)` / `operator[](k)` with `make{,Const}Iter`
    // + `operator->()->second`.
    for (auto &[acall, adesc] : fusedMap[gcall]) {
      Location aloc = acall.getLoc();
      if (adesc.isFindAccess) {
        builder.setInsertionPoint(acall);
        auto acallTblPtr = cir::GetMemberOp::create(
            builder, aloc, gdesc.tablePtrTy, acall.getArgOperands()[0],
            builder.getStringAttr("table_"),
            builder.getIndexAttr(gdesc.tableIdx));
        auto polPtr = cir::BaseClassAddrOp::create(
            builder, aloc, adesc.polPtrTy, acallTblPtr.getResult(),
            adesc.polOffset, /*assumeNotNull=*/true);
        auto iterVal = cir::CallOp::create(
            builder, aloc,
            FlatSymbolRefAttr::get(adesc.makeIterFn.getSymNameAttr()),
            adesc.iterTy, ValueRange{polPtr.getResult(), itemSlot.getResult()});
        acall.getResult().replaceAllUsesWith(iterVal.getResult());
        cir::eraseWithDebugUses(acall);
        ++numAccessesFused;
        continue;
      }
      builder.setInsertionPointToStart(&entryBlock);
      auto iterSlotPtrTy = cir::PointerType::get(adesc.iterTy);
      auto iterSlot =
          cir::AllocaOp::create(builder, aloc, iterSlotPtrTy, adesc.iterTy,
                                builder.getStringAttr("__f14_fused_iter"),
                                builder.getI64IntegerAttr(8));

      builder.setInsertionPoint(acall);
      // Derive `table_` from `acall`'s own map operand (always dominating
      // `acall`, even when `gcall` lived inside a short-circuit `cir.ternary`).
      auto acallTblPtr = cir::GetMemberOp::create(
          builder, aloc, gdesc.tablePtrTy, acall.getArgOperands()[0],
          builder.getStringAttr("table_"),
          builder.getIndexAttr(gdesc.tableIdx));
      auto polPtr = cir::BaseClassAddrOp::create(
          builder, aloc, adesc.polPtrTy, acallTblPtr.getResult(),
          adesc.polOffset, /*assumeNotNull=*/true);
      auto mkIterCall = cir::CallOp::create(
          builder, aloc,
          FlatSymbolRefAttr::get(adesc.makeIterFn.getSymNameAttr()),
          adesc.iterTy, ValueRange{polPtr.getResult(), itemSlot.getResult()});
      cir::StoreOp::create(builder, aloc, mkIterCall.getResult(),
                           iterSlot.getResult(), /*isVolatile=*/false,
                           /*isNontemporal=*/false,
                           builder.getI64IntegerAttr(8), /*syncScope=*/{},
                           /*memOrder=*/{}, /*tbaa=*/{});
      Value arrowRecv = iterSlot.getResult();
      if (adesc.hasArrowBase) {
        arrowRecv = cir::BaseClassAddrOp::create(
                        builder, aloc, adesc.arrowRecvPtrTy, arrowRecv,
                        adesc.arrowBaseOffset, /*assumeNotNull=*/true)
                        .getResult();
      }
      auto pairPtr = cir::CallOp::create(
          builder, aloc,
          FlatSymbolRefAttr::get(adesc.iterArrowFn.getSymNameAttr()),
          adesc.iterArrowFn.getFunctionType().getReturnType(),
          ValueRange{arrowRecv});
      auto valPtr = cir::GetMemberOp::create(
          builder, aloc, adesc.valPtrTy, pairPtr.getResult(),
          builder.getStringAttr("second"),
          builder.getIndexAttr(adesc.secondIdx));
      acall.getResult().replaceAllUsesWith(valPtr.getResult());
      cir::eraseWithDebugUses(acall);
      ++numAccessesFused;
    }
  }
}

void MapLookupOptPass::shareCrossMapF14Prehash(
    cir::FuncOp fn, SymbolTable &symbols,
    const DenseMap<Operation *, F14PrehashDesc> &prehashFns,
    DenseMap<Operation *, cir::FuncOp> &prehashWrapperCache,
    unsigned &prehashCloneCounter) {
  if (prehashFns.size() < 2)
    return;
  SmallVector<std::pair<cir::CallOp, const F14PrehashDesc *>, 8> phCalls;
  fn.getBody().walk([&](cir::CallOp c) {
    // A call that can unwind to a cleanup or a handler is left alone, as in
    // `optimizeFunction`: its replacement would drop the unwind edge.
    if (c.isIndirect() || c.getException() || !c.getCleanup().empty() ||
        isInExceptionRegion(c) || c.getArgOperands().size() != 2)
      return;
    if (auto callee =
            symbols.lookup<cir::FuncOp>(c.getCalleeAttr().getValue())) {
      auto it = prehashFns.find(callee);
      if (it != prehashFns.end())
        phCalls.push_back({c, &it->second});
    }
  });
  if (phCalls.size() < 2)
    return;

  // Nothing between `c1` and `c2` may write the key. Other vetted F14
  // lookups (`prehashFns`) may sit between them, so a chain of three lookups
  // shares one `computeHash` call.
  mlir::SymbolTableCollection writeFreeSymbols;
  cir::stdlib::WriteFreeCache writeFreeCache;
  // Calls this rewrite created (`computeHash` and the cloned lookups) are
  // read-only too, so an earlier group does not block a later one.
  DenseSet<Operation *> createdPH;
  auto isReadOnlyForKey = [&](Operation *op,
                              ArrayRef<cir::AllocaOp> prot) -> bool {
    if (auto call = dyn_cast<cir::CallOp>(op)) {
      if (createdPH.contains(call) ||
          call.getSideEffect() == cir::SideEffect::Pure ||
          call.getSideEffect() == cir::SideEffect::Const)
        return true;
      if (call.getCalleeAttr()) {
        if (auto callee =
                symbols.lookup<cir::FuncOp>(call.getCalleeAttr().getValue())) {
          if (prehashFns.contains(callee))
            return true;
          // A callee whose body provably writes no memory (checked through
          // its own calls) cannot change the key bytes, e.g. `std::get` on a
          // `std::pair` or `std::vector::operator[]`.
          if (cir::stdlib::isWriteFreeFunction(callee, writeFreeSymbols,
                                               writeFreeCache))
            return true;
        }
      }
      return false;
    }
    if (auto st = dyn_cast<cir::StoreOp>(op)) {
      auto dstSlot = st.getAddr().getDefiningOp<cir::AllocaOp>();
      if (!dstSlot)
        return false;
      for (cir::AllocaOp p : prot)
        if (dstSlot == p)
          return false;
      for (Operation *u : cir::nonDebugUsers(dstSlot.getResult()))
        if (!isa<cir::LoadOp, cir::StoreOp, cir::CopyOp, cir::LifetimeStartOp,
                 cir::LifetimeEndOp>(u))
          return false;
      return true;
    }
    if (auto cp = dyn_cast<cir::CopyOp>(op)) {
      auto dstSlot = cp.getDst().getDefiningOp<cir::AllocaOp>();
      if (!dstSlot)
        return false;
      for (cir::AllocaOp p : prot)
        if (dstSlot == p)
          return false;
      for (Operation *u : cir::nonDebugUsers(dstSlot.getResult()))
        if (!isa<cir::LoadOp, cir::StoreOp, cir::CopyOp, cir::LifetimeStartOp,
                 cir::LifetimeEndOp>(u))
          return false;
      return true;
    }
    if (isa<cir::LoadOp, cir::AllocaOp, cir::ConstantOp, cir::CastOp,
            cir::BinOp, cir::UnaryOp, cir::CmpOp, cir::SelectOp,
            cir::GetMemberOp, cir::PtrStrideOp, cir::BaseClassAddrOp,
            cir::DerivedClassAddrOp, cir::GetGlobalOp, cir::LifetimeStartOp,
            cir::LifetimeEndOp, cir::YieldOp, cir::ReturnOp, cir::BrOp,
            cir::BrCondOp>(op))
      return true;
    return false;
  };

  auto keyQuietBetween = [&](cir::CallOp c1, cir::CallOp c2,
                             ArrayRef<cir::AllocaOp> prot) -> bool {
    if (c1->getBlock() != c2->getBlock())
      return false;
    bool ok = true;
    bool reachedC2 = false;
    for (Operation *cur = cir::nextNonDebugOp(c1); cur;
         cur = cir::nextNonDebugOp(cur)) {
      if (cur == c2) {
        reachedC2 = true;
        break;
      }
      if (auto ifOp = dyn_cast<cir::IfOp>(cur)) {
        // An `if` whose only branch returns, or whose arms do not write the
        // key, keeps the key unchanged on the path to `c2`.
        bool thenExits = regionAlwaysExits(ifOp.getThenRegion());
        bool elseEmpty = ifOp.getElseRegion().empty();
        if (thenExits && elseEmpty)
          continue;
        bool bodyOk = true;
        ifOp->walk([&](Operation *nested) {
          if (nested == ifOp ||
              isa<cir::ScopeOp, cir::TernaryOp, cir::IfOp>(nested))
            return;
          if (!isReadOnlyForKey(nested, prot))
            bodyOk = false;
        });
        if (!bodyOk) {
          ok = false;
          break;
        }
        continue;
      }
      if (isa<cir::ScopeOp, cir::TernaryOp>(cur)) {
        bool regOk = true;
        cur->walk([&](Operation *nested) {
          if (nested == cur || isa<cir::ScopeOp, cir::TernaryOp>(nested))
            return;
          if (!isReadOnlyForKey(nested, prot))
            regOk = false;
        });
        if (!regOk) {
          ok = false;
          break;
        }
        continue;
      }
      if (!isReadOnlyForKey(cur, prot)) {
        ok = false;
        break;
      }
    }
    return ok && reachedC2;
  };

  ModuleOp mod = fn->getParentOfType<ModuleOp>();
  auto getPrehashedWrapper = [&](const F14PrehashDesc &desc) -> cir::FuncOp {
    cir::FuncOp outer = desc.chain.front();
    if (auto it = prehashWrapperCache.find(outer);
        it != prehashWrapperCache.end())
      return it->second;
    // Each function in the chain must call the next one (the leaf:
    // `computeHash`) exactly once, or the clone cannot rewire it. The call
    // must have no unwind edge, which the rewired call would drop.
    auto singleCallTo = [](cir::FuncOp f, cir::FuncOp target) {
      unsigned n = 0;
      bool noUnwind = true;
      f.getBody().walk([&](cir::CallOp c) {
        if (!c.getCalleeAttr() ||
            c.getCalleeAttr().getValue() != target.getSymName())
          return;
        ++n;
        noUnwind &= !c.getException() && c.getCleanup().empty() &&
                    !isInExceptionRegion(c);
      });
      return n == 1 && noUnwind;
    };
    cir::FuncOp leaf = desc.chain.back();
    bool clonable = singleCallTo(leaf, desc.computeHashFn);
    for (size_t k = 0; clonable && k + 1 < desc.chain.size(); ++k)
      clonable = singleCallTo(desc.chain[k], desc.chain[k + 1]);
    cir::FuncOp curRepl;
    if (clonable)
      curRepl = cloneWithPrehashedArg(mod, symbols, leaf, desc.hashPairTy,
                                      desc.computeHashFn, cir::FuncOp{},
                                      prehashCloneCounter);
    for (int k = static_cast<int>(desc.chain.size()) - 2; curRepl && k >= 0;
         --k) {
      curRepl = cloneWithPrehashedArg(mod, symbols, desc.chain[k],
                                      desc.hashPairTy, desc.chain[k + 1],
                                      curRepl, prehashCloneCounter);
    }
    prehashWrapperCache[outer] = curRepl;
    return curRepl;
  };

  // Indexed by `phCalls` position, so an erased call is never touched again.
  SmallVector<bool> rewritten(phCalls.size(), false);
  for (size_t i = 0; i < phCalls.size(); ++i) {
    if (rewritten[i])
      continue;
    cir::CallOp c1 = phCalls[i].first;
    const F14PrehashDesc &d1 = *phCalls[i].second;
    KeyIdentity k1 = canonicalKey(c1.getArgOperands()[1]);
    SmallVector<size_t, 4> group;
    for (size_t j = i + 1; j < phCalls.size(); ++j) {
      if (rewritten[j])
        continue;
      cir::CallOp c2 = phCalls[j].first;
      const F14PrehashDesc &d2 = *phCalls[j].second;
      if (d1.hashPairTy != d2.hashPairTy || d1.canonKeyTy != d2.canonKeyTy ||
          d1.canonHasherTy != d2.canonHasherTy ||
          d1.canonLookupTy != d2.canonLookupTy ||
          c1.getArgOperands()[1].getType() != c2.getArgOperands()[1].getType())
        continue;
      SmallVector<cir::AllocaOp, 6> protectedSlots;
      SmallVector<std::pair<cir::LoadOp, cir::AllocaOp>, 4> loadsA, loadsB;
      KeyIdentity k2 = canonicalKey(c2.getArgOperands()[1]);
      if (!sameKey(k1, k2, &protectedSlots, &loadsA, &loadsB))
        continue;
      if (!loadsFreshAtOps(loadsA, c1, loadsB, c2))
        continue;
      if (k1.slot)
        protectedSlots.push_back(k1.slot);
      if (k2.slot && k2.slot != k1.slot)
        protectedSlots.push_back(k2.slot);
      if (!keyQuietBetween(c1, c2, protectedSlots))
        continue;
      group.push_back(j);
    }
    if (group.empty())
      continue;
    if (!getPrehashedWrapper(d1) || llvm::any_of(group, [&](size_t j) {
          return !getPrehashedWrapper(*phCalls[j].second);
        }))
      continue;

    OpBuilder b(c1);
    auto tblPtr = cir::GetMemberOp::create(
        b, c1.getLoc(), d1.tablePtrTy, c1.getArgOperands()[0],
        b.getStringAttr("table_"), b.getIndexAttr(d1.tableIdx));
    auto hashCall = cir::CallOp::create(
        b, c1.getLoc(),
        FlatSymbolRefAttr::get(cir::FuncOp(d1.computeHashFn).getSymNameAttr()),
        d1.hashPairTy, ValueRange{tblPtr.getResult(), c1.getArgOperands()[1]});
    createdPH.insert(hashCall);
    Value hpVal = hashCall.getResult();

    auto rewriteOne = [&](size_t idx) {
      cir::CallOp c = phCalls[idx].first;
      cir::FuncOp phFn = getPrehashedWrapper(*phCalls[idx].second);
      OpBuilder cb(c);
      auto newCall = cir::CallOp::create(
          cb, c.getLoc(), FlatSymbolRefAttr::get(phFn.getSymNameAttr()),
          c.getResult().getType(),
          ValueRange{c.getArgOperands()[0], c.getArgOperands()[1], hpVal});
      createdPH.insert(newCall);
      c.getResult().replaceAllUsesWith(newCall.getResult());
      rewritten[idx] = true;
      cir::eraseWithDebugUses(c);
      ++numAccessesFused;
    };
    rewriteOne(i);
    for (size_t j : group)
      rewriteOne(j);
  }
}

} // namespace

std::unique_ptr<Pass> mlir::createMapLookupOptPass() {
  return std::make_unique<MapLookupOptPass>();
}

std::unique_ptr<Pass> mlir::createMapLookupOptPass(clang::ASTContext *astCtx) {
  return std::make_unique<MapLookupOptPass>(astCtx);
}
