//===- MoveOpt.cpp - optimize copies to moves -----------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MoveOpt.h"
#include "MoveSemanticsUtils.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/Threading.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"

#include <functional>
#include <optional>

#define DEBUG_TYPE "cir-move-opt"

// Opt-in, default off. The copied-from object's own destructor does not keep
// it alive: after the copy becomes a move, that destructor runs on the
// moved-from object, which every type must accept. Without this the
// destructor reads the object, so a local with a non-trivial destructor is
// alive after every copy of it and copy-to-move can only reach objects with
// no destructor call in the function.
static llvm::cl::opt<bool> ClMoveOptOwnDtorEndsLife(
    "cir-move-opt-own-dtor-ends-life", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("cir-move-opt: the copied-from object's own destructor "
                   "is not a use for the last-use test"));

// On by default: a copy becomes a move only when provenEquivalent() shows the
// two calls behave the same. Off restores the earlier rule, which swapped any
// copy special member for the move one; that is unsound and is kept only to
// measure what the proof costs.
static llvm::cl::opt<bool> ClMoveOptRequireEquivalence(
    "cir-move-opt-require-equivalence", llvm::cl::init(true), llvm::cl::Hidden,
    llvm::cl::desc("cir-move-opt: rewrite a copy into a move only when the "
                   "copy and the move special member are proven to behave "
                   "the same"));

// NOTE: counters are ALWAYS_ENABLED_STATISTIC (not plain
// STATISTIC) so they keep counting on the shipping/release (NDEBUG) toolchain
// where plain STATISTIC is a no-op. The opportunity-analysis pipeline
// serializes these aggregates, so they must survive on release.

// --- copy-to-move (cir-move-opt) ---
ALWAYS_ENABLED_STATISTIC(
    NumMOCopyToMove,
    "move-opt: copy constructors transformed into move constructors");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedNoMoveFunc,
    "move-opt: copy-to-move rejected — no move constructor/assignment "
    "available for the record");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedExtraCallArgs,
    "move-opt: copy-to-move rejected — copy call has parameters beyond "
    "(this, source), e.g. the VTT of a base-object constructor");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedMoveFuncAmbiguous,
    "move-opt: copy-to-move rejected — several move functions of the record "
    "match the copy's signature, with the same structor variant");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedNoexceptDivergence,
    "move-opt: copy-to-move rejected — the copy is noexcept and the move is "
    "not");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedConstSource,
    "move-opt: copy-to-move rejected — the copied-from object is const");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedSelfAssign,
    "move-opt: copy-to-move rejected — source and destination may be the same "
    "object");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedUnknownPointee,
    "move-opt: copy-to-move rejected — pointee may be unknown");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedEscaped,
    "move-opt: copy-to-move rejected — pointee may have escaped");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedNotLastUse,
    "move-opt: copy-to-move rejected — copied object alive after the copy");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedPtaNoEvidence,
    "move-opt: copy-to-move rejected — the points-to analysis produced no "
    "evidence for the copied object (it surrendered on this function or on "
    "the module). Watch this one when tuning the PointsToAnalysis budgets: "
    "before it existed these sites were APPLIED, not rejected");
ALWAYS_ENABLED_STATISTIC(
    NumMORejectedNotEquivalent,
    "move-opt: copy-to-move rejected — the copy and the move special member "
    "are not proven to behave the same");

// MoveOptPass method implementations

// --- copy/move equivalence ---------------------------------------------------
//
// Replacing a copy with a move is sound only if the program cannot tell the
// difference once the copied-from object is dead. The language promises
// nothing of the kind: a user-written copy constructor may log, count or
// register itself, a container's copy runs every element's copy constructor
// while its move runs none, and a copied shared_ptr adds an owner the moved
// one does not (use_count() sees it). So the pass proves equivalence per
// (copy, move) pair, and declines otherwise. Three proofs:
//
//  1. Both special members are trivial: each copies the object's bytes.
//  2. The record is a vetted value type (isValueTypeName): std::basic_string
//     over std::allocator, std::vector over std::allocator, std::optional and
//     folly::Optional of such types, arithmetic types and pointers, and
//     fixed-size Eigen matrices. The standard specifies both results as the
//     source's value ([string.cons], [vector.cons], [optional.ctor]);
//     std::allocator's calls to ::operator new and ::operator delete are
//     unspecified in number and time ([allocator.members]); and the elements
//     have no special members or destructors to run. That last part matters:
//     a move hands what the source owns to the destination, so it is released
//     when the destination dies instead of when the source does. For a
//     reference-counted handle that moves the managed object's destructor,
//     which is why no handle type is on the list. A program may not declare
//     its own types in namespace std.
//  3. The two bodies are the same code, op for op, except that where the
//     copy calls a callee the move calls another one, and that pair is
//     itself a copy and a move of one record proven equivalent. This covers
//     memberwise (defaulted) special members of records whose members are
//     covered, and user-written ones whose copy and move do the same.
//
// Everything else is declined, std containers and smart pointers included.

static llvm::StringRef stripStdPrefix(llvm::StringRef name) {
  name = name.trim();
  if (!name.consume_front("std::"))
    return {};
  if (name.starts_with("__")) {
    size_t sep = name.find("::");
    if (sep == llvm::StringRef::npos)
      return {};
    name = name.drop_front(sep + 2);
  }
  return name;
}

// Split the top-level template arguments of `args`, which starts right after
// the opening '<' and runs to the end of the name. Returns false unless the
// name ends with the matching '>'.
static bool splitTemplateArgs(llvm::StringRef args,
                              llvm::SmallVectorImpl<llvm::StringRef> &out) {
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0, e = args.size(); i != e; ++i) {
    char c = args[i];
    if (c == '<' || c == '(' || c == '[') {
      ++depth;
    } else if (c == ')' || c == ']') {
      --depth;
    } else if (c == '>') {
      if (depth == 0) {
        out.push_back(args.slice(start, i).trim());
        return args.drop_front(i + 1).trim().empty();
      }
      --depth;
    } else if (c == ',' && depth == 0) {
      out.push_back(args.slice(start, i).trim());
      start = i + 1;
    }
  }
  return false;
}

static bool isStdStringName(llvm::StringRef fullName) {
  llvm::StringRef name = stripStdPrefix(fullName);
  // ClangIR may name the record after the standard typedef it was first
  // spelled through. Each of these names a basic_string over std::allocator.
  if (llvm::is_contained(
          {"string", "wstring", "u8string", "u16string", "u32string"}, name))
    return true;
  if (!name.consume_front("basic_string<"))
    return false;
  llvm::SmallVector<llvm::StringRef, 3> args;
  if (!splitTemplateArgs(name, args) || args.size() != 3)
    return false;
  llvm::StringRef charType = args[0];
  if (!llvm::is_contained(
          {"char", "wchar_t", "char8_t", "char16_t", "char32_t"}, charType))
    return false;
  auto isStdTemplateOf = [&](llvm::StringRef arg, llvm::StringRef tmpl) {
    llvm::StringRef rest = stripStdPrefix(arg);
    if (!rest.consume_front(tmpl) || !rest.consume_front("<"))
      return false;
    llvm::SmallVector<llvm::StringRef, 1> inner;
    return splitTemplateArgs(rest, inner) && inner.size() == 1 &&
           inner[0] == charType;
  };
  return isStdTemplateOf(args[1], "char_traits") &&
         isStdTemplateOf(args[2], "allocator");
}

static bool isArithmeticName(llvm::StringRef name) {
  return llvm::is_contained(
      {"bool", "char", "signed char", "unsigned char", "wchar_t", "char8_t",
       "char16_t", "char32_t", "short", "unsigned short", "int", "unsigned int",
       "long", "unsigned long", "long long", "unsigned long long", "float",
       "double", "long double"},
      name);
}

// A type, named as ClangIR prints it, whose copy and move give the same
// value, run no code the program can observe, and whose destruction runs none
// either, so it does not matter which of the two objects is destroyed when.
// Arithmetic types and pointers; the strings above; and std::vector over
// std::allocator, std::optional and folly::Optional of such a type, whose
// copy and move the standard (or folly) specifies element by element.
static bool isValueTypeName(llvm::StringRef name, unsigned depth = 0,
                            bool allowPointer = true) {
  name = name.trim();
  if (depth > 8 || name.empty())
    return false;
  if (isArithmeticName(name))
    return true;
  if (allowPointer && name.ends_with("*"))
    return true;
  if (isStdStringName(name))
    return true;
  llvm::SmallVector<llvm::StringRef, 2> args;
  llvm::StringRef rest = stripStdPrefix(name);
  if (rest.consume_front("vector<")) {
    if (!splitTemplateArgs(rest, args) || args.size() != 2)
      return false;
    llvm::StringRef alloc = stripStdPrefix(args[1]);
    llvm::SmallVector<llvm::StringRef, 1> allocArgs;
    return alloc.consume_front("allocator<") &&
           splitTemplateArgs(alloc, allocArgs) && allocArgs.size() == 1 &&
           allocArgs[0] == args[0] &&
           isValueTypeName(args[0], depth + 1, allowPointer);
  }
  rest = stripStdPrefix(name);
  if (rest.consume_front("optional<"))
    return splitTemplateArgs(rest, args) && args.size() == 1 &&
           isValueTypeName(args[0], depth + 1, allowPointer);
  rest = name;
  if (rest.consume_front("folly::Optional<"))
    return splitTemplateArgs(rest, args) && args.size() == 1 &&
           isValueTypeName(args[0], depth + 1, allowPointer);
  return false;
}

// Fixed-size Eigen matrices and quaternions of an arithmetic scalar hold
// their coefficients inline; copy and move both copy them.
static bool isFixedSizeEigenName(llvm::StringRef name) {
  llvm::SmallVector<llvm::StringRef, 6> args;
  if (name.consume_front("Eigen::Matrix<")) {
    if (!splitTemplateArgs(name, args) || args.size() != 6 ||
        !isArithmeticName(args[0]))
      return false;
    // Rows, columns and the maximum rows and columns are fixed (not
    // Eigen::Dynamic, which prints as -1).
    for (unsigned i : {1u, 2u, 4u, 5u}) {
      unsigned long long v;
      if (args[i].getAsInteger(10, v))
        return false;
    }
    return true;
  }
  if (name.consume_front("Eigen::Quaternion<"))
    return splitTemplateArgs(name, args) && args.size() == 2 &&
           isArithmeticName(args[0]);
  return false;
}

static bool isVettedValueRecord(mlir::Type type) {
  auto rec = mlir::dyn_cast<cir::RecordType>(type);
  if (!rec || !rec.getName())
    return false;
  llvm::StringRef name = rec.getName().getValue();
  return isValueTypeName(name) || isFixedSizeEigenName(name);
}

// Returns true if a value of CIR type `ty` may hold a raw pointer or
// non-owning view (`char *`, `std::string_view`, `std::span`, `folly::Range`,
// a pointer-holding struct/union/array, or a container of pointers such as
// `std::vector<char *>`). Pointer-free vetted owning containers (`std::string`,
// `std::vector<int>`, `std::optional<std::string>`, fixed-size `Eigen::Matrix`/
// `Quaternion`) return false: their internal pointers are private owned
// allocations rather than views into a sibling member.
static bool mayContainSiblingPointer(mlir::Type ty, unsigned depth = 0) {
  if (depth > 8)
    return true;
  if (mlir::isa<cir::PointerType, cir::DataMemberType, cir::MethodType>(ty))
    return true;
  if (auto arr = mlir::dyn_cast<cir::ArrayType>(ty))
    return mayContainSiblingPointer(arr.getElementType(), depth + 1);
  if (auto vec = mlir::dyn_cast<cir::VectorType>(ty))
    return mayContainSiblingPointer(vec.getElementType(), depth + 1);
  if (auto rec = mlir::dyn_cast<cir::RecordType>(ty)) {
    if (rec.getName()) {
      llvm::StringRef name = rec.getName().getValue();
      if (isValueTypeName(name, /*depth=*/0, /*allowPointer=*/false) ||
          isFixedSizeEigenName(name))
        return false;
    }
    if (rec.isIncomplete())
      return true;
    for (mlir::Type member : rec.getMembers())
      if (mayContainSiblingPointer(member, depth + 1))
        return true;
    return false;
  }
  return false;
}

// The record a copy or move special member belongs to, and whether it is a
// constructor (as opposed to an assignment), a copy, and trivial.
struct SpecialMemberInfo {
  mlir::Type record;
  bool isCtor = false;
  bool isCopy = false;
  bool isMove = false;
  bool isTrivial = false;
};

static std::optional<SpecialMemberInfo> getCopyMoveInfo(cir::FuncOp func) {
  auto sm = func.getCxxSpecialMember();
  if (!sm)
    return std::nullopt;
  SpecialMemberInfo info;
  if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*sm)) {
    info.record = ctor.getType();
    info.isCtor = true;
    info.isCopy = ctor.getCtorKind() == cir::CtorKind::Copy;
    info.isMove = ctor.getCtorKind() == cir::CtorKind::Move;
    info.isTrivial = ctor.getIsTrivial();
  } else if (auto assign = mlir::dyn_cast<cir::CXXAssignAttr>(*sm)) {
    info.record = assign.getType();
    info.isCopy = assign.getAssignKind() == cir::AssignKind::Copy;
    info.isMove = assign.getAssignKind() == cir::AssignKind::Move;
    info.isTrivial = assign.getIsTrivial();
  } else {
    return std::nullopt;
  }
  if (!info.isCopy && !info.isMove)
    return std::nullopt;
  return info;
}

bool MoveOptPass::provenEquivalent(cir::FuncOp copyFunc, cir::FuncOp moveFunc) {
  std::lock_guard<std::mutex> lock(equivalence.mutex);
  return provenEquivalentLocked(copyFunc, moveFunc) != EquivKind::None;
}

MoveOptPass::EquivKind MoveOptPass::calleesMatch(cir::FuncOp copyCallee,
                                                 cir::FuncOp moveCallee) {
  if (!copyCallee || !moveCallee)
    return EquivKind::None;
  if (copyCallee == moveCallee)
    return EquivKind::Identical;
  return provenEquivalentLocked(copyCallee, moveCallee);
}

MoveOptPass::EquivKind
MoveOptPass::provenEquivalentLocked(cir::FuncOp copyFunc,
                                    cir::FuncOp moveFunc) {
  auto copyInfo = getCopyMoveInfo(copyFunc);
  auto moveInfo = getCopyMoveInfo(moveFunc);
  if (!copyInfo || !moveInfo || !copyInfo->isCopy || !moveInfo->isMove ||
      copyInfo->isCtor != moveInfo->isCtor ||
      copyInfo->record != moveInfo->record)
    return EquivKind::None;

  auto key = std::make_pair(copyFunc.getOperation(), moveFunc.getOperation());
  auto cached = equivalence.cache.find(key);
  if (cached != equivalence.cache.end())
    return cached->second;
  // A record that reaches itself through its members: refuse rather than
  // assume.
  if (!equivalence.inProgress.insert(key).second)
    return EquivKind::None;

  EquivKind result = EquivKind::None;
  if (copyInfo->isTrivial && moveInfo->isTrivial)
    result = EquivKind::Identical;
  else if (isVettedValueRecord(copyInfo->record))
    result = EquivKind::ValueMove;
  else
    result = bodiesMatch(copyFunc, moveFunc);

  equivalence.inProgress.erase(key);
  equivalence.cache[key] = result;
  return result;
}

// Op-for-op comparison of the two bodies. Values and blocks of the copy are
// mapped to those of the move as the walk goes; any difference other than a
// matching callee pair fails the proof.
// The function whose body a call of `func` runs: an alias's target, followed
// through aliases, or null for an ifunc, whose target the loader picks.
static cir::FuncOp getBodyOwner(cir::FuncOp func, mlir::SymbolTable &symTab) {
  for (unsigned depth = 0; func && depth < 8; ++depth) {
    if (func->hasAttr("cir.ifunc"))
      return {};
    std::optional<llvm::StringRef> aliasee = func.getAliasee();
    if (!aliasee)
      return func;
    func = symTab.lookup<cir::FuncOp>(*aliasee);
  }
  return {};
}

MoveOptPass::EquivKind MoveOptPass::bodiesMatch(cir::FuncOp copyFunc,
                                                cir::FuncOp moveFunc) {
  auto origCopyInfo = getCopyMoveInfo(copyFunc);
  // An alias is a definition with no body of its own: compare its target's.
  copyFunc = getBodyOwner(copyFunc, *symTable);
  moveFunc = getBodyOwner(moveFunc, *symTable);
  if (!copyFunc || !moveFunc)
    return EquivKind::None;
  if (copyFunc.isDeclaration() || moveFunc.isDeclaration())
    return EquivKind::None;
  if (copyFunc.getFunctionType() != moveFunc.getFunctionType())
    return EquivKind::None;

  llvm::DenseMap<mlir::Value, mlir::Value> values;
  llvm::DenseMap<mlir::Block *, mlir::Block *> blocks;
  bool sawValueMove = false;

  std::function<bool(mlir::Region &, mlir::Region &)> regionsMatch;
  auto opsMatch = [&](mlir::Operation &a, mlir::Operation &b) -> bool {
    if (a.getName() != b.getName() ||
        a.getNumOperands() != b.getNumOperands() ||
        a.getNumResults() != b.getNumResults() ||
        a.getNumRegions() != b.getNumRegions() ||
        a.getNumSuccessors() != b.getNumSuccessors())
      return false;
    for (auto [va, vb] : llvm::zip(a.getOperands(), b.getOperands())) {
      auto it = values.find(va);
      if (it == values.end() || it->second != vb)
        return false;
    }
    for (auto [ra, rb] : llvm::zip(a.getResults(), b.getResults())) {
      if (ra.getType() != rb.getType())
        return false;
      values[ra] = rb;
    }
    for (auto [sa, sb] : llvm::zip(a.getSuccessors(), b.getSuccessors())) {
      auto it = blocks.find(sa);
      if (it == blocks.end() || it->second != sb)
        return false;
    }
    if (auto callA = mlir::dyn_cast<cir::CallOp>(a)) {
      auto callB = mlir::cast<cir::CallOp>(b);
      mlir::NamedAttrList attrsA(a.getAttrDictionary());
      mlir::NamedAttrList attrsB(b.getAttrDictionary());
      attrsA.erase(callA.getCalleeAttrName());
      attrsB.erase(callB.getCalleeAttrName());
      if (attrsA.getDictionary(a.getContext()) !=
          attrsB.getDictionary(b.getContext()))
        return false;
      if (callA.getCalleeAttr() != callB.getCalleeAttr()) {
        // Both direct, and a copy/move pair proven equivalent.
        if (!callA.getCalleeAttr() || !callB.getCalleeAttr())
          return false;
        EquivKind sub = calleesMatch(callA.getDirectCallee(*symTable),
                                     callB.getDirectCallee(*symTable));
        if (sub == EquivKind::None)
          return false;
        if (sub == EquivKind::ValueMove)
          sawValueMove = true;
      }
    } else if (auto initA = mlir::dyn_cast<cir::ObjInitOp>(a)) {
      // Under -cir-object-ops a member's construction is a cir.obj.init,
      // whose kind and constructor differ in a copy/move pair exactly as the
      // call in its body does. The body is compared below, so the kinds only
      // have to be equal or a copy against a move.
      auto initB = mlir::cast<cir::ObjInitOp>(b);
      if (initA.getOwnership() != initB.getOwnership() ||
          (initA.getKind() != initB.getKind() &&
           (initA.getKind() != cir::ObjInitKind::Copy ||
            initB.getKind() != cir::ObjInitKind::Move)))
        return false;
      mlir::NamedAttrList attrsA(a.getAttrDictionary());
      mlir::NamedAttrList attrsB(b.getAttrDictionary());
      for (mlir::NamedAttrList *attrs : {&attrsA, &attrsB}) {
        attrs->erase(initA.getKindAttrName());
        attrs->erase(initA.getCtorAttrName());
      }
      if (attrsA.getDictionary(a.getContext()) !=
          attrsB.getDictionary(b.getContext()))
        return false;
    } else if (a.getAttrDictionary() != b.getAttrDictionary()) {
      return false;
    }
    for (auto [rga, rgb] : llvm::zip(a.getRegions(), b.getRegions()))
      if (!regionsMatch(rga, rgb))
        return false;
    return true;
  };

  regionsMatch = [&](mlir::Region &ra, mlir::Region &rb) -> bool {
    if (ra.getBlocks().size() != rb.getBlocks().size())
      return false;
    for (auto [ba, bb] : llvm::zip(ra, rb)) {
      if (ba.getNumArguments() != bb.getNumArguments())
        return false;
      blocks[&ba] = &bb;
      for (auto [aa, ab] : llvm::zip(ba.getArguments(), bb.getArguments())) {
        if (aa.getType() != ab.getType())
          return false;
        values[aa] = ab;
      }
    }
    for (auto [ba, bb] : llvm::zip(ra, rb)) {
      auto ia = ba.begin(), ea = ba.end();
      auto ib = bb.begin(), eb = bb.end();
      for (; ia != ea && ib != eb; ++ia, ++ib)
        if (!opsMatch(*ia, *ib))
          return false;
      if (ia != ea || ib != eb)
        return false;
    }
    return true;
  };

  if (!regionsMatch(copyFunc.getBody(), moveFunc.getBody()))
    return EquivKind::None;
  // When copy and move differ on at least one non-trivial container subobject
  // (moving a container steals its buffer), a sibling raw pointer or view
  // member can alias the moved-from container's buffer, making move observable
  // vs copy.
  if (sawValueMove) {
    if (!origCopyInfo || mayContainSiblingPointer(origCopyInfo->record))
      return EquivKind::None;
    return EquivKind::ValueMove;
  }
  return EquivKind::Identical;
}

// MoveOptPass method implementations

// Is the callee marked nothrow? A copy that cannot throw must not be replaced
// by a move that can: inside a noexcept function that turns a path which
// provably could not throw into a call to std::terminate. Under
// -fno-exceptions every function carries the attribute, so both sides agree
// and the check costs nothing.
static bool isNothrowFunc(cir::FuncOp func) {
  if (auto extraAttrs = func.getExtraAttrs())
    return extraAttrs->getElements().get("nothrow") != nullptr;
  return false;
}

// Classify a callee as a copy constructor or copy assignment operator.
//
// This reads the `special_member<#cir.cxx_ctor/#cir.cxx_assign>` attribute,
// the same round-trippable source the dead-moved-from-dtor half of this pass
// uses. It used to read cir::FuncOp::getAstAttr() instead -- an opaque pointer
// into the clang AST that is never printed and never parsed -- which meant the
// copy->move transform silently classified every call as "not a copy" outside
// an in-process CIRGen pipeline: no IR-level test could ever exercise it, and
// candidates were dropped before any counter or remark, so evaluate-only and
// OpportunityScan under-reported it by construction. See
// move-opt-ast-attr-dependency.cir.
bool MoveOptPass::isCopy(cir::CallOp call) {
  // Under -cir-object-ops a complete-object constructor call sits in a
  // cir.obj.init, which says whether it copies.
  if (auto init = mlir::dyn_cast_or_null<cir::ObjInitOp>(call->getParentOp()))
    if (cir::isObjInitCall(init, call))
      return init.getKind() == cir::ObjInitKind::Copy;
  auto calleeFunc = call.getDirectCallee(*symTable);
  if (!calleeFunc)
    return false;
  auto specialMember = calleeFunc.getCxxSpecialMember();
  if (!specialMember)
    return false;

  if (auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(*specialMember))
    return ctorAttr.getCtorKind() == cir::CtorKind::Copy;

  if (auto assignAttr = mlir::dyn_cast<cir::CXXAssignAttr>(*specialMember))
    return assignAttr.getAssignKind() == cir::AssignKind::Copy;

  return false;
}

bool MoveOptPass::isLastUse(cir::CallOp call, PointsToAnalysis &pta,
                            LiveObjectAnalysis &liveObjects) {
  // Get the pointer being moved.
  auto &ptrUse = call->getOpOperand(1);

  // Unpack the pointer use.
  auto ptr = ptrUse.get();

  // Before reading the set: did the analysis ever reason about this pointer?
  // If it surrendered, every gate below passes vacuously on an empty set and
  // the copy becomes a move on no evidence.
  if (!pta.hasEvidenceFor(ptr)) {
    ++NumMORejectedPtaNoEvidence;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopiedPtaNoEvidence,
        "points-to analysis produced no evidence for the copied object");
    return false;
  }

  // Get the set of objects that could be used.
  const auto &pointsTo = pta.valPointsTo[ptr];

  if (pointsTo.contains(pta.unknown())) {
    ++NumMORejectedUnknownPointee;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopiedMayBeUnknown,
        "copied object may be unknown");
    return false;
  }

  // Self-assignment. A move special member typically steals from its source
  // and leaves it empty, which destroys the value when source and destination
  // are the same object; the copy it replaces is required to be self-safe
  // (the canonical `if (this != &o)` guard) and the move is not. The liveness
  // gate below does not catch this -- in `a = a;` the source really is dead
  // afterwards -- so it has to be its own check.
  //
  // Placed after the unknown-pointee check so that two unknown sets do not
  // "intersect" and reject everything.
  auto dest = call->getOpOperand(0).get();
  const auto &destPointsTo = pta.valPointsTo[dest];
  bool mayBeSelf = dest == ptr || destPointsTo.contains(pta.unknown());
  if (!mayBeSelf)
    for (auto obj : pointsTo)
      if (destPointsTo.contains(obj)) {
        mayBeSelf = true;
        break;
      }
  if (mayBeSelf) {
    ++NumMORejectedSelfAssign;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopySelfAssign,
        "source and destination of the copy may be the same object");
    return false;
  }

  // Have any of the pointees escaped out?
  const auto &escaped = pta.memPointsTo[pta.unknown()];
  for (auto obj : pointsTo) {
    if (escaped.contains(obj)) {
      ++NumMORejectedEscaped;
      cir::emitOptimizationRemarkMissed(call, "cir-move-opt",
                                        cir::OptRejectReason::MoCopiedMayEscape,
                                        "copied object may have escaped");
      return false;
    }
  }

  // Query the memory analysis.
  if (!liveObjects.isLastUse(ptrUse)) {
    ++NumMORejectedNotLastUse;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopiedAliveAfterUse,
        "copied object is alive after use");
    return false;
  }

  return true;
}

// Index every move constructor / move assignment operator in the module by the
// record type it belongs to. One walk instead of a symbol lookup per candidate.
void MoveOptPass::buildMoveFuncTables() {
  moveCtorsByType.clear();
  moveAssignsByType.clear();

  theModule.walk([&](cir::FuncOp func) {
    auto specialMember = func.getCxxSpecialMember();
    if (!specialMember)
      return;

    if (auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(*specialMember)) {
      if (ctorAttr.getCtorKind() == cir::CtorKind::Move)
        moveCtorsByType[ctorAttr.getType()].push_back(func);
      return;
    }

    if (auto assignAttr = mlir::dyn_cast<cir::CXXAssignAttr>(*specialMember))
      if (assignAttr.getAssignKind() == cir::AssignKind::Move)
        moveAssignsByType[assignAttr.getType()].push_back(func);
  });
}

cir::FuncOp MoveOptPass::getMoveFuncFor(cir::CallOp call, bool *ambiguous) {
  if (ambiguous)
    *ambiguous = false;

  auto copyFunc = call.getDirectCallee(*symTable);
  if (!copyFunc)
    return {};
  auto specialMember = copyFunc.getCxxSpecialMember();
  if (!specialMember)
    return {};

  // Same record, same flavour of special member: a copy ctor can only become a
  // move ctor, a copy assignment only a move assignment.
  const llvm::SmallVector<cir::FuncOp, 1> *candidates = nullptr;
  if (auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(*specialMember)) {
    if (ctorAttr.getCtorKind() != cir::CtorKind::Copy)
      return {};
    auto it = moveCtorsByType.find(ctorAttr.getType());
    if (it != moveCtorsByType.end())
      candidates = &it->second;
  } else if (auto assignAttr =
                 mlir::dyn_cast<cir::CXXAssignAttr>(*specialMember)) {
    if (assignAttr.getAssignKind() != cir::AssignKind::Copy)
      return {};
    auto it = moveAssignsByType.find(assignAttr.getType());
    if (it != moveAssignsByType.end())
      candidates = &it->second;
  }
  if (!candidates)
    return {};

  // The rewrite only swaps the callee symbol, so the replacement must have the
  // copy's exact function type -- otherwise the call is left malformed.
  //
  // The function type alone is not enough to pick a structor variant. It
  // separates C1 from C2 only for a class with virtual bases, where C2 carries
  // the extra VTT parameter; with no virtual bases both variants have the same
  // signature and both carry `#cir.cxx_ctor<T, move, ...>`, so the filter below
  // used to see two indistinguishable candidates and bail. That was the single
  // largest source of declined rewrites in one app's census (55,584 of
  // 178,966 candidates, 31%) -- representation debt, not a soundness limit.
  // The variant recorded on the attribute now disambiguates them directly.
  //
  // It is used as a tie-breaker rather than a filter. Not every variant of a
  // move constructor is necessarily emitted, so requiring an exact variant
  // match outright would decline rewrites the signature filter alone used to
  // accept: with no virtual bases C1 and C2 are the same code, so a lone
  // candidate of the other variant is still the right callee. Preferring the
  // exact variant and falling back to the signature match keeps this a pure
  // widening -- it can only turn ambiguity into a rewrite, never the reverse.
  auto variantOf = [](cir::FuncOp f) -> cir::StructorVariant {
    if (auto sm = f.getCxxSpecialMember())
      if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(*sm))
        return ctor.getVariant();
    return cir::StructorVariant::Unknown;
  };
  // Assignment operators are not structors: their variant is Unknown on both
  // sides, so the exact-match pass below never fires and nothing changes.
  cir::StructorVariant copyVariant = variantOf(copyFunc);

  // On a merged module, a record can carry special members from several
  // translation units. For a record with external identity that is fine --
  // ODR makes them the same functions -- but a TU-local record (an
  // anonymous-namespace class, a lambda closure) that cir-link unified with a
  // look-alike from another input would otherwise lend this copy that input's
  // move function. Local-linkage functions carry the input they came from;
  // only a candidate from the copy's own input, or with external linkage like
  // the copy itself, is the copy's move.
  auto linkUnit = [](cir::FuncOp f) {
    return f->getAttr(mlir::CIRLinkUnitAttrName);
  };
  mlir::Attribute copyUnit = linkUnit(copyFunc);

  llvm::SmallVector<cir::FuncOp, 2> viable;
  for (auto candidate : *candidates)
    if (candidate.getFunctionType() == copyFunc.getFunctionType() &&
        linkUnit(candidate) == copyUnit)
      viable.push_back(candidate);

  // No move function of the right shape at all. Not an ambiguity -- the caller
  // reports this as MoCopyNoMoveFunc.
  if (viable.empty())
    return {};
  if (viable.size() == 1)
    return viable.front();

  llvm::SmallVector<cir::FuncOp, 2> tied;
  if (copyVariant != cir::StructorVariant::Unknown) {
    for (auto candidate : viable)
      if (variantOf(candidate) == copyVariant)
        tied.push_back(candidate);
    if (tied.size() == 1)
      return tied.front();
  }
  if (tied.empty())
    tied = viable;

  // Candidates that are the same code are interchangeable. A merged module
  // canonicalizes anonymous records by body, so the closures of two lambdas
  // that capture the same types share one record, and each brings its own
  // implicitly-defined move -- memberwise, hence identical. Any of them is the
  // right callee, and picking one is not a guess. A declaration has no body
  // to compare and keeps the set ambiguous.
  auto sameCode = [&](cir::FuncOp a, cir::FuncOp b) {
    return !a.isDeclaration() && !b.isDeclaration() &&
           mlir::OperationEquivalence::isRegionEquivalentTo(
               &a.getBody(), &b.getBody(),
               mlir::OperationEquivalence::IgnoreLocations);
  };
  if (llvm::all_of(llvm::drop_begin(tied), [&](cir::FuncOp candidate) {
        return sameCode(tied.front(), candidate);
      }))
    return tied.front();

  // Indistinguishable even by variant. Guessing risks calling the wrong one,
  // so bail and let the caller report it.
  if (ambiguous)
    *ambiguous = true;
  return {};
}

// Is the copied-from object declared const? A move special member mutates its
// source, so rewriting the copy would write through a const object: undefined
// behaviour, and a fault outright when the object lives in read-only storage.
//
// `cir.alloca ... ["a", init, const]` is the marker. Both the syntactic root
// of the source pointer and every object the points-to analysis attributes to
// it are checked, so `const T *p; b = *p;` is covered as well as `b = a;`.
// A const *global* source needs no check here: PointsToAnalysis models every
// global as unknown, so it is already rejected as MoCopiedMayBeUnknown.
bool MoveOptPass::sourceIsConst(cir::CallOp call, PointsToAnalysis &pta) {
  auto srcPtr = call->getOpOperand(1).get();

  if (auto root = findAllocaRoot(srcPtr))
    if (root.getConstant())
      return true;

  for (auto obj : pta.valPointsTo[srcPtr]) {
    if (!obj)
      continue;
    if (auto alloca = obj.getDefiningOp<cir::AllocaOp>())
      if (alloca.getConstant())
        return true;
  }
  return false;
}

bool MoveOptPass::isApplicable(cir::CallOp call, PointsToAnalysis &pta,
                               LiveObjectAnalysis &liveObjects) {
  // A copy ctor/assignment call is the copy-to-move "candidate". Anything that
  // is not a copy is not a candidate at all (no counter). For every candidate,
  // exactly one counter is bumped below (applied XOR one reject reason), so
  // #copy-candidates == NumMORejectedExtraCallArgs + NumMORejectedNoMoveFunc +
  // NumMORejectedMoveFuncAmbiguous + NumMORejectedNoexceptDivergence +
  // NumMORejectedConstSource + NumMORejectedUnknownPointee +
  // NumMORejectedSelfAssign + NumMORejectedEscaped +
  // NumMORejectedNotLastUse + NumMORejectedPtaNoEvidence +
  // NumMORejectedNotEquivalent + NumMOCopyToMove.
  if (!isCopy(call))
    return false;
  // isLastUse() identifies the copied-from object positionally, as operand 1.
  // That holds for (this, source) — every copy assignment and every
  // complete-object copy constructor — but a base-object (C2) constructor of a
  // class with virtual bases takes (this, VTT, source), so operand 1 is the
  // VTT and the liveness question would be asked about the wrong value. Reject
  // rather than guess; the counter says how much this costs.
  if (call->getNumOperands() != 2) {
    ++NumMORejectedExtraCallArgs;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopyExtraCallArgs,
        "copy call has parameters beyond (this, source), so the copied-from "
        "object cannot be identified positionally");
    return false;
  }
  // No usable move ctor/assignment in the module: cannot rewrite. (Kept as a
  // distinct reject bucket; control flow is identical to the previous
  // short-circuit — isLastUse is still only reached when a move function
  // exists.)
  bool moveFuncAmbiguous = false;
  auto moveFunc = getMoveFuncFor(call, &moveFuncAmbiguous);
  if (!moveFunc) {
    if (moveFuncAmbiguous) {
      ++NumMORejectedMoveFuncAmbiguous;
      cir::emitOptimizationRemarkMissed(
          call, "cir-move-opt", cir::OptRejectReason::MoCopyMoveFuncAmbiguous,
          "several move functions of the record match the copy's signature; "
          "CIR does not record the structor variant, so the callee cannot be "
          "resolved unambiguously");
      return false;
    }
    ++NumMORejectedNoMoveFunc;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopyNoMoveFunc,
        "no move constructor/assignment available for the copied type");
    return false;
  }
  // Exception-specification divergence: swapping a noexcept copy for a
  // throwing move can turn a path that provably could not throw into a call to
  // std::terminate.
  auto copyFunc = call.getDirectCallee(*symTable);
  if (copyFunc && isNothrowFunc(copyFunc) && !isNothrowFunc(moveFunc)) {
    ++NumMORejectedNoexceptDivergence;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopyNoexceptDivergence,
        "the copy is noexcept and the move is not, so the rewrite would "
        "introduce a throwing call");
    return false;
  }
  // Const source: the move would write through a const object.
  if (sourceIsConst(call, pta)) {
    ++NumMORejectedConstSource;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopyConstSource,
        "the copied-from object is const, and a move would mutate it");
    return false;
  }
  if (!isLastUse(call, pta, liveObjects))
    return false;
  // The move must do what the copy does; see provenEquivalent(). Checked
  // last, so every other reject keeps its own reason and count, and this
  // one counts only copies that would otherwise have become moves.
  if (ClMoveOptRequireEquivalence &&
      (!copyFunc || !provenEquivalent(copyFunc, moveFunc))) {
    ++NumMORejectedNotEquivalent;
    cir::emitOptimizationRemarkMissed(
        call, "cir-move-opt", cir::OptRejectReason::MoCopyMoveNotEquivalent,
        "the copy and the move special member are not proven to behave the "
        "same");
    return false;
  }
  return true;
}

void MoveOptPass::transform(cir::CallOp call) {
  // Get the move function for this call.
  auto moveFunc = getMoveFuncFor(call);
  assert(moveFunc && "Missing move function");

  // Replace the copy with a move. This is the only IR-mutating step of the
  // copy->move path; evaluate-only (-fclangir-opt-evaluate-only) skips it so
  // the IR is left byte-identical while the applied counter/remark below still
  // report what would have fired.
  if (!evaluateOnly) {
    // The cir.obj.init whose constructor call this is now describes a move.
    // Asked before the callee changes, since the operation names the copy.
    auto init = mlir::dyn_cast_or_null<cir::ObjInitOp>(call->getParentOp());
    if (init && !cir::isObjInitCall(init, call))
      init = nullptr;
    call.setCallee(moveFunc.getName());
    if (init) {
      init.setKind(cir::ObjInitKind::Move);
      init.setCtorAttr(mlir::FlatSymbolRefAttr::get(moveFunc.getSymNameAttr()));
    }
  }

  ++NumMOCopyToMove;
  cir::emitOptimizationRemark(call, "cir-move-opt",
                              "transformed copy into move");
}

void MoveOptPass::runOnOperation() {
  // NOTE: this pass does NOT read `astCtx`. Every decision it makes comes from
  // the CIR module itself: the `special_member<#cir.cxx_ctor/...>` attributes
  // on cir.func, the module symbol table, and MLIR dominance. The member is
  // kept only because the createMoveOptPass() overloads used by CIRPasses.cpp
  // still pass it. Asserting on it here made `cir-opt --cir-move-opt` abort on
  // every input (the table-gen'd constructor cannot supply an ASTContext),
  // which is why this pass had no IR-level tests at all.
  mlir::Operation *op = getOperation();

  if (!enableCopyToMove)
    return;

  // Record the current module as we go.
  if (mlir::isa<mlir::ModuleOp>(op))
    theModule = mlir::cast<mlir::ModuleOp>(op);

  // Build a symbol table once for O(1) lookups.
  mlir::SymbolTable symTableStorage(theModule);
  symTable = &symTableStorage;

  buildMoveFuncTables();

  // Collect all copies that can become moves, then rewrite them. The walk is
  // separate from the rewrite so that isApplicable() only ever sees the
  // original IR.
  llvm::SmallVector<cir::CallOp> copies;

  // Under the points-to PerFunction strategy, analyze one function at a time
  // and drop its analyses before the next. Every query this pass makes is
  // about one call and the objects of the function holding it, so nothing
  // needs another function's state, and the live-object maps -- reserved for
  // every op they cover -- are then sized by one function instead of by the
  // module. On a whole-library module that is the difference between memory
  // bounded by the largest function and memory growing with the library.
  //
  // Independent functions also analyze in parallel: the collection only reads
  // the module and the move-function tables, and the rewrite waits for all of
  // it. Remarks keep the module's function order, as they do when MLIR runs a
  // function pass in parallel.
  //
  // Calls outside any function (none at the Prepare stage, where global
  // initializers are already outlined) are left alone.
  if (mlir::isa<mlir::ModuleOp>(op) &&
      PointsToAnalysis::solvesPerFunction(op)) {
    llvm::SmallVector<cir::FuncOp> funcs;
    for (auto func : theModule.getOps<cir::FuncOp>())
      if (!func.isDeclaration())
        funcs.push_back(func);
    std::vector<llvm::SmallVector<cir::CallOp, 0>> perFunc(funcs.size());
    mlir::ParallelDiagnosticHandler diagHandler(&getContext());
    mlir::parallelFor(&getContext(), 0, funcs.size(), [&](size_t i) {
      diagHandler.setOrderIDForThread(i);
      PointsToAnalysis pta(funcs[i], *symTable);
      LiveObjectAnalysis liveObjects(funcs[i], pta, ClMoveOptOwnDtorEndsLife);
      // A bail-out is reported on the function, and only for a function with
      // a copy in it: elsewhere nothing this pass reports depends on it.
      reportSpecialMemberCaptures(pta, "cir-move-opt");
      bool reported = false;
      funcs[i]->walk([&](cir::CallOp call) {
        if (!reported && pta.didBailOut() && isCopy(call)) {
          reportPointsToBailOut(pta, funcs[i], "cir-move-opt");
          reported = true;
        }
        if (isApplicable(call, pta, liveObjects))
          perFunc[i].push_back(call);
      });
      diagHandler.eraseOrderIDForThread();
    });
    for (auto &calls : perFunc)
      copies.append(calls.begin(), calls.end());
  } else {
    // Bind by reference: getAnalysis() hands back a reference into the
    // analysis manager's storage, and copying it duplicates two DenseMaps
    // sized by the whole module.
    auto &pta = getAnalysis<PointsToAnalysis>();
    std::optional<LiveObjectAnalysis> ownLiveObjects;
    if (ClMoveOptOwnDtorEndsLife)
      ownLiveObjects.emplace(op, pta, /*ownDtorEndsLife=*/true);
    auto &liveObjects =
        ownLiveObjects ? *ownLiveObjects : getAnalysis<LiveObjectAnalysis>();
    reportPointsToBailOut(pta, op, "cir-move-opt");
    reportSpecialMemberCaptures(pta, "cir-move-opt");
    op->walk([&](cir::CallOp call) {
      if (isApplicable(call, pta, liveObjects))
        copies.push_back(call);
    });
  }

  // Transform each copy-to-move, if applicable.
  for (auto copy : copies)
    transform(copy);
}

void MoveOptPass::setASTContext(clang::ASTContext *astCtx) {
  this->astCtx = astCtx;
}

std::unique_ptr<Pass> mlir::createMoveOptPass() {
  return std::make_unique<MoveOptPass>();
}

std::unique_ptr<Pass> mlir::createMoveOptPass(clang::ASTContext *astCtx) {
  auto pass = std::make_unique<MoveOptPass>();
  pass->setASTContext(astCtx);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createMoveOptPass(clang::ASTContext *astCtx,
                                              bool evaluateOnly) {
  auto pass = std::make_unique<MoveOptPass>();
  pass->setASTContext(astCtx);
  pass->setEvaluateOnly(evaluateOnly);
  return std::move(pass);
}

// -fclangir-opt-evaluate-only aggregate contributor.
void cir::collectMoveOptAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-move-opt";
  agg.applied = NumMOCopyToMove.getValue();
  cir::addOptReject(agg, NumMORejectedExtraCallArgs,
                    cir::OptRejectReason::MoCopyExtraCallArgs);
  cir::addOptReject(agg, NumMORejectedNoMoveFunc,
                    cir::OptRejectReason::MoCopyNoMoveFunc);
  cir::addOptReject(agg, NumMORejectedMoveFuncAmbiguous,
                    cir::OptRejectReason::MoCopyMoveFuncAmbiguous);
  cir::addOptReject(agg, NumMORejectedNoexceptDivergence,
                    cir::OptRejectReason::MoCopyNoexceptDivergence);
  cir::addOptReject(agg, NumMORejectedConstSource,
                    cir::OptRejectReason::MoCopyConstSource);
  cir::addOptReject(agg, NumMORejectedSelfAssign,
                    cir::OptRejectReason::MoCopySelfAssign);
  cir::addOptReject(agg, NumMORejectedUnknownPointee,
                    cir::OptRejectReason::MoCopiedMayBeUnknown);
  cir::addOptReject(agg, NumMORejectedEscaped,
                    cir::OptRejectReason::MoCopiedMayEscape);
  cir::addOptReject(agg, NumMORejectedNotLastUse,
                    cir::OptRejectReason::MoCopiedAliveAfterUse);
  cir::addOptReject(agg, NumMORejectedPtaNoEvidence,
                    cir::OptRejectReason::MoCopiedPtaNoEvidence);
  cir::addOptReject(agg, NumMORejectedNotEquivalent,
                    cir::OptRejectReason::MoCopyMoveNotEquivalent);
  out.push_back(std::move(agg));
}
