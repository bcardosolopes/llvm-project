//===- FunctionDevirt.cpp - devirtualize std::function/function_ref calls
//--===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "FunctionDevirt.h"
#include "mlir/IR/Dominance.h"
#include "clang/AST/RecordLayout.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"

#define DEBUG_TYPE "cir-function-devirt"
// NOTE: counters are ALWAYS_ENABLED_STATISTIC (not plain
// STATISTIC) so they keep counting on the shipping/release (NDEBUG) toolchain
// where plain STATISTIC is a no-op. The opportunity-analysis pipeline
// serializes these aggregates, so they must survive on release.
ALWAYS_ENABLED_STATISTIC(
    NumDevirtIntra,
    "function-devirt: intra-procedural type-erased call sites devirtualized");
ALWAYS_ENABLED_STATISTIC(
    NumIPADevirt,
    "function-devirt: interprocedural type-erased call sites devirtualized");
ALWAYS_ENABLED_STATISTIC(
    NumClonesRejectedByCap,
    "Number of IPA clones rejected due to per-function or per-module "
    "clone-budget caps");
// NonThisOperand (alloca) split into sub-reasons:
// which operand position / why the use is unhandled. Σ == the old
// NumFDRejectedNonThisOperand.
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedAllocaArgNonZeroOperand,
    "function-devirt: rejected — std::function alloca passed as a non-this "
    "(argument, operand > 0) call operand");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedAllocaUnknownThisCall,
    "function-devirt: rejected — std::function alloca is the this-operand of "
    "an unrecognized (non-member) call");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedLoadConsumed,
    "function-devirt: rejected — load of std::function alloca consumed "
    "in a non-devirtualizable way");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedCastUse,
    "function-devirt: rejected — cast of std::function alloca has "
    "unsupported uses");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedUnhandledUse,
    "function-devirt: rejected — unhandled use of std::function alloca");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedNotExactlyOneCtor,
    "function-devirt: rejected — std::function alloca lacks exactly one "
    "converting ctor (or has assignment/swap)");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedNotInSBO,
    "function-devirt: rejected — callable does not fit in the "
    "std::function SBO");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedCalleeNotResolved,
    "function-devirt: rejected — could not resolve invoker callee");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedIPAArgTypeMismatch,
    "function-devirt (IPA): rejected — the invoke's operands do not match the "
    "specialized callee's signature, so redirecting would emit a "
    "type-mismatched call");
// ParamNonThis split into sub-reasons. Σ == the old
// NumFDRejectedParamNonThis.
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedParamArgNonZeroOperand,
    "function-devirt (IPA pre-check): rejected — callee parameter passed as a "
    "non-this (argument, operand > 0) call operand");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedParamUnknownThisCall,
    "function-devirt (IPA pre-check): rejected — callee parameter is the "
    "this-operand of an unrecognized call");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedParamStored,
    "function-devirt (IPA pre-check): rejected — callee parameter "
    "stored to non-alloca/unsupported store");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedParamReturned,
    "function-devirt (IPA pre-check): rejected — callee parameter "
    "returned");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedParamUnhandled,
    "function-devirt (IPA pre-check): rejected — unhandled use of "
    "callee parameter");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedCalleeShape,
    "function-devirt: rejected — callee shape unsuitable (declaration, "
    "empty body, or parameter-index out of range)");
ALWAYS_ENABLED_STATISTIC(
    NumFDRejectedParamNotDevirtualizable,
    "function-devirt (IPA): rejected — callee parameter is not "
    "devirtualizable at the call site");

//===----------------------------------------------------------------------===//
// Detector counters for the callable families beyond std::function.
//
// UNIT — the folly / move_only_function / unifex counters are per INVOCATION
// SITE (per `operator()` or `get()` call, the same unit as NumDevirtIntra), so
// for each family
//   Σ(funnel buckets) + that family's firings == its recognized invocation
//   sites
// A site that clears every bucket is transformed and counted in NumDevirtIntra
// instead (folly::Function, folly::FunctionRef and std::move_only_function are
// taught layouts now); unifex has no transform, so its `…VtableEntryStatic`
// bucket is still a pure would-fire ceiling. The trailing llvm::function_ref /
// absl::AnyInvocable
// counters are per ALLOCA instead, matching the unit of the existing
// std::function reject counters whose loops they sit in.
//
// Each bump is paired 1:1 with a missed remark by
// FunctionDevirtPass::emitMissedRemark, so the aggregate and per-site layers
// cannot drift.
//===----------------------------------------------------------------------===//
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionNoSingleCtor,
    "function-devirt: rejected — folly::Function invocation whose object "
    "lacks exactly one converting ctor");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionEscaped,
    "function-devirt: rejected — folly::Function invocation whose object "
    "escapes the analysis");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionCalleeUnresolved,
    "function-devirt: rejected — folly::Function invocation whose payload "
    "operator() could not be resolved");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionPayloadNotSBO,
    "function-devirt: rejected — folly::Function invocation whose payload is "
    "not provably inline-buffer resident");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionPayloadSBOResident,
    "function-devirt: rejected — folly::Function invocation whose payload "
    "cleared the safety gate but could not be placed at the call site");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionRefNoSingleCtor,
    "function-devirt: rejected — folly::FunctionRef invocation whose object "
    "lacks exactly one converting ctor");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionRefEscaped,
    "function-devirt: rejected — folly::FunctionRef invocation whose object "
    "escapes the analysis");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionRefCalleeUnresolved,
    "function-devirt: rejected — folly::FunctionRef invocation whose referent "
    "operator() could not be resolved");
ALWAYS_ENABLED_STATISTIC(
    NumFDFollyFunctionRefTransformable,
    "function-devirt: rejected — folly::FunctionRef invocation whose referent "
    "resolved but could not be placed at the call site");
ALWAYS_ENABLED_STATISTIC(
    NumFDMoveOnlyFunctionNoSingleCtor,
    "function-devirt: rejected — std::move_only_function invocation whose "
    "object lacks exactly one converting ctor");
ALWAYS_ENABLED_STATISTIC(
    NumFDMoveOnlyFunctionEscaped,
    "function-devirt: rejected — std::move_only_function invocation whose "
    "object escapes the analysis");
ALWAYS_ENABLED_STATISTIC(
    NumFDMoveOnlyFunctionCalleeUnresolved,
    "function-devirt: rejected — std::move_only_function invocation whose "
    "payload operator() could not be resolved");
ALWAYS_ENABLED_STATISTIC(
    NumFDMoveOnlyFunctionPayloadNotSBO,
    "function-devirt: rejected — std::move_only_function invocation whose "
    "payload is not provably inline-buffer resident");
ALWAYS_ENABLED_STATISTIC(
    NumFDMoveOnlyFunctionPayloadSBOResident,
    "function-devirt: rejected — std::move_only_function invocation whose "
    "payload cleared the safety gate but could not be placed at the call site");
ALWAYS_ENABLED_STATISTIC(
    NumFDUnifexVtableEntryStatic,
    "function-devirt: CEILING — unifex vtable_entry::get() dispatch whose "
    "vtable is statically known");
ALWAYS_ENABLED_STATISTIC(
    NumFDUnifexVtableEntryParam,
    "function-devirt: rejected — unifex vtable_entry::get() dispatch whose "
    "vtable arrives as a parameter (behind an accessor wrapper: needs a "
    "caller-side walk, not a payload layout)");
ALWAYS_ENABLED_STATISTIC(
    NumFDUnifexVtableEntryDynamic,
    "function-devirt: rejected — unifex vtable_entry::get() dispatch whose "
    "vtable origin is unknown in the function");
// Analysis-only (NOT a reject, NOT part of the aggregate): vtable_entry
// ::create() is a constexpr *construction* site — one per erased type, not a
// dispatch site — so the census's create() count is not a devirt ceiling.
// Counted here so the two can be compared directly on the same TU.
ALWAYS_ENABLED_STATISTIC(
    NumFDUnifexVtableEntryCreate,
    "function-devirt (analysis): unifex vtable_entry::create() construction "
    "sites seen (not devirt candidates)");
// Previously-silent reject paths on the families the pass already transforms.
ALWAYS_ENABLED_STATISTIC(
    NumFDLlvmFunctionRefNoSingleCtor,
    "function-devirt: rejected — llvm::function_ref alloca lacks exactly one "
    "converting ctor");
ALWAYS_ENABLED_STATISTIC(
    NumFDLlvmFunctionRefEscaped,
    "function-devirt: rejected — llvm::function_ref alloca escapes");
ALWAYS_ENABLED_STATISTIC(
    NumFDLlvmFunctionRefCalleeUnresolved,
    "function-devirt: rejected — llvm::function_ref referent operator() could "
    "not be resolved");
ALWAYS_ENABLED_STATISTIC(
    NumFDAnyInvocableNoSingleCtor,
    "function-devirt: rejected — absl::AnyInvocable alloca lacks exactly one "
    "converting ctor");
ALWAYS_ENABLED_STATISTIC(
    NumFDAnyInvocableEscaped,
    "function-devirt: rejected — absl::AnyInvocable alloca escapes");
ALWAYS_ENABLED_STATISTIC(
    NumFDAnyInvocableCalleeUnresolved,
    "function-devirt: rejected — absl::AnyInvocable payload operator() could "
    "not be resolved");
ALWAYS_ENABLED_STATISTIC(
    NumFDAnyInvocableNotInSBO,
    "function-devirt: rejected — absl::AnyInvocable payload does not fit the "
    "SBO");

//===----------------------------------------------------------------------===//
// std::function detection helpers
//===----------------------------------------------------------------------===//

// Check if an alloca is a std::function type.
bool FunctionDevirtPass::isStdFunctionAlloca(cir::AllocaOp alloca) {
  return cir::isStdFunctionType(alloca.getAllocaType());
}

// Helper to check if a FuncOp is a member of std::function.
static bool isStdFunctionMember(cir::FuncOp callee) {
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return false;
  auto parentRecord = methodDecl.getParent();
  return parentRecord.isInStdNamespace() &&
         parentRecord.getName().compare("function") == 0;
}

// Helper to check if a FuncOp is a member of std::_Function_base (base class).
static bool isStdFunctionBaseMember(cir::FuncOp callee) {
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return false;
  auto parentRecord = methodDecl.getParent();
  return parentRecord.isInStdNamespace() &&
         parentRecord.getName().compare("_Function_base") == 0;
}

bool FunctionDevirtPass::isStdFunctionMemberCall(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isStdFunctionMember(callee);
}

bool FunctionDevirtPass::isStdFunctionMemberCall(cir::TryCallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isStdFunctionMember(callee);
}

static bool isStdFunctionBaseMemberCall(cir::CallOp call,
                                        mlir::SymbolTable *symTable) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isStdFunctionBaseMember(callee);
}

static bool isStdFunctionBaseMemberCall(cir::TryCallOp call,
                                        mlir::SymbolTable *symTable) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isStdFunctionBaseMember(callee);
}

bool FunctionDevirtPass::isStdFunctionConvertingCtor(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  if (!callee)
    return false;

  // Check for CXX constructor via cxx_special_member attribute.
  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (!cxxSpecial)
    return false;
  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial);
  if (!ctorAttr)
    return false;

  // Only the converting (custom) constructor stores a known callable.
  if (ctorAttr.getCtorKind() != cir::CtorKind::Custom)
    return false;

  // Check that the parent class is std::function.
  if (!isStdFunctionMember(callee))
    return false;

  // Verify: exactly 2 args (this + callable), not nullptr_t.
  if (call.getNumOperands() != 2)
    return false;

  return true;
}

// Check if a FuncOp is std::function::operator().
static bool isStdFunctionOperatorCallFunc(cir::FuncOp callee) {
  if (!isStdFunctionMember(callee))
    return false;

  auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      callee.getAstAttr());
  if (!funcDecl)
    return false;

  if (!funcDecl.isOverloadedOperator())
    return false;

  return funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Call;
}

bool FunctionDevirtPass::isStdFunctionInvocation(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isStdFunctionOperatorCallFunc(callee);
}

bool FunctionDevirtPass::isStdFunctionInvocation(cir::TryCallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isStdFunctionOperatorCallFunc(callee);
}

//===----------------------------------------------------------------------===//
// llvm::function_ref detection helpers
//===----------------------------------------------------------------------===//

// Check if a FuncOp is a member of llvm::function_ref.
static bool isFunctionRefMember(cir::FuncOp callee) {
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return false;
  auto parentRecord = methodDecl.getParent();
  if (parentRecord.getName().compare("function_ref") != 0)
    return false;

  // Verify the parent is in the llvm namespace.
  auto *rawDecl = parentRecord.getRawDecl();
  if (!rawDecl)
    return false;
  auto *ctx = rawDecl->getDeclContext();
  auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(ctx);
  return ns && ns->getIdentifier() && ns->getName() == "llvm";
}

bool FunctionDevirtPass::isFunctionRefAlloca(cir::AllocaOp alloca) {
  return cir::isLLVMFunctionRefType(alloca.getAllocaType());
}

bool FunctionDevirtPass::isFunctionRefMemberCall(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isFunctionRefMember(callee);
}

bool FunctionDevirtPass::isFunctionRefMemberCall(cir::TryCallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isFunctionRefMember(callee);
}

bool FunctionDevirtPass::isFunctionRefConvertingCtor(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  if (!callee)
    return false;

  // Check for CXX constructor via cxx_special_member attribute.
  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (!cxxSpecial)
    return false;
  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial);
  if (!ctorAttr)
    return false;

  // Only the converting (custom) constructor stores a known callable.
  if (ctorAttr.getCtorKind() != cir::CtorKind::Custom)
    return false;

  // Check that the parent class is llvm::function_ref.
  if (!isFunctionRefMember(callee))
    return false;

  // function_ref converting ctor has at least 2 args (this + callable).
  // The real llvm::function_ref also has 2 enable_if* (nullptr) args = 4 total,
  // but user-defined variants may differ. Require at minimum this + callable.
  if (call.getNumOperands() < 2)
    return false;

  return true;
}

// Check if a FuncOp is llvm::function_ref::operator().
static bool isFunctionRefOperatorCallFunc(cir::FuncOp callee) {
  if (!isFunctionRefMember(callee))
    return false;

  auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      callee.getAstAttr());
  if (!funcDecl)
    return false;

  if (!funcDecl.isOverloadedOperator())
    return false;

  return funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Call;
}

bool FunctionDevirtPass::isFunctionRefInvocation(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isFunctionRefOperatorCallFunc(callee);
}

bool FunctionDevirtPass::isFunctionRefInvocation(cir::TryCallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isFunctionRefOperatorCallFunc(callee);
}

//===----------------------------------------------------------------------===//
// absl::AnyInvocable detection helpers
//===----------------------------------------------------------------------===//

// Check if a FuncOp is a member of absl::AnyInvocable.
static bool isAnyInvocableMember(cir::FuncOp callee) {
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return false;
  auto parentRecord = methodDecl.getParent();
  if (parentRecord.getName().compare("AnyInvocable") != 0)
    return false;

  // Verify the parent is in the absl namespace.
  auto *rawDecl = parentRecord.getRawDecl();
  if (!rawDecl)
    return false;
  auto *ctx = rawDecl->getDeclContext();
  auto *ns = llvm::dyn_cast_if_present<clang::NamespaceDecl>(ctx);
  return ns && ns->getIdentifier() && ns->getName() == "absl";
}

bool FunctionDevirtPass::isAnyInvocableAlloca(cir::AllocaOp alloca) {
  return cir::isAbslAnyInvocableType(alloca.getAllocaType());
}

bool FunctionDevirtPass::isAnyInvocableMemberCall(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isAnyInvocableMember(callee);
}

bool FunctionDevirtPass::isAnyInvocableMemberCall(cir::TryCallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isAnyInvocableMember(callee);
}

bool FunctionDevirtPass::isAnyInvocableConvertingCtor(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  if (!callee)
    return false;

  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (!cxxSpecial)
    return false;
  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial);
  if (!ctorAttr)
    return false;

  if (ctorAttr.getCtorKind() != cir::CtorKind::Custom)
    return false;

  if (!isAnyInvocableMember(callee))
    return false;

  // Converting ctor: at least this + callable.
  if (call.getNumOperands() < 2)
    return false;

  return true;
}

// Check if a FuncOp is absl::AnyInvocable::operator().
static bool isAnyInvocableOperatorCallFunc(cir::FuncOp callee) {
  if (!isAnyInvocableMember(callee))
    return false;

  auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      callee.getAstAttr());
  if (!funcDecl)
    return false;

  if (!funcDecl.isOverloadedOperator())
    return false;

  return funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Call;
}

bool FunctionDevirtPass::isAnyInvocableInvocation(cir::CallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isAnyInvocableOperatorCallFunc(callee);
}

bool FunctionDevirtPass::isAnyInvocableInvocation(cir::TryCallOp call) {
  auto callee = call.getDirectCallee(*symTable);
  return callee && isAnyInvocableOperatorCallFunc(callee);
}

//===----------------------------------------------------------------------===//
// absl::AnyInvocable safety checks
//===----------------------------------------------------------------------===//

bool FunctionDevirtPass::hasExactlyOneConvertingCtorAnyInvocable(
    cir::AllocaOp fnAlloca, cir::CallOp &outCtorCall) {
  unsigned count = 0;
  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();
    auto call = mlir::dyn_cast<cir::CallOp>(user);
    if (!call)
      continue;
    if (use.getOperandNumber() != 0)
      continue;
    if (isAnyInvocableConvertingCtor(call)) {
      outCtorCall = call;
      count++;
    }

    // Check for assignment operators which would change the stored callable.
    auto callee = call.getDirectCallee(*symTable);
    if (!callee)
      continue;

    auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
        callee.getAstAttr());
    if (funcDecl && isAnyInvocableMember(callee)) {
      // swap() changes the stored callable.
      if (funcDecl.getDeclName().isIdentifier() &&
          (funcDecl.getName() == "swap" || funcDecl.getName() == "assign"))
        return false;

      // operator= would change the stored callable.
      if (funcDecl.isOverloadedOperator() &&
          funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Equal)
        return false;
    }

    // Also catch compiler-generated copy/move assignment operators.
    auto cxxSpecial = callee.getCxxSpecialMemberAttr();
    if (cxxSpecial && mlir::isa<cir::CXXAssignAttr>(cxxSpecial))
      return false;
  }
  return count == 1;
}

bool FunctionDevirtPass::hasEscapedAnyInvocable(cir::AllocaOp fnAlloca) {
  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();

    // Known safe: AnyInvocable member calls (ctor/dtor/operator()) where
    // the alloca is the 'this' (first) argument.
    if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
      if (use.getOperandNumber() == 0 && isAnyInvocableMemberCall(call))
        continue;
      return true;
    }

    if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
      if (use.getOperandNumber() == 0 && isAnyInvocableMemberCall(tryCall))
        continue;
      return true;
    }

    // Known safe: lifetime markers.
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;

    // Known safe: casts. Check the cast result's uses recursively.
    if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
      bool castSafe = true;
      for (auto &castUse : cast.getResult().getUses()) {
        auto *castUser = castUse.getOwner();
        if (auto call = mlir::dyn_cast<cir::CallOp>(castUser)) {
          if (castUse.getOperandNumber() == 0 && isAnyInvocableMemberCall(call))
            continue;
          castSafe = false;
          break;
        }
        if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(castUser)) {
          if (castUse.getOperandNumber() == 0 &&
              isAnyInvocableMemberCall(tryCall))
            continue;
          castSafe = false;
          break;
        }
        castSafe = false;
        break;
      }
      if (castSafe)
        continue;
      return true;
    }

    // Everything else is an escape.
    return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Common helpers
//===----------------------------------------------------------------------===//

// Trace a value back through casts to find the defining AllocaOp.
static cir::AllocaOp traceToAlloca(mlir::Value val) {
  while (val) {
    if (auto alloca = val.getDefiningOp<cir::AllocaOp>())
      return alloca;
    if (auto cast = val.getDefiningOp<cir::CastOp>()) {
      val = cast.getSrc();
      continue;
    }
    break;
  }
  return {};
}

// Like traceToAlloca, but also traces through LoadOp (for by-value
// passing patterns where the std::function is loaded from an alloca
// before being passed as a function argument).
static cir::AllocaOp traceToAllocaThroughLoad(mlir::Value val) {
  while (val) {
    if (auto alloca = val.getDefiningOp<cir::AllocaOp>())
      return alloca;
    if (auto cast = val.getDefiningOp<cir::CastOp>()) {
      val = cast.getSrc();
      continue;
    }
    if (auto load = val.getDefiningOp<cir::LoadOp>()) {
      val = load.getAddr();
      continue;
    }
    break;
  }
  return {};
}

// Small helper: pull a clang::CXXRecordDecl out of a cir::RecordType (returns
// nullptr if any step in the chain is missing).
static const clang::CXXRecordDecl *
recordDeclFromCirRecordType(cir::RecordType recordTy) {
  auto recordDecl = recordTy.getAst();
  if (!recordDecl)
    return nullptr;
  auto *rawDecl = recordDecl.getRawDecl();
  if (!rawDecl)
    return nullptr;
  return clang::dyn_cast<clang::CXXRecordDecl>(rawDecl);
}

// Helper to extract the lambda's CXXRecordDecl from a constructor call's
// second argument (the callable). The argument may flow in via a number of
// patterns. We handle, in order:
//
//   1. Pointer to a local alloca (callable passed by reference) — trace
//      through casts to the alloca, then read its record type.
//   2. Callable passed by value — the operand's CIR type IS the record
//      (e.g. cir.const for a stateless lambda with sizeof == 1).
//   3. Pointer of CIR pointer-to-record type (Tier-2 conservativeness fix):
//      ANY pointer SSA value whose pointee is a record type identifies the
//      callable's static type even when the value originates from a
//      cir.get_member (member-getter pattern: `this->m_handler`),
//      cir.load of a pointer (lambda captured by reference and rematerialized),
//      or a more elaborate chain we don't bother to walk explicitly. The
//      CIR static pointee type is sufficient because std::function's
//      converting ctor takes the callable by value (operand 1 is the source
//      address), and the CIR codegen always stamps the precise lambda's
//      record type into the pointer.
//
// Step 3 is the conservativeness relaxation: pre-patch we returned nullptr
// for member-getter / capture-load patterns, blocking devirtualization on
// the very common "callback is a member of `this`" idiom.
static const clang::CXXRecordDecl *getCallableCXXRecord(cir::CallOp ctorCall) {
  auto callable = ctorCall.getOperand(1);

  // 1. Pointer/alloca path (callable passed by reference).
  if (auto alloca = traceToAlloca(callable)) {
    if (auto recordTy =
            mlir::dyn_cast<cir::RecordType>(alloca.getAllocaType())) {
      if (auto *cxx = recordDeclFromCirRecordType(recordTy))
        return cxx;
    }
  }

  // 2. By-value callable (operand IS the record).
  if (auto recordTy = mlir::dyn_cast<cir::RecordType>(callable.getType())) {
    if (auto *cxx = recordDeclFromCirRecordType(recordTy))
      return cxx;
  }

  // 3. Tier-2 broadening: ANY pointer-to-record CIR value identifies the
  //    callable's static record type. This covers cir.get_member (member
  //    callable), cir.load of a captured pointer, casts not bottoming out
  //    in an alloca, and anything else where CIR codegen has stamped the
  //    precise pointee type. We deliberately do NOT trace any further than
  //    looking at the static pointee — the CIR type system is the source of
  //    truth for the lambda's identity.
  if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(callable.getType())) {
    if (auto recordTy = mlir::dyn_cast<cir::RecordType>(ptrTy.getPointee())) {
      if (auto *cxx = recordDeclFromCirRecordType(recordTy))
        return cxx;
    }
  }

  return nullptr;
}

bool FunctionDevirtPass::isStatelessLambda(cir::CallOp ctorCall) {
  auto *cxxRecord = getCallableCXXRecord(ctorCall);
  if (!cxxRecord || !cxxRecord->isLambda())
    return false;
  return cxxRecord->capture_size() == 0;
}

// If the converting ctor's payload is a plain function pointer that resolves
// to a known cir::FuncOp at compile time, return that FuncOp. Otherwise return
// {}.
//
// Typical IR shapes we accept:
//   %fp = cir.get_global @free_fn : !cir.ptr<!cir.func<...>>
//   cir.call @function::function(%this, %fp)
// or with intervening casts/loads (e.g. function pointer first stored in a
// local alloca and reloaded before being passed). We DO NOT accept member
// function pointers (they have a different operand layout) or anything that
// is not directly a single-symbol function pointer (e.g. arithmetic, vtables,
// runtime-provided callbacks).
//
// Function pointers are trivially copyable / trivially destructible (matching
// libstdc++'s _Function_base::_M_check_for_local heuristic) so they ALWAYS
// land in the SBO buffer and avoid the heap-allocation pitfall that motivated
// the conservative SBO gate.
static cir::FuncOp tryGetFunctionPointerCallee(cir::CallOp ctorCall,
                                               mlir::SymbolTable *symTable) {
  if (ctorCall.getNumOperands() < 2)
    return {};
  mlir::Value callable = ctorCall.getOperand(1);

  // The operand must be of pointer-to-function type (a plain function
  // pointer). Member function pointers use !cir.method, not !cir.ptr<func>,
  // so this naturally excludes them.
  auto ptrTy = mlir::dyn_cast<cir::PointerType>(callable.getType());
  if (!ptrTy)
    return {};
  if (!mlir::isa<cir::FuncType>(ptrTy.getPointee()))
    return {};

  // Trace through transparent ops (casts and loads from a local alloca that
  // was stored from a get_global). Bound the walk; we only need a couple of
  // hops in the common shapes.
  for (unsigned hops = 0; hops < 4; ++hops) {
    if (auto getGlobal = callable.getDefiningOp<cir::GetGlobalOp>()) {
      // Resolve the symbol; must refer to a defined cir::FuncOp.
      auto sym = getGlobal.getNameAttr();
      auto fn = symTable->lookup<cir::FuncOp>(sym.getValue());
      if (!fn)
        return {};
      return fn;
    }
    if (auto cast = callable.getDefiningOp<cir::CastOp>()) {
      callable = cast.getSrc();
      continue;
    }
    if (auto load = callable.getDefiningOp<cir::LoadOp>()) {
      // Look for a single-store-to-this-alloca pattern: alloca <- get_global.
      auto addr = load.getAddr();
      auto alloca = addr.getDefiningOp<cir::AllocaOp>();
      if (!alloca)
        return {};
      cir::StoreOp uniqueStore;
      for (auto &use : alloca.getResult().getUses()) {
        if (auto st = mlir::dyn_cast<cir::StoreOp>(use.getOwner())) {
          if (st.getAddr() != alloca.getResult())
            continue;
          if (uniqueStore)
            return {}; // multiple stores -- bail
          uniqueStore = st;
        }
      }
      if (!uniqueStore)
        return {};
      callable = uniqueStore.getValue();
      continue;
    }
    break;
  }
  return {};
}

// Find the inline (small-buffer) storage of a type-erased callable by field
// name, walking this class's fields, then base classes, then class-typed
// member fields. The last step is needed for libc++ (both mainline and NDK
// r19), where std::function holds a __value_func member (named __f_) and the
// SBO buffer (__buf_) lives inside that member rather than in a base class.
static std::optional<unsigned>
findInlineBufferSize(const clang::CXXRecordDecl *decl,
                     llvm::ArrayRef<llvm::StringRef> fieldNames,
                     const clang::ASTContext &astCtx) {
  for (auto *field : decl->fields()) {
    if (llvm::is_contained(fieldNames, field->getName()))
      return astCtx.getTypeSizeInChars(field->getType()).getQuantity();
  }
  for (auto &base : decl->bases()) {
    if (auto *baseDecl = base.getType()->getAsCXXRecordDecl()) {
      if (auto result = findInlineBufferSize(baseDecl, fieldNames, astCtx))
        return result;
    }
  }
  for (auto *field : decl->fields()) {
    if (auto *fieldRecord = field->getType()->getAsCXXRecordDecl()) {
      if (auto result = findInlineBufferSize(fieldRecord, fieldNames, astCtx))
        return result;
    }
  }
  return std::nullopt;
}

// Alignment of the same inline buffer, found the same way. A payload that is
// more aligned than the buffer does NOT live there however well it fits:
// folly::Function's DispatchOf<Fun> requires alignof(Fun) <= alignof(Data)
// alongside the size fit, and heap-allocates otherwise.
static std::optional<unsigned>
findInlineBufferAlign(const clang::CXXRecordDecl *decl,
                      llvm::ArrayRef<llvm::StringRef> fieldNames,
                      const clang::ASTContext &astCtx) {
  for (auto *field : decl->fields()) {
    if (llvm::is_contained(fieldNames, field->getName()))
      return astCtx.getTypeAlignInChars(field->getType()).getQuantity();
  }
  for (auto &base : decl->bases()) {
    if (auto *baseDecl = base.getType()->getAsCXXRecordDecl()) {
      if (auto result = findInlineBufferAlign(baseDecl, fieldNames, astCtx))
        return result;
    }
  }
  for (auto *field : decl->fields()) {
    if (auto *fieldRecord = field->getType()->getAsCXXRecordDecl()) {
      if (auto result = findInlineBufferAlign(fieldRecord, fieldNames, astCtx))
        return result;
    }
  }
  return std::nullopt;
}

// Byte offset of the same inline buffer inside the owning object, found the
// same way. The transform needs it to hand the payload's operator() a `this`:
// the payload was placement-new'd at the start of that buffer, so the buffer's
// address IS the payload's address. Every step of the walk contributes its own
// offset -- a base class contributes its base offset, a class-typed member its
// field offset -- so the result is relative to `decl`, whatever the nesting.
static std::optional<unsigned>
findInlineBufferOffset(const clang::CXXRecordDecl *decl,
                       llvm::ArrayRef<llvm::StringRef> fieldNames,
                       const clang::ASTContext &astCtx) {
  // An incomplete or dependent record has no layout to ask about.
  if (!decl->isCompleteDefinition() || decl->isDependentType())
    return std::nullopt;
  const clang::ASTRecordLayout &layout = astCtx.getASTRecordLayout(decl);

  for (auto *field : decl->fields()) {
    if (llvm::is_contained(fieldNames, field->getName()))
      return layout.getFieldOffset(field->getFieldIndex()) /
             astCtx.getCharWidth();
  }
  for (auto &base : decl->bases()) {
    auto *baseDecl = base.getType()->getAsCXXRecordDecl();
    if (!baseDecl)
      continue;
    // A virtual base's offset is not a compile-time constant of the derived
    // class alone; none of the callables we teach has one, so bail rather than
    // guess.
    if (base.isVirtual())
      return std::nullopt;
    if (auto result = findInlineBufferOffset(baseDecl, fieldNames, astCtx))
      return *result + layout.getBaseClassOffset(baseDecl).getQuantity();
  }
  for (auto *field : decl->fields()) {
    if (auto *fieldRecord = field->getType()->getAsCXXRecordDecl()) {
      if (auto result = findInlineBufferOffset(fieldRecord, fieldNames, astCtx))
        return *result + layout.getFieldOffset(field->getFieldIndex()) /
                             astCtx.getCharWidth();
    }
  }
  return std::nullopt;
}

// Get the SBO buffer size from a std::function's record declaration.
// Recognized field names:
//   * libstdc++:    _M_functor in _Function_base (a base class)
//   * libc++:       __buf_ inside __value_func, which is the __f_ member of
//                   std::function (mainline and NDK r19 share this layout)
static std::optional<unsigned>
getSBOBufferSize(const clang::CXXRecordDecl *funcDecl,
                 const clang::ASTContext &astCtx) {
  static const llvm::StringRef names[] = {"_M_functor", "__buf_"};
  return findInlineBufferSize(funcDecl, names, astCtx);
}

// True when the std::function record holds libc++'s stable-ABI __value_func.
static bool hasValueFuncMember(const clang::CXXRecordDecl *decl) {
  for (auto *field : decl->fields())
    if (auto *rec = field->getType()->getAsCXXRecordDecl())
      if (rec->getName() == "__value_func")
        return true;
  return false;
}

FunctionDevirtPass::SBOResidency
FunctionDevirtPass::classifySBOResidency(cir::CallOp ctorCall) {
  // Fast path: plain function pointer payload. Function pointers are 8 bytes
  // on every supported target, are trivially copyable AND trivially
  // destructible, and so always land in the SBO buffer (libstdc++/libc++ both
  // size their SBO buffer to hold at least a function pointer). No record-
  // based fit walk needed.
  if (tryGetFunctionPointerCallee(ctorCall, symTable))
    return SBOResidency::Yes;

  auto *cxxRecord = getCallableCXXRecord(ctorCall);
  if (!cxxRecord)
    return SBOResidency::UnknownOrTooLarge;

  // Conservative SBO detection: libstdc++ only uses SBO for callables that are
  // trivially copyable AND trivially destructible (in addition to fitting in
  // size). Lambdas with captures like shared_ptr are NOT trivially copyable/
  // destructible, so libstdc++ heap-allocates them even if they fit in 16
  // bytes. We must NOT claim SBO residency unless we can prove both conditions
  // hold.
  if (!cxxRecord->hasTrivialCopyConstructor())
    return SBOResidency::NotTriviallyCopyable;
  if (!cxxRecord->hasTrivialDestructor())
    return SBOResidency::NotTriviallyDestructible;

  // Get the callable's size.
  unsigned callableSize =
      astCtx->getTypeSizeInChars(astCtx->getCanonicalTagType(cxxRecord))
          .getQuantity();

  // Get the std::function's SBO buffer size from the 'this' argument.
  auto fnPtr = ctorCall.getOperand(0);
  auto fnAlloca = traceToAlloca(fnPtr);
  if (!fnAlloca)
    return SBOResidency::UnknownOrTooLarge;
  auto fnRecordTy = mlir::dyn_cast<cir::RecordType>(fnAlloca.getAllocaType());
  if (!fnRecordTy)
    return SBOResidency::UnknownOrTooLarge;
  auto fnRecordDecl = fnRecordTy.getAst();
  if (!fnRecordDecl)
    return SBOResidency::UnknownOrTooLarge;
  auto *fnCxxRecord =
      clang::dyn_cast<clang::CXXRecordDecl>(fnRecordDecl.getRawDecl());
  if (!fnCxxRecord)
    return SBOResidency::UnknownOrTooLarge;

  auto sboSize = getSBOBufferSize(fnCxxRecord, *astCtx);
  if (!sboSize)
    return SBOResidency::UnknownOrTooLarge;

  // libc++'s stable-ABI __value_func placement-news a __func wrapper, which
  // has a vtable pointer, into __buf_: the payload does not start at the
  // buffer, so the transform's `this` would be wrong. Only __policy_func
  // (ABI v2, _LIBCPP_ABI_OPTIMIZED_FUNCTION) stores the payload itself.
  if (hasValueFuncMember(fnCxxRecord))
    return SBOResidency::UnknownOrTooLarge;

  // Both libraries keep a payload inline only when its alignment fits the
  // buffer's: libc++ __use_small_storage, libstdc++ __stored_locally.
  static const llvm::StringRef bufNames[] = {"_M_functor", "__buf_"};
  auto sboAlign = findInlineBufferAlign(fnCxxRecord, bufNames, *astCtx);
  unsigned callableAlign =
      astCtx->getTypeAlignInChars(astCtx->getCanonicalTagType(cxxRecord))
          .getQuantity();
  if (!sboAlign || callableAlign > *sboAlign)
    return SBOResidency::UnknownOrTooLarge;

  return callableSize <= *sboSize ? SBOResidency::Yes
                                  : SBOResidency::UnknownOrTooLarge;
}

// The reject reason and human-readable detail for a non-Yes SBO verdict. The
// UnknownOrTooLarge wording is load-bearing: existing lit tests match it.
static std::pair<cir::OptRejectReason, llvm::StringRef>
sboRejectFor(FunctionDevirtPass::SBOResidency residency) {
  switch (residency) {
  case FunctionDevirtPass::SBOResidency::NotTriviallyCopyable:
    return {cir::OptRejectReason::FdNotSBOResidentCopyable,
            "cannot prove SBO residency (not trivially copyable)"};
  case FunctionDevirtPass::SBOResidency::NotTriviallyDestructible:
    return {cir::OptRejectReason::FdNotSBOResidentDestructible,
            "cannot prove SBO residency (not trivially destructible)"};
  case FunctionDevirtPass::SBOResidency::UnknownOrTooLarge:
  case FunctionDevirtPass::SBOResidency::Yes:
    break;
  }
  return {cir::OptRejectReason::FdNotInSBO, "callable does not fit in SBO"};
}

// Every operator() the payload declares, as emitted functions, in declaration
// order. A lambda has exactly one; a functor may have several overloads, and
// which one a dispatch site calls is decided by that site's argument types --
// so returning all of them is the only way a caller can pick correctly.
void FunctionDevirtPass::collectCallableOperators(
    cir::CallOp ctorCall, llvm::SmallVectorImpl<cir::FuncOp> &out) {
  // Fast path: plain function pointer payload -- the resolved FuncOp IS the
  // callable. The transform path detects this via a signature mismatch
  // (callable has no extra "this" parameter) and emits a direct call
  // accordingly.
  if (auto fn = tryGetFunctionPointerCallee(ctorCall, symTable)) {
    out.push_back(fn);
    return;
  }

  auto *cxxRecord = getCallableCXXRecord(ctorCall);
  if (!cxxRecord)
    return;

  llvm::SmallVector<const clang::CXXMethodDecl *> callOps;
  if (cxxRecord->isLambda()) {
    if (auto *callOp = cxxRecord->getLambdaCallOperator())
      callOps.push_back(callOp);
  } else {
    for (auto *method : cxxRecord->methods())
      if (method->isOverloadedOperator() &&
          method->getOverloadedOperator() == clang::OO_Call)
        callOps.push_back(method);
  }

  // A TEMPLATE operator() is not a method of the record -- it is a
  // FunctionTemplateDecl among its declarations, and methods() (and, for a
  // generic lambda, getLambdaCallOperator()) hands back the uninstantiated
  // pattern, which no emitted function corresponds to. What the dispatch site
  // called is one *specialization*, so collect those; the caller picks by
  // signature exactly as it does for a plain overload set.
  //
  // This is not a corner: `[](auto x) { ... }` is a generic lambda and its
  // operator() is a template, so before this every generic lambda in a
  // type-erased callable resolved to nothing. std::reference_wrapper and
  // deduced-argument functors are the same shape.
  for (auto *decl : cxxRecord->decls()) {
    auto *tmpl = clang::dyn_cast<clang::FunctionTemplateDecl>(decl);
    if (!tmpl)
      continue;
    auto *pattern =
        clang::dyn_cast<clang::CXXMethodDecl>(tmpl->getTemplatedDecl());
    if (!pattern || !pattern->isOverloadedOperator() ||
        pattern->getOverloadedOperator() != clang::OO_Call)
      continue;
    for (auto *spec : tmpl->specializations())
      if (auto *method = clang::dyn_cast<clang::CXXMethodDecl>(spec))
        callOps.push_back(method);
  }

  if (callOps.empty())
    return;

  // Search the module for the FuncOps whose AST attribute matches those
  // declarations. We cannot use name mangling here because
  // createMangleContext() produces a fresh context with an empty AnonStructIds
  // map, which causes all local lambdas to receive ordinal 0 regardless of
  // their actual position. Matching by AST declaration pointer is both correct
  // and efficient.
  llvm::SmallVector<cir::FuncOp> found(callOps.size(), cir::FuncOp());
  theModule.walk([&](cir::FuncOp funcOp) {
    auto methodAttr = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclAttr>(
        funcOp.getAstAttr());
    if (!methodAttr)
      return;
    for (auto [i, callOp] : llvm::enumerate(callOps))
      if (methodAttr.getAst() == callOp)
        found[i] = funcOp;
  });
  for (cir::FuncOp fn : found)
    if (fn)
      out.push_back(fn);
}

cir::FuncOp FunctionDevirtPass::getCallableOperator(cir::CallOp ctorCall) {
  llvm::SmallVector<cir::FuncOp> callables;
  collectCallableOperators(ctorCall, callables);
  // An overload set has no single answer without looking at the dispatch site,
  // and picking the first declaration is how you devirtualize to the wrong
  // callee. Callers that can see the site resolve it there
  // (collectCallableOperators); the ones that cannot decline instead of
  // guessing.
  if (callables.size() != 1)
    return {};
  return callables.front();
}

//===----------------------------------------------------------------------===//
// std::function safety checks
//===----------------------------------------------------------------------===//

bool FunctionDevirtPass::hasExactlyOneConvertingCtor(cir::AllocaOp fnAlloca,
                                                     cir::CallOp &outCtorCall) {
  unsigned count = 0;
  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();
    auto call = mlir::dyn_cast<cir::CallOp>(user);
    if (!call)
      continue;
    if (use.getOperandNumber() != 0)
      continue;
    if (isStdFunctionConvertingCtor(call)) {
      outCtorCall = call;
      count++;
    }

    // Also check for assignment operators which would change the callable.
    auto callee = call.getDirectCallee(*symTable);
    if (!callee)
      continue;

    // Check for methods that change the stored callable.
    auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
        callee.getAstAttr());
    if (funcDecl && isStdFunctionMember(callee)) {
      // swap() changes the stored callable.
      if (funcDecl.getDeclName().isIdentifier() &&
          (funcDecl.getName() == "swap" || funcDecl.getName() == "assign"))
        return false;

      // Template operator=(Callable&&) is not a C++ special member, so it
      // won't have CXXAssignAttr. Detect it via the AST overloaded operator.
      if (funcDecl.isOverloadedOperator() &&
          funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Equal)
        return false;
    }

    // Also catch compiler-generated copy/move assignment operators
    // (these have CXXAssignAttr as a special member).
    auto cxxSpecial = callee.getCxxSpecialMemberAttr();
    if (cxxSpecial && mlir::isa<cir::CXXAssignAttr>(cxxSpecial))
      return false;
  }
  return count == 1;
}

bool FunctionDevirtPass::hasEscaped(cir::AllocaOp fnAlloca) {
  // Helper: a LoadOp on the alloca is benign iff every use of the loaded
  // value is a by-value pass into a callee whose corresponding parameter
  // is devirtualizable per the IPA summary. This handles the common
  // pando pattern:
  //
  //   %0 = cir.alloca std::function ...
  //   cir.call @function::function(...)(%0, %lambda)   // converting ctor
  //   %v = cir.load %0                                  // load by value
  //   cir.call @Sink::Sink(%dst, %v, ...)               // pass by value
  //   cir.call @function::~function(%0)
  //
  // The load itself is not an escape; the alloca's storage is still only
  // observed via std::function members. The /value/ does flow into a
  // callee, but if that callee's parameter is "devirtualizable" it never
  // observes anything but operator()/dtor either.
  auto loadIsSafelyConsumed = [&](cir::LoadOp loadOp) -> bool {
    for (auto &loadUse : loadOp.getResult().getUses()) {
      auto *loadUser = loadUse.getOwner();
      // Allow by-value passes into call/try_call where the callee
      // parameter is devirtualizable.
      auto checkCallUse = [&](auto callLike) -> bool {
        auto callee = callLike.getDirectCallee(*symTable);
        if (!callee)
          return false;
        unsigned opIdx = loadUse.getOperandNumber();
        // This walk is std::function's own escape analysis.
        const auto &summary = getOrComputeIPASummary(callee, std::nullopt);
        if (opIdx >= summary.devirtualizableParams.size())
          return false;
        return summary.devirtualizableParams[opIdx];
      };
      if (auto call = mlir::dyn_cast<cir::CallOp>(loadUser)) {
        if (checkCallUse(call))
          continue;
        return false;
      }
      if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(loadUser)) {
        if (checkCallUse(tryCall))
          continue;
        return false;
      }
      // Conservative: anything else (store of loaded value, return, etc.)
      // is treated as an escape of the load.
      return false;
    }
    return true;
  };

  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();

    // Known safe: std::function member calls (ctor/dtor/operator()) where
    // the alloca is the 'this' (first) argument.
    if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
      if (use.getOperandNumber() == 0 && isStdFunctionMemberCall(call))
        continue;
      // Sub-classify by operand position.
      if (use.getOperandNumber() != 0) {
        ++NumFDRejectedAllocaArgNonZeroOperand;
        cir::emitOptimizationRemarkMissed(
            call, "cir-function-devirt",
            cir::OptRejectReason::FdAllocaArgNonZeroOperand,
            "rejected: std::function alloca used as non-this operand (passed "
            "as a call argument)");
      } else {
        ++NumFDRejectedAllocaUnknownThisCall;
        cir::emitOptimizationRemarkMissed(
            call, "cir-function-devirt",
            cir::OptRejectReason::FdAllocaUnknownThisCall,
            "rejected: std::function alloca is the this-operand of an "
            "unrecognized (non-member) call");
      }
      return true;
    }

    if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
      if (use.getOperandNumber() == 0 && isStdFunctionMemberCall(tryCall))
        continue;
      // Sub-classify by operand position.
      if (use.getOperandNumber() != 0) {
        ++NumFDRejectedAllocaArgNonZeroOperand;
        cir::emitOptimizationRemarkMissed(
            tryCall, "cir-function-devirt",
            cir::OptRejectReason::FdAllocaArgNonZeroOperand,
            "rejected: std::function alloca used as non-this operand (passed "
            "as a try_call argument)");
      } else {
        ++NumFDRejectedAllocaUnknownThisCall;
        cir::emitOptimizationRemarkMissed(
            tryCall, "cir-function-devirt",
            cir::OptRejectReason::FdAllocaUnknownThisCall,
            "rejected: std::function alloca is the this-operand of an "
            "unrecognized (non-member) try_call");
      }
      return true;
    }

    // Known safe: lifetime markers.
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;

    // Known safe: load whose value is only consumed by callees with
    // devirtualizable parameters at the load's use index.
    if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
      if (loadIsSafelyConsumed(loadOp))
        continue;
      ++NumFDRejectedLoadConsumed;
      cir::emitOptimizationRemarkMissed(
          loadOp, "cir-function-devirt", cir::OptRejectReason::FdLoadConsumed,
          "rejected: load of std::function alloca consumed in a "
          "non-devirtualizable way");
      return true;
    }

    // Known safe: casts (e.g., to base class _Function_base).
    // Recursively check the cast result's uses.
    if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
      // Check all uses of the cast result are also safe.
      bool castSafe = true;
      for (auto &castUse : cast.getResult().getUses()) {
        auto *castUser = castUse.getOwner();
        if (auto call = mlir::dyn_cast<cir::CallOp>(castUser)) {
          if (castUse.getOperandNumber() == 0 &&
              (isStdFunctionMemberCall(call) ||
               isStdFunctionBaseMemberCall(call, symTable)))
            continue;
          castSafe = false;
          break;
        }
        if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(castUser)) {
          if (castUse.getOperandNumber() == 0 &&
              (isStdFunctionMemberCall(tryCall) ||
               isStdFunctionBaseMemberCall(tryCall, symTable)))
            continue;
          castSafe = false;
          break;
        }
        // Any other use of the cast result is an escape.
        castSafe = false;
        break;
      }
      if (castSafe)
        continue;
      ++NumFDRejectedCastUse;
      cir::emitOptimizationRemarkMissed(
          cast, "cir-function-devirt",
          cir::OptRejectReason::FdCastNonMemberCall,
          "rejected: cast of std::function alloca has non-member-call user");
      return true;
    }

    // Everything else is an escape.
    ++NumFDRejectedUnhandledUse;
    cir::emitOptimizationRemarkMissed(
        user, "cir-function-devirt", cir::OptRejectReason::FdUnhandledAllocaUse,
        "rejected: unhandled use of std::function alloca");
    return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// llvm::function_ref safety checks
//===----------------------------------------------------------------------===//

bool FunctionDevirtPass::hasExactlyOneConvertingCtorFunctionRef(
    cir::AllocaOp fnAlloca, cir::CallOp &outCtorCall) {
  unsigned count = 0;
  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();
    auto call = mlir::dyn_cast<cir::CallOp>(user);
    if (!call)
      continue;
    if (use.getOperandNumber() != 0)
      continue;
    if (isFunctionRefConvertingCtor(call)) {
      outCtorCall = call;
      count++;
    }

    // Check for assignment operators which would change the stored callable.
    auto callee = call.getDirectCallee(*symTable);
    if (!callee)
      continue;

    auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
        callee.getAstAttr());
    if (funcDecl && isFunctionRefMember(callee)) {
      // operator= would change the stored callable.
      if (funcDecl.isOverloadedOperator() &&
          funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Equal)
        return false;
    }

    auto cxxSpecial = callee.getCxxSpecialMemberAttr();
    if (cxxSpecial && mlir::isa<cir::CXXAssignAttr>(cxxSpecial))
      return false;
  }
  return count == 1;
}

bool FunctionDevirtPass::hasEscapedFunctionRef(cir::AllocaOp fnAlloca) {
  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();

    // Known safe: function_ref member calls (ctor/operator()) where
    // the alloca is the 'this' (first) argument.
    if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
      if (use.getOperandNumber() == 0 && isFunctionRefMemberCall(call))
        continue;
      return true;
    }

    if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
      if (use.getOperandNumber() == 0 && isFunctionRefMemberCall(tryCall))
        continue;
      return true;
    }

    // Known safe: lifetime markers.
    if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
      continue;

    // Known safe: casts. function_ref is simpler (no base class), but
    // still allow casts if all uses are safe.
    if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
      bool castSafe = true;
      for (auto &castUse : cast.getResult().getUses()) {
        auto *castUser = castUse.getOwner();
        if (auto call = mlir::dyn_cast<cir::CallOp>(castUser)) {
          if (castUse.getOperandNumber() == 0 && isFunctionRefMemberCall(call))
            continue;
          castSafe = false;
          break;
        }
        if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(castUser)) {
          if (castUse.getOperandNumber() == 0 &&
              isFunctionRefMemberCall(tryCall))
            continue;
          castSafe = false;
          break;
        }
        castSafe = false;
        break;
      }
      if (castSafe)
        continue;
      return true;
    }

    return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// std::function transformation
//===----------------------------------------------------------------------===//

// Get a pointer to the SBO buffer inside a std::function object.
// Returns nullptr if the SBO buffer field cannot be found.
//
// libstdc++ layout:
//   std::function [member 0: _Function_base, member 1: _M_invoker]
//     └─ _Function_base [member 0: _M_functor (_Any_data), member 1:
//     _M_manager]
//        └─ _Any_data (union) [member 0: _Nocopy_types, member 1: _M_pod_data
//        (char[16])]
//
// libc++: layout:
//   std::function [member 0: __f_ (__value_func), ...]
//     └─ __value_func [member 0: __buf_ (char[N]), ...]
static mlir::Value getSBOBufferPtr(cir::CIRBaseBuilderTy &builder,
                                   mlir::Location loc, mlir::Value fnPtr,
                                   cir::AllocaOp fnAlloca,
                                   const clang::ASTContext &astCtx) {
  auto fnPtrTy = mlir::dyn_cast<cir::PointerType>(fnPtr.getType());
  if (!fnPtrTy)
    return nullptr;
  auto fnRecordTy = mlir::dyn_cast<cir::RecordType>(fnPtrTy.getPointee());
  if (!fnRecordTy)
    return nullptr;

  auto members = fnRecordTy.getMembers();
  if (members.empty())
    return nullptr;

  // Try libstdc++ layout: std::function -> [0] _Function_base -> [0] _Any_data
  // -> [1] _M_pod_data
  if (auto baseTy = mlir::dyn_cast<cir::RecordType>(members[0])) {
    auto baseMembers = baseTy.getMembers();
    if (!baseMembers.empty()) {
      if (auto functorTy = mlir::dyn_cast<cir::RecordType>(baseMembers[0])) {
        auto functorMembers = functorTy.getMembers();
        if (functorMembers.size() > 1) {
          // Access: std::function* -> _Function_base* -> _Any_data* ->
          // _M_pod_data*
          auto basePtrTy = cir::PointerType::get(builder.getContext(), baseTy);
          auto basePtr = builder.createGetMember(loc, basePtrTy, fnPtr, "", 0);

          auto functorPtrTy =
              cir::PointerType::get(builder.getContext(), functorTy);
          auto functorPtr =
              builder.createGetMember(loc, functorPtrTy, basePtr, "", 0);

          auto sboFieldTy = functorMembers[1];
          auto sboFieldPtrTy =
              cir::PointerType::get(builder.getContext(), sboFieldTy);
          return builder.createGetMember(loc, sboFieldPtrTy, functorPtr, "", 1);
        }
      }
    }
  }

  // Try libc++ layout: std::function -> [0] __value_func -> [0] __buf_
  // (Implementation varies, but __buf_ is typically at index 0)
  if (auto valueFuncTy = mlir::dyn_cast<cir::RecordType>(members[0])) {
    auto valueFuncMembers = valueFuncTy.getMembers();
    if (!valueFuncMembers.empty()) {
      // Access: std::function* -> __value_func* -> __buf_*
      auto valueFuncPtrTy =
          cir::PointerType::get(builder.getContext(), valueFuncTy);
      auto valueFuncPtr =
          builder.createGetMember(loc, valueFuncPtrTy, fnPtr, "", 0);

      auto bufFieldTy = valueFuncMembers[0];
      auto bufFieldPtrTy =
          cir::PointerType::get(builder.getContext(), bufFieldTy);
      return builder.createGetMember(loc, bufFieldPtrTy, valueFuncPtr, "", 0);
    }
  }

  return nullptr;
}

// Attribute set on a `cir.call exception` that lives inside a *synthetic*
// `cir.try` whose canonical cleanup region is owned by an earlier sibling
// call in the same try (see CIRGenCall.cpp). FlattenCFG relies on the
// invariant: at least one prior call in the synthetic try carries a
// non-empty cleanup region. When we replace one of these calls during
// devirtualization we must transfer the cleanup region (if any) and the
// share attribute (if any) to the new call so the invariant survives.
//
// The string literal is duplicated here (not exported from CIRGenCall /
// FlattenCFG) to avoid a header dependency just for an attribute name.
// (See FlattenCFG.cpp:55, CIRGenCall.cpp:40.)
namespace {
constexpr llvm::StringLiteral kShareSyntheticCleanupAttr =
    "cir.share_synthetic_cleanup";
} // namespace

// Transfer cleanup-region ownership and synthetic-try sharing attributes
// from `oldCall` to `newCall`. Both must be `cir.call` with the
// `exception` unit attribute. After this returns `oldCall`'s cleanup
// region is empty (its body has been moved into `newCall`).
//
// Without this transfer, replacing a synthetic-try participant call with
// a fresh `cir.call exception` would either:
//   - drop the canonical cleanup region (dtor for a moved-from temporary),
//     leaving sibling `kShareSyntheticCleanupAttr` calls without a
//     representative -- FlattenCFG asserts on this; or
//   - drop the share attribute itself, causing FlattenCFG to treat the
//     replacement as a brand-new cleanup group with an empty cleanup,
//     producing a stale landing pad for the surrounding try.
static void transferSyntheticTryState(cir::CallOp oldCall,
                                      cir::CallOp newCall) {
  // Move the cleanup region body if non-empty -- this preserves the
  // canonical RAII destructors for moved-from temporaries owned by a
  // synthetic try wrapper.
  if (!oldCall.getCleanup().empty())
    newCall.getCleanup().takeBody(oldCall.getCleanup());
  // Preserve the "I'm a sharing participant" marker so FlattenCFG can
  // still re-link this call to a prior representative cleanup group.
  if (oldCall->hasAttr(kShareSyntheticCleanupAttr))
    newCall->setAttr(kShareSyntheticCleanupAttr,
                     mlir::UnitAttr::get(newCall.getContext()));
}

// Returns true iff the callable is a plain free function (function pointer
// payload) rather than a lambda/functor with a "this" pointer. Detection is
// purely structural: the lambda case always carries an extra "this" param
// while the function-pointer case does not.
// Do the operands we are about to forward actually fit the callee?
//
// The IPA rewrites below hand an `operator()` invocation's operands to the
// specialized callee verbatim, having checked only input(0) (the `this`
// type). That holds for an ordinary lambda, whose invoke and callee agree by
// construction -- and breaks on a GENERIC lambda, where `operator()` is a
// template: the invoke can pass an argument by value where the instantiation
// `T&&` expects a reference. Forwarding it emits a call whose argument types
// contradict the callee, and the pointer attributes of the original parameter
// (`nonnull`, `align`, `dereferenceable`) ride along onto an integer. LLVM's
// verifier catches it as
//
//     Attribute 'nonnull' applied to incompatible type!
//
// and aborts the compile. Found on a face-tracking source file under
// -fclangir-function-devirt-ipa, on an
// `operator()<unsigned long>` taking `T&&`.
//
// A pass that cannot express the call correctly must not rewrite it.
static bool ipaArgsMatchCallee(cir::FuncOp callee,
                               llvm::ArrayRef<mlir::Value> args) {
  auto fnTy = callee.getFunctionType();
  const unsigned n = fnTy.getNumInputs();
  if (fnTy.isVarArg() ? args.size() < n : args.size() != n)
    return false;
  for (unsigned i = 0; i < n; ++i)
    if (args[i].getType() != fnTy.getInput(i))
      return false;
  return true;
}

static bool isFreeFunctionCallable(cir::FuncOp callableOp,
                                   unsigned invokeCallNumOperands) {
  // invokeCall operand layout: [std::function this, arg0, arg1, ...]
  // lambda operator():         [lambda this,        arg0, arg1, ...] (same N)
  // free function:             [arg0, arg1, ...]                     (N-1)
  unsigned callableInputs = callableOp.getFunctionType().getNumInputs();
  return callableInputs + 1 == invokeCallNumOperands;
}

void FunctionDevirtPass::transform(cir::CallOp invokeCall,
                                   cir::AllocaOp fnAlloca,
                                   cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);

  auto loc = invokeCall.getLoc();

  // Function-pointer payload: just emit a direct call to the resolved
  // function with the original arguments (skipping the std::function 'this').
  // No SBO offset walk, no lambda 'this' synthesis.
  if (isFreeFunctionCallable(callableOp, invokeCall.getNumOperands())) {
    llvm::SmallVector<mlir::Value> newArgs;
    for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
      newArgs.push_back(invokeCall.getOperand(i));
    cir::CallOp newCall;
    if (invokeCall.getException()) {
      newCall = builder.createTryCallOp(loc, callableOp, newArgs);
      // Synthetic-try participants own a cleanup region and/or share-attr
      // that FlattenCFG depends on; copy them over before the old call dies.
      transferSyntheticTryState(invokeCall, newCall);
    } else {
      newCall = builder.createCallOp(loc, callableOp, newArgs);
    }
    invokeCall.replaceAllUsesWith(newCall);
    invokeCall.erase();
    // Applied counter: this fn-ptr-payload intra firing was
    // previously uncounted (its cir.try_call sibling already bumps it).
    ++NumDevirtIntra;
    cir::emitOptimizationRemark(
        newCall, "cir-function-devirt",
        "devirtualized std::function call (function pointer payload)");
    return;
  }

  // Get the lambda's record type from the callable's function type.
  auto callableFnTy = callableOp.getFunctionType();

  // The first parameter of the callable's operator() is 'this' (ptr to lambda).
  auto callableThisTy = callableFnTy.getInput(0);

  // Build 'this' pointer for the callable: get a pointer to the SBO buffer
  // field inside std::function, then bitcast it to the lambda closure type.
  auto fnPtr = invokeCall.getOperand(0); // this for operator()
  auto sboBufferPtr = getSBOBufferPtr(builder, loc, fnPtr, fnAlloca, *astCtx);
  if (!sboBufferPtr) {
    // Fallback: assume SBO buffer is at offset 0 (old behavior).
    // This should not happen if getSBOBufferPtr is correct, but keep it for
    // safety.
    invokeCall->emitWarning(
        "function-devirt: getSBOBufferPtr failed, using fallback bitcast");
    sboBufferPtr = fnPtr;
  }

  // If sboBufferPtr is a pointer to an array (e.g., !cir.ptr<!cir.array<!s8i x
  // 16>>), decay it to a pointer to the element type (!cir.ptr<!s8i>).
  auto sboBufferPtrTy =
      mlir::dyn_cast<cir::PointerType>(sboBufferPtr.getType());
  if (sboBufferPtrTy) {
    if (auto arrayTy =
            mlir::dyn_cast<cir::ArrayType>(sboBufferPtrTy.getPointee())) {
      auto eltPtrTy =
          cir::PointerType::get(builder.getContext(), arrayTy.getElementType());
      sboBufferPtr = builder.createCast(loc, cir::CastKind::array_to_ptrdecay,
                                        sboBufferPtr, eltPtrTy);
    }
  }

  auto callableThisPtr =
      builder.createBitcast(loc, sboBufferPtr, callableThisTy);

  // Build the argument list: callable's this + original args (skipping
  // the original std::function 'this').
  llvm::SmallVector<mlir::Value> newArgs;
  newArgs.push_back(callableThisPtr);
  for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
    newArgs.push_back(invokeCall.getOperand(i));

  // Create the direct call, preserving the exception attribute if present.
  cir::CallOp newCall;
  if (invokeCall.getException()) {
    newCall = builder.createTryCallOp(loc, callableOp, newArgs);
    // Synthetic-try participants own a cleanup region and/or share-attr
    // that FlattenCFG depends on; copy them over before the old call dies.
    transferSyntheticTryState(invokeCall, newCall);
  } else {
    newCall = builder.createCallOp(loc, callableOp, newArgs);
  }

  // Replace uses and erase.
  invokeCall.replaceAllUsesWith(newCall);
  invokeCall.erase();

  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              "devirtualized std::function call");
}

void FunctionDevirtPass::transform(cir::TryCallOp invokeCall,
                                   cir::AllocaOp fnAlloca,
                                   cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);

  auto loc = invokeCall.getLoc();

  // Function-pointer payload: emit a direct call (no SBO walk, no this).
  // The wrapped function may itself throw, so honor the try-call semantics
  // by branching to the normal destination after a regular call -- same as
  // the existing stateless-lambda path which assumes the callable is a
  // simple function.
  if (isFreeFunctionCallable(callableOp, invokeCall.getNumOperands())) {
    llvm::SmallVector<mlir::Value> newArgs;
    for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
      newArgs.push_back(invokeCall.getOperand(i));
    auto newCall = builder.createCallOp(loc, callableOp, newArgs);
    invokeCall.replaceAllUsesWith(newCall);
    auto *normalDest = invokeCall.getNormalDest();
    builder.setInsertionPointAfter(newCall);
    cir::BrOp::create(builder, loc, normalDest);
    invokeCall.erase();
    ++NumDevirtIntra;
    cir::emitOptimizationRemark(
        newCall, "cir-function-devirt",
        "devirtualized std::function call (function pointer payload)");
    return;
  }

  auto callableFnTy = callableOp.getFunctionType();
  auto callableThisTy = callableFnTy.getInput(0);

  // Build 'this' pointer for the callable: get a pointer to the SBO buffer
  // field inside std::function, then bitcast it to the lambda closure type.
  auto fnPtr = invokeCall.getOperand(0);
  auto sboBufferPtr = getSBOBufferPtr(builder, loc, fnPtr, fnAlloca, *astCtx);
  if (!sboBufferPtr) {
    // Fallback: assume SBO buffer is at offset 0 (old behavior).
    sboBufferPtr = fnPtr;
  }
  auto callableThisPtr =
      builder.createBitcast(loc, sboBufferPtr, callableThisTy);

  llvm::SmallVector<mlir::Value> newArgs;
  newArgs.push_back(callableThisPtr);
  for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
    newArgs.push_back(invokeCall.getOperand(i));

  // For a stateless lambda, operator() doesn't throw (it's a simple
  // function). Replace try_call with a regular call + unconditional branch
  // to the normal destination.
  auto newCall = builder.createCallOp(loc, callableOp, newArgs);

  // Replace uses of the try_call result.
  invokeCall.replaceAllUsesWith(newCall);

  // Add an unconditional branch to the normal destination.
  auto *normalDest = invokeCall.getNormalDest();
  builder.setInsertionPointAfter(newCall);
  cir::BrOp::create(builder, loc, normalDest);

  // Erase the old try_call.
  invokeCall.erase();

  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              "devirtualized std::function call");
}

//===----------------------------------------------------------------------===//
// llvm::function_ref transformation
//===----------------------------------------------------------------------===//

// Ensure the callable `this` pointer is valid at the devirtualized call site.
// Some codegen paths materialize the callable temporary inside a nested scope
// region, so the converting ctor's temp does not dominate the (post-scope)
// invocation. The temp is function-scoped alloca storage, constructed before
// the invocation and (for function_ref, which does not own the callable) not
// destroyed before it, so hoisting the alloca to the entry block makes its SSA
// value dominate without changing semantics. Returns true iff `callablePtr`
// dominates `useOp` afterwards; callers must skip devirt (leaving valid IR)
// when this returns false.
static bool ensureCallablePtrDominates(mlir::Value callablePtr,
                                       mlir::Operation *useOp) {
  if (mlir::DominanceInfo().properlyDominates(callablePtr, useOp))
    return true;
  auto alloca = callablePtr.getDefiningOp<cir::AllocaOp>();
  if (!alloca || alloca.getDynAllocSize())
    return false;
  auto funcOp = useOp->getParentOfType<cir::FuncOp>();
  if (!funcOp || funcOp.getBody().empty())
    return false;
  mlir::Block &entry = funcOp.getBody().front();
  alloca->moveBefore(&entry, entry.begin());
  return mlir::DominanceInfo().properlyDominates(callablePtr, useOp);
}

// Non-mutating mirror of ensureCallablePtrDominates: reports whether a
// function_ref devirt WOULD succeed (callablePtr already dominates useOp, or is
// a function-scoped alloca that could be hoisted to the entry block to make it
// dominate) WITHOUT performing the hoist. Used by evaluate-only so the
// would-fire count matches a real transform run, which bails when this fails.
static bool functionRefWouldDominate(mlir::Value callablePtr,
                                     mlir::Operation *useOp) {
  if (mlir::DominanceInfo().properlyDominates(callablePtr, useOp))
    return true;
  auto alloca = callablePtr.getDefiningOp<cir::AllocaOp>();
  if (!alloca || alloca.getDynAllocSize())
    return false;
  auto funcOp = useOp->getParentOfType<cir::FuncOp>();
  if (!funcOp || funcOp.getBody().empty())
    return false;
  // Hoisting the alloca to the entry block would make it dominate useOp.
  return true;
}

void FunctionDevirtPass::transformFunctionRef(cir::CallOp invokeCall,
                                              cir::AllocaOp fnAlloca,
                                              cir::CallOp ctorCall,
                                              cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);

  auto loc = invokeCall.getLoc();

  auto callableFnTy = callableOp.getFunctionType();
  auto callableThisTy = callableFnTy.getInput(0);

  // For function_ref, the callable's address was passed as the 2nd arg
  // to the converting constructor. Use that directly as the 'this' pointer
  // for the callable's operator().
  auto callablePtr = ctorCall.getOperand(1);
  if (!ensureCallablePtrDominates(callablePtr, invokeCall))
    return;
  auto callableThisPtr =
      builder.createBitcast(loc, callablePtr, callableThisTy);

  // Build the argument list: callable's this + original args (skipping
  // the function_ref 'this').
  llvm::SmallVector<mlir::Value> newArgs;
  newArgs.push_back(callableThisPtr);
  for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
    newArgs.push_back(invokeCall.getOperand(i));

  cir::CallOp newCall;
  if (invokeCall.getException()) {
    newCall = builder.createTryCallOp(loc, callableOp, newArgs);
    transferSyntheticTryState(invokeCall, newCall);
  } else {
    newCall = builder.createCallOp(loc, callableOp, newArgs);
  }

  invokeCall.replaceAllUsesWith(newCall);
  invokeCall.erase();

  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              "devirtualized llvm::function_ref call");
}

void FunctionDevirtPass::transformFunctionRef(cir::TryCallOp invokeCall,
                                              cir::AllocaOp fnAlloca,
                                              cir::CallOp ctorCall,
                                              cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);

  auto loc = invokeCall.getLoc();

  auto callableFnTy = callableOp.getFunctionType();
  auto callableThisTy = callableFnTy.getInput(0);

  auto callablePtr = ctorCall.getOperand(1);
  if (!ensureCallablePtrDominates(callablePtr, invokeCall))
    return;
  auto callableThisPtr =
      builder.createBitcast(loc, callablePtr, callableThisTy);

  llvm::SmallVector<mlir::Value> newArgs;
  newArgs.push_back(callableThisPtr);
  for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
    newArgs.push_back(invokeCall.getOperand(i));

  auto newCall = builder.createCallOp(loc, callableOp, newArgs);

  invokeCall.replaceAllUsesWith(newCall);

  auto *normalDest = invokeCall.getNormalDest();
  builder.setInsertionPointAfter(newCall);
  cir::BrOp::create(builder, loc, normalDest);

  invokeCall.erase();

  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              "devirtualized llvm::function_ref call");
}

//===----------------------------------------------------------------------===//
// absl::AnyInvocable transformation
//===----------------------------------------------------------------------===//

void FunctionDevirtPass::transformAnyInvocable(cir::CallOp invokeCall,
                                               cir::AllocaOp fnAlloca,
                                               cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);

  auto loc = invokeCall.getLoc();

  auto callableFnTy = callableOp.getFunctionType();
  auto callableThisTy = callableFnTy.getInput(0);

  // AnyInvocable stores the callable in an inline buffer at offset 0
  // (similar to std::function SBO). Bitcast the AnyInvocable 'this' pointer
  // to the callable's 'this' type.
  auto fnPtr = invokeCall.getOperand(0);
  auto callableThisPtr = builder.createBitcast(loc, fnPtr, callableThisTy);

  llvm::SmallVector<mlir::Value> newArgs;
  newArgs.push_back(callableThisPtr);
  for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
    newArgs.push_back(invokeCall.getOperand(i));

  cir::CallOp newCall;
  if (invokeCall.getException()) {
    newCall = builder.createTryCallOp(loc, callableOp, newArgs);
    transferSyntheticTryState(invokeCall, newCall);
  } else {
    newCall = builder.createCallOp(loc, callableOp, newArgs);
  }

  invokeCall.replaceAllUsesWith(newCall);
  invokeCall.erase();

  // Applied counter: AnyInvocable devirt is an intra-
  // procedural firing, previously uncounted.
  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              "devirtualized absl::AnyInvocable call");
}

void FunctionDevirtPass::transformAnyInvocable(cir::TryCallOp invokeCall,
                                               cir::AllocaOp fnAlloca,
                                               cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);

  auto loc = invokeCall.getLoc();

  auto callableFnTy = callableOp.getFunctionType();
  auto callableThisTy = callableFnTy.getInput(0);

  auto fnPtr = invokeCall.getOperand(0);
  auto callableThisPtr = builder.createBitcast(loc, fnPtr, callableThisTy);

  llvm::SmallVector<mlir::Value> newArgs;
  newArgs.push_back(callableThisPtr);
  for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
    newArgs.push_back(invokeCall.getOperand(i));

  auto newCall = builder.createCallOp(loc, callableOp, newArgs);

  invokeCall.replaceAllUsesWith(newCall);

  auto *normalDest = invokeCall.getNormalDest();
  builder.setInsertionPointAfter(newCall);
  cir::BrOp::create(builder, loc, normalDest);

  invokeCall.erase();

  // Applied counter: AnyInvocable devirt is an intra-
  // procedural firing, previously uncounted.
  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              "devirtualized absl::AnyInvocable call");
}

//===----------------------------------------------------------------------===//
// IPA: interprocedural devirtualization
//===----------------------------------------------------------------------===//

// Forward declarations for std::function copy/move constructor classifiers
// (definitions live further down in the file).
static bool isStdFunctionCopyOrMoveCtor(cir::CallOp call,
                                        mlir::SymbolTable *symTable);
static bool isStdFunctionCopyOrMoveCtor(cir::TryCallOp call,
                                        mlir::SymbolTable *symTable);

// Forward declarations for the widened-family classifiers (defined with the
// rest of the family code further down).
namespace {
using ExtraCallableFamily = FunctionDevirtPass::ExtraCallableFamily;
bool isFamilyMember(cir::FuncOp callee, ExtraCallableFamily family);
bool isFamilyOperatorCall(cir::FuncOp callee, ExtraCallableFamily family);
bool isFamilyType(mlir::Type t, ExtraCallableFamily family);
} // namespace

// The IPA predicates, over either std::function (the unset family) or one of
// the widened families. Keeping them side by side is what lets one parameter
// analysis and one clone specializer serve both.
bool FunctionDevirtPass::isCallableMemberCall(
    mlir::Operation *op, std::optional<ExtraCallableFamily> family) {
  cir::FuncOp callee;
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    callee = call.getDirectCallee(*symTable);
  else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(op))
    callee = tryCall.getDirectCallee(*symTable);
  if (!callee)
    return false;
  if (family)
    return isFamilyMember(callee, *family);
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return isStdFunctionMemberCall(call) ||
           isStdFunctionBaseMemberCall(call, symTable);
  auto tryCall = mlir::cast<cir::TryCallOp>(op);
  return isStdFunctionMemberCall(tryCall) ||
         isStdFunctionBaseMemberCall(tryCall, symTable);
}

bool FunctionDevirtPass::isCallableInvocation(
    mlir::Operation *op, std::optional<ExtraCallableFamily> family) {
  cir::FuncOp callee;
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    callee = call.getDirectCallee(*symTable);
  else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(op))
    callee = tryCall.getDirectCallee(*symTable);
  if (!callee)
    return false;
  if (family)
    return isFamilyOperatorCall(callee, *family);
  if (auto call = mlir::dyn_cast<cir::CallOp>(op))
    return isStdFunctionInvocation(call);
  return isStdFunctionInvocation(mlir::cast<cir::TryCallOp>(op));
}

// Check if a std::function parameter is "devirtualizable": only used
// via operator() calls and destructor calls on the parameter, never
// stored, returned, or passed to another function.
bool FunctionDevirtPass::isDevirtualizableParameter(
    cir::FuncOp func, unsigned paramIdx,
    std::optional<ExtraCallableFamily> family) {
  if (func.isDeclaration()) {
    ++NumFDRejectedCalleeShape;
    cir::emitOptimizationRemarkMissed(
        func, "cir-function-devirt", cir::OptRejectReason::FdCalleeDeclaration,
        "rejected: callee is a declaration (no body)");
    return false;
  }

  auto &body = func.getBody();
  if (body.empty()) {
    ++NumFDRejectedCalleeShape;
    cir::emitOptimizationRemarkMissed(func, "cir-function-devirt",
                                      cir::OptRejectReason::FdCalleeEmptyBody,
                                      "rejected: callee has empty body");
    return false;
  }

  auto &entryBlock = body.front();
  if (paramIdx >= entryBlock.getNumArguments()) {
    ++NumFDRejectedCalleeShape;
    cir::emitOptimizationRemarkMissed(
        func, "cir-function-devirt",
        cir::OptRejectReason::FdParamIndexOutOfRange,
        "rejected: parameter index out of range");
    return false;
  }

  auto paramVal = entryBlock.getArgument(paramIdx);

  // Walk all uses of the parameter (transitively through casts).
  // Allowed uses:
  //   - std::function operator() call (operand 0) -- invocation
  //   - std::function destructor call (operand 0) -- cleanup
  //   - std::function base class member calls (operand 0) via cast
  //   - Transparent casts (bitcast, base_class_addr)
  //   - Lifetime markers
  //   - Source-position (operand 1) of a std::function copy/move ctor
  //     where the destination (operand 0) is itself a tracked safe alias
  //     (a local alloca, or a member field of `this` via cir.get_member).
  //     This handles the textbook "consume by value" pattern where a
  //     by-value std::function parameter is move-constructed into a member
  //     field of an enclosing object (e.g. Iterable::Iterable storing
  //     `beginFn`/`endFn`).
  //
  // Disallowed:
  //   - Stored to memory not derived from the parameter chain
  //   - Returned from function
  //   - Passed to another function (including as a non-this argument)
  //     unless via the move/copy-ctor exception above
  //   - Any other use
  llvm::SmallVector<mlir::Value, 4> worklist;
  llvm::SmallPtrSet<mlir::Value, 8> visited;
  worklist.push_back(paramVal);
  visited.insert(paramVal);

  // Helper: decide whether `dest` (operand 0 of a std::function move/copy
  // ctor where our tracked value is the source) is a destination we can
  // continue to track safely. We allow: a local alloca (recurse into it),
  // a transparent cast of one (skip the cast), or a get_member of `this`
  // (the function's first parameter, when constructing an enclosing object
  // -- the std::function becomes part of that object).
  auto canTrackTransferDest = [&](mlir::Value dest) -> bool {
    mlir::Value cur = dest;
    while (cur) {
      if (auto cast = cur.getDefiningOp<cir::CastOp>()) {
        cur = cast.getSrc();
        continue;
      }
      if (auto alloca = cur.getDefiningOp<cir::AllocaOp>()) {
        // Local alloca destination -- queue as a tracked alias.
        if (visited.insert(alloca.getResult()).second)
          worklist.push_back(alloca.getResult());
        return true;
      }
      if (auto getMember = cur.getDefiningOp<cir::GetMemberOp>()) {
        // Member field of an enclosing object. If the address-of-object
        // base is the function's first parameter ("this"), this is a
        // legitimate sink -- we're moving into a field of the object
        // currently being constructed/operated-on. The std::function
        // member is then either invoked or destroyed via members of the
        // enclosing class, neither of which observes the source.
        //
        // The base may appear in a few forms:
        //   - directly the BlockArgument for "this" (operand 0)
        //   - a LoadOp of the local alloca that holds "this" (the
        //     standard pattern emitted by clang for member functions)
        //   - through transparent casts on either of the above
        mlir::Value base = getMember.getAddr();
        // Walk through casts and through a single LoadOp (which is the
        // standard "load this" pattern emitted before each member access).
        bool changed = true;
        while (changed) {
          changed = false;
          if (auto baseCast = base.getDefiningOp<cir::CastOp>()) {
            base = baseCast.getSrc();
            changed = true;
            continue;
          }
          if (auto baseLoad = base.getDefiningOp<cir::LoadOp>()) {
            // Allow load of the local alloca that stores "this" (the
            // entry block's first parameter). Detected by: the load's
            // address is an AllocaOp into which entryBlock.argument(0)
            // is stored.
            mlir::Value loadAddr = baseLoad.getAddr();
            while (auto castOp = loadAddr.getDefiningOp<cir::CastOp>())
              loadAddr = castOp.getSrc();
            if (auto allocaOp = loadAddr.getDefiningOp<cir::AllocaOp>()) {
              // Check if this alloca holds entryBlock.argument(0).
              for (auto &allocaUse : allocaOp.getResult().getUses()) {
                if (auto storeOp =
                        mlir::dyn_cast<cir::StoreOp>(allocaUse.getOwner())) {
                  if (storeOp.getAddr() == allocaOp.getResult() &&
                      storeOp.getValue() == entryBlock.getArgument(0))
                    return true;
                }
              }
            }
            return false;
          }
        }
        if (mlir::isa<mlir::BlockArgument>(base) &&
            mlir::cast<mlir::BlockArgument>(base) == entryBlock.getArgument(0))
          return true;
        return false;
      }
      // Unknown defining op -- conservatively reject.
      return false;
    }
    return false;
  };

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();

      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (use.getOperandNumber() == 0 && isCallableMemberCall(call, family))
          continue;
        // Source-position of a std::function copy/move ctor: treat as a
        // transparent transfer if the destination is something we can
        // continue to track (local alloca / get_member of `this`). Only
        // std::function has this exception -- for a widened family a transfer
        // is an escape until its move semantics are analyzed as carefully.
        if (!family && use.getOperandNumber() == 1 &&
            isStdFunctionCopyOrMoveCtor(call, symTable) &&
            call.getNumOperands() >= 2 &&
            canTrackTransferDest(call.getOperand(0)))
          continue;
        // Any other call use -- the parameter escapes. Sub-classify by
        // operand position.
        if (use.getOperandNumber() != 0) {
          ++NumFDRejectedParamArgNonZeroOperand;
          cir::emitOptimizationRemarkMissed(
              call, "cir-function-devirt",
              cir::OptRejectReason::FdParamArgNonZeroOperand,
              "rejected: parameter passed to function via non-this operand "
              "(argument position)");
        } else {
          ++NumFDRejectedParamUnknownThisCall;
          cir::emitOptimizationRemarkMissed(
              call, "cir-function-devirt",
              cir::OptRejectReason::FdParamUnknownThisCall,
              "rejected: parameter is the this-operand of an unrecognized "
              "call");
        }
        return false;
      }

      if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
        if (use.getOperandNumber() == 0 &&
            isCallableMemberCall(tryCall, family))
          continue;
        if (!family && use.getOperandNumber() == 1 &&
            isStdFunctionCopyOrMoveCtor(tryCall, symTable) &&
            tryCall.getNumOperands() >= 2 &&
            canTrackTransferDest(tryCall.getOperand(0)))
          continue;
        // Sub-classify by operand position.
        if (use.getOperandNumber() != 0) {
          ++NumFDRejectedParamArgNonZeroOperand;
          cir::emitOptimizationRemarkMissed(
              tryCall, "cir-function-devirt",
              cir::OptRejectReason::FdParamArgNonZeroOperand,
              "rejected: parameter passed to try_call via non-this operand "
              "(argument position)");
        } else {
          ++NumFDRejectedParamUnknownThisCall;
          cir::emitOptimizationRemarkMissed(
              tryCall, "cir-function-devirt",
              cir::OptRejectReason::FdParamUnknownThisCall,
              "rejected: parameter is the this-operand of an unrecognized "
              "try_call");
        }
        return false;
      }

      // Transparent pointer casts -- recurse into their uses. base_class_addr
      // belongs here too: it is how CIRGen reaches folly::Function's private
      // FunctionTraits base, where operator() lives, and it preserves the
      // address.
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(user)) {
        auto result = user->getResult(0);
        if (visited.insert(result).second)
          worklist.push_back(result);
        continue;
      }

      // Lifetime markers are fine.
      if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(user))
        continue;

      // Store: the parameter is being materialized from a by-value arg.
      // If our value is the address target, it's safe (write into alloca).
      // If our value is being stored somewhere, it escapes.
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == val) {
          // Something is being stored into our tracked alloca -- safe.
          continue;
        }
        if (store.getValue() == val) {
          // Our parameter is being stored. If it's a local alloca,
          // follow through (by-value materialization).
          auto addr = store.getAddr();
          if (addr.getDefiningOp<cir::AllocaOp>()) {
            if (visited.insert(addr).second)
              worklist.push_back(addr);
            continue;
          }
          ++NumFDRejectedParamStored;
          cir::emitOptimizationRemarkMissed(
              store, "cir-function-devirt",
              cir::OptRejectReason::FdParamStoredNonAlloca,
              "rejected: parameter stored to non-alloca address");
          return false;
        }
        ++NumFDRejectedParamStored;
        cir::emitOptimizationRemarkMissed(
            store, "cir-function-devirt",
            cir::OptRejectReason::FdParamUnrelatedStore,
            "rejected: store with unrelated operand kind");
        return false;
      }

      // Load from an alloca containing the parameter: follow the
      // loaded value's uses.
      if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
        auto loadResult = loadOp.getResult();
        if (visited.insert(loadResult).second)
          worklist.push_back(loadResult);
        continue;
      }

      // Return: parameter escapes.
      if (mlir::isa<cir::ReturnOp>(user)) {
        ++NumFDRejectedParamReturned;
        cir::emitOptimizationRemarkMissed(
            user, "cir-function-devirt", cir::OptRejectReason::FdParamReturned,
            "rejected: parameter returned from function");
        return false;
      }

      // Any other use is unsafe.
      ++NumFDRejectedParamUnhandled;
      cir::emitOptimizationRemarkMissed(
          user, "cir-function-devirt",
          cir::OptRejectReason::FdParamUnhandledUse,
          "rejected: unhandled use of parameter");
      return false;
    }
  }

  return true;
}

const FunctionDevirtPass::IPAFuncSummary &
FunctionDevirtPass::getOrComputeIPASummary(
    cir::FuncOp func, std::optional<ExtraCallableFamily> family) {
  IPASummaryKey key{func, family ? static_cast<int>(*family) : -1};
  auto it = ipaSummaryCache.find(key);
  if (it != ipaSummaryCache.end() && it->second.analyzed)
    return it->second;

  // Detect recursion.
  if (ipaAnalyzingFuncs.contains(key)) {
    auto &summary = ipaSummaryCache[key];
    summary.analyzed = true;
    return summary;
  }

  auto &summary = ipaSummaryCache[key];
  summary.analyzed = true;

  if (func.isDeclaration())
    return summary;

  auto &body = func.getBody();
  if (body.empty())
    return summary;

  unsigned numParams = body.front().getNumArguments();
  summary.devirtualizableParams.resize(numParams, false);

  ipaAnalyzingFuncs.insert(key);

  for (unsigned i = 0; i < numParams; ++i) {
    // Only check parameters of the family in question. The parameter could be
    // a pointer to the object (pass-by-pointer calling convention) or a value
    // of the object's type (pass-by-value).
    auto paramTy = func.getFunctionType().getInput(i);
    if (auto ptrTy = mlir::dyn_cast<cir::PointerType>(paramTy))
      paramTy = ptrTy.getPointee();
    bool matches = family ? isFamilyType(paramTy, *family)
                          : cir::isStdFunctionType(paramTy);
    if (!matches)
      continue;
    summary.devirtualizableParams[i] =
        isDevirtualizableParameter(func, i, family);
  }

  ipaAnalyzingFuncs.erase(key);

  return summary;
}

// Clone a callee and specialize it: replace operator() calls on the
// std::function parameter with direct calls to the known callable.
// The name of the specialization of `callee` at `paramIdx` for this callable.
// The parameter index is part of the key: without it a callee taking two
// type-erased parameters built from the SAME callable would look up the clone
// specialized for the other parameter and redirect to it.
static std::string specializationName(cir::FuncOp callee, unsigned paramIdx,
                                      cir::FuncOp callableOp) {
  return (callee.getSymName() + ".devirt." + callableOp.getSymName() + ".p" +
          llvm::Twine(paramIdx))
      .str();
}

// What the applied remark calls the family whose dispatch a clone specialized.
static std::string
appliedIPARemark(FunctionDevirtPass::CallablePlacement &placement,
                 bool fnPtrPayload) {
  llvm::StringRef name = "std::function";
  if (placement.family) {
    switch (*placement.family) {
    case FunctionDevirtPass::ExtraCallableFamily::FollyFunction:
      name = "folly::Function";
      break;
    case FunctionDevirtPass::ExtraCallableFamily::FollyFunctionRef:
      name = "folly::FunctionRef";
      break;
    case FunctionDevirtPass::ExtraCallableFamily::MoveOnlyFunction:
      name = "std::move_only_function";
      break;
    }
  }
  return ("devirtualized " + name + " call (IPA" +
          (fnPtrPayload ? ", function pointer payload)" : ")"))
      .str();
}

// The payload's `this` at a dispatch site inside a specialized clone.
//
// For std::function this path has always taken the object's address as the
// payload's, which holds because its SBO buffer starts at offset 0. A widened
// owning family carries the real byte offset of its inline buffer, and its
// `this` operand may be a base-class slice (folly::Function dispatches through
// its private FunctionTraits base), so walk back to the object the offset is
// relative to and check we got there. Returns null when we did not, in which
// case the site keeps its trampoline call -- the clone stays correct, just
// less optimized.
static mlir::Value
clonePayloadThis(cir::CIRBaseBuilderTy &builder, mlir::Location loc,
                 mlir::Value thisOperand,
                 FunctionDevirtPass::CallablePlacement &placement,
                 mlir::Type callableThisTy) {
  mlir::Value objPtr = thisOperand;
  if (placement.family) {
    while (auto *def = objPtr.getDefiningOp()) {
      if (!mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(def))
        break;
      objPtr = def->getOperand(0);
    }
    auto ptrTy = mlir::dyn_cast<cir::PointerType>(objPtr.getType());
    if (!ptrTy || !isFamilyType(ptrTy.getPointee(), *placement.family))
      return {};
    unsigned offset = placement.bufferOffset.value_or(0);
    if (offset != 0) {
      auto byteTy =
          cir::IntType::get(builder.getContext(), 8, /*isSigned=*/true);
      auto bytePtrTy = cir::PointerType::get(builder.getContext(), byteTy);
      mlir::Value bytes = builder.createBitcast(loc, objPtr, bytePtrTy);
      mlir::Value off = builder.getSignedInt(loc, offset, 64);
      objPtr = builder.createPtrStride(loc, bytes, off);
    }
  }
  return builder.createBitcast(loc, objPtr, callableThisTy);
}

cir::FuncOp FunctionDevirtPass::cloneAndSpecialize(cir::FuncOp callee,
                                                   unsigned paramIdx,
                                                   CallablePlacement &placement,
                                                   cir::CallOp callerCtorCall) {
  cir::FuncOp callableOp = placement.callableOp;
  std::string cloneName = specializationName(callee, paramIdx, callableOp);

  // Check if we've already created this specialization. Cached clones do
  // NOT count against the per-function / per-module clone budget: the
  // budget bounds the number of *distinct* specializations, and we get
  // the cached one for free.
  if (auto existing = symTable->lookup<cir::FuncOp>(cloneName))
    return existing;

  // Enforce clone-budget caps before allocating a new clone. The
  // per-function cap is keyed on the *original* callee's symbol name so
  // that all specializations of the same callee share one budget.
  llvm::StringRef originalName = callee.getSymName();
  unsigned &perFuncCount = clonesPerFunction[originalName];
  if (perFuncCount >= maxClonesPerFunction) {
    ++NumClonesRejectedByCap;
    cir::emitOptimizationRemarkMissed(
        callerCtorCall, "cir-function-devirt",
        cir::OptRejectReason::FdPerFunctionCloneCap,
        "rejected: per-function clone cap exceeded");
    return cir::FuncOp(); // null
  }
  if (totalClonesCreated >= maxClonesPerModule) {
    ++NumClonesRejectedByCap;
    cir::emitOptimizationRemarkMissed(
        callerCtorCall, "cir-function-devirt",
        cir::OptRejectReason::FdPerModuleCloneCap,
        "rejected: per-module clone cap exceeded");
    return cir::FuncOp(); // null
  }

  // Clone the function.
  auto clone = callee.clone();
  clone.setSymName(cloneName);
  clone.setSymVisibility("private");

  // The clone is a TU-local specialization, so it must have TU-local linkage.
  //
  // `linkage` and `comdat` are inherent attributes of `cir.func`, so `clone()`
  // copies them from the callee. Clone a `linkonce_odr` callee -- any inline or
  // template function -- and the specialization inherits weak linkage plus a
  // COMDAT group keyed on its own name, while `specializationName()` builds
  // that name out of the callee's and the callable's mangled names. Neither is
  // guaranteed unique across TUs: a lambda's `$_N` ordinal is per-TU, and an
  // internal-linkage enclosing function contributes no uniquifier. Two TUs can
  // therefore emit same-named clones with DIFFERENT bodies, each calling its
  // own TU-local lambda, and the linker keeps whichever came first:
  //
  //     a.cpp: static int helper() { ...[]{ return 1; }... }
  //     b.cpp: static int helper() { ...[]{ return 2; }... }
  //     both:  _Z11invoke_func...devirt._ZZL6helpervENK3$_0clEv.p0
  //     (linkonce_odr)
  //
  //     link a.o b.o -> a=1 b=1        link b.o a.o -> a=2 b=2
  //     correct:       a=1 b=2
  //
  // Silent and link-order-dependent, with no diagnostic anywhere. Internal
  // linkage is what `private` visibility above already intends, and it is what
  // the pass gets for free today whenever the callee happens to be `static`.
  //
  // No attempt is made to keep the COMDAT for the cases where the two names ARE
  // ODR-stable. That rule would have to hold for the callee and the callable
  // and stay true as the pass grows new specialization kinds, and it buys very
  // little: cross-TU sharing only ever applies when the same callee/callable
  // pair is specialized in several TUs, and function-devirt fires 87 times
  // across one whole app.
  clone.setLinkage(cir::GlobalLinkageKind::InternalLinkage);
  clone.setComdat(false);
  clone->removeAttr("comdat_name");

  // Remove the AST attribute from the clone to avoid ambiguity.
  clone.removeAstAttr();

  // Insert the clone into the module right after the original.
  callee->getBlock()->getOperations().insertAfter(callee->getIterator(), clone);
  symTable->insert(clone);

  // Charge the clone-budget now that the clone has been committed.
  ++perFuncCount;
  ++totalClonesCreated;

  // Now devirtualize operator() calls inside the clone for the
  // specified parameter.
  auto &entryBlock = clone.getBody().front();
  auto paramVal = entryBlock.getArgument(paramIdx);

  // Collect all values that are aliases of the parameter (through
  // casts, stores into allocas, loads from allocas).
  llvm::SmallPtrSet<mlir::Value, 8> paramAliases;
  llvm::SmallVector<mlir::Value, 4> worklist;
  worklist.push_back(paramVal);
  paramAliases.insert(paramVal);

  while (!worklist.empty()) {
    auto val = worklist.pop_back_val();
    for (auto &use : val.getUses()) {
      auto *user = use.getOwner();
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(user)) {
        if (paramAliases.insert(user->getResult(0)).second)
          worklist.push_back(user->getResult(0));
      }
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getValue() == val) {
          auto addr = store.getAddr();
          if (addr.getDefiningOp<cir::AllocaOp>()) {
            if (paramAliases.insert(addr).second)
              worklist.push_back(addr);
          }
        }
      }
      if (auto loadOp = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (paramAliases.count(loadOp.getAddr())) {
          if (paramAliases.insert(loadOp.getResult()).second)
            worklist.push_back(loadOp.getResult());
        }
      }
    }
  }

  // Find operator() calls on the parameter and devirtualize them.
  llvm::SmallVector<cir::CallOp> invokeCallsToReplace;
  llvm::SmallVector<cir::TryCallOp> tryInvokeCallsToReplace;

  clone.walk([&](cir::CallOp call) {
    if (isCallableInvocation(call, placement.family) &&
        call.getNumOperands() > 0 && paramAliases.count(call.getOperand(0)))
      invokeCallsToReplace.push_back(call);
  });
  clone.walk([&](cir::TryCallOp tryCall) {
    if (isCallableInvocation(tryCall, placement.family) &&
        tryCall.getNumOperands() > 0 &&
        paramAliases.count(tryCall.getOperand(0)))
      tryInvokeCallsToReplace.push_back(tryCall);
  });

  // Replace each operator() call with a direct call.
  for (auto invokeCall : invokeCallsToReplace) {
    cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
    builder.setInsertionPoint(invokeCall);

    auto loc = invokeCall.getLoc();

    // Function-pointer payload: skip the lambda 'this' synthesis entirely.
    if (isFreeFunctionCallable(callableOp, invokeCall.getNumOperands())) {
      llvm::SmallVector<mlir::Value> newArgs;
      for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
        newArgs.push_back(invokeCall.getOperand(i));
      if (!ipaArgsMatchCallee(callableOp, newArgs)) {
        ++NumFDRejectedIPAArgTypeMismatch;
        cir::emitOptimizationRemarkMissed(
            invokeCall, "cir-function-devirt",
            cir::OptRejectReason::FdIPAArgTypeMismatch,
            "function devirt (IPA): invoke operands do not match the "
            "specialized callee signature");
        continue;
      }

      cir::CallOp newCall;
      if (invokeCall.getException())
        newCall = builder.createTryCallOp(loc, callableOp, newArgs);
      else
        newCall = builder.createCallOp(loc, callableOp, newArgs);
      invokeCall.replaceAllUsesWith(newCall);
      invokeCall.erase();
      cir::emitOptimizationRemark(
          newCall, "cir-function-devirt",
          appliedIPARemark(placement, /*fnPtrPayload=*/true));
      continue;
    }

    auto callableFnTy = callableOp.getFunctionType();
    auto callableThisTy = callableFnTy.getInput(0);

    auto callableThisPtr = clonePayloadThis(
        builder, loc, invokeCall.getOperand(0), placement, callableThisTy);
    if (!callableThisPtr)
      continue;

    llvm::SmallVector<mlir::Value> newArgs;
    newArgs.push_back(callableThisPtr);
    for (unsigned i = 1, e = invokeCall.getNumOperands(); i < e; ++i)
      newArgs.push_back(invokeCall.getOperand(i));

    if (!ipaArgsMatchCallee(callableOp, newArgs)) {
      ++NumFDRejectedIPAArgTypeMismatch;
      cir::emitOptimizationRemarkMissed(
          invokeCall, "cir-function-devirt",
          cir::OptRejectReason::FdIPAArgTypeMismatch,
          "function devirt (IPA): invoke operands do not match the "
          "specialized callee signature");
      continue;
    }

    cir::CallOp newCall;
    if (invokeCall.getException()) {
      newCall = builder.createTryCallOp(loc, callableOp, newArgs);
      transferSyntheticTryState(invokeCall, newCall);
    } else {
      newCall = builder.createCallOp(loc, callableOp, newArgs);
    }

    invokeCall.replaceAllUsesWith(newCall);
    invokeCall.erase();

    cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                                appliedIPARemark(placement,
                                                 /*fnPtrPayload=*/false));
  }

  for (auto tryInvokeCall : tryInvokeCallsToReplace) {
    cir::CIRBaseBuilderTy builder(*tryInvokeCall.getContext());
    builder.setInsertionPoint(tryInvokeCall);

    auto loc = tryInvokeCall.getLoc();

    // Function-pointer payload: emit a direct call and branch to the normal
    // destination -- same flow as the existing stateless-lambda IPA path.
    if (isFreeFunctionCallable(callableOp, tryInvokeCall.getNumOperands())) {
      llvm::SmallVector<mlir::Value> newArgs;
      for (unsigned i = 1, e = tryInvokeCall.getNumOperands(); i < e; ++i)
        newArgs.push_back(tryInvokeCall.getOperand(i));
      if (!ipaArgsMatchCallee(callableOp, newArgs)) {
        ++NumFDRejectedIPAArgTypeMismatch;
        cir::emitOptimizationRemarkMissed(
            tryInvokeCall, "cir-function-devirt",
            cir::OptRejectReason::FdIPAArgTypeMismatch,
            "function devirt (IPA): invoke operands do not match the "
            "specialized callee signature");
        continue;
      }

      auto newCall = builder.createCallOp(loc, callableOp, newArgs);
      tryInvokeCall.replaceAllUsesWith(newCall);
      auto *normalDest = tryInvokeCall.getNormalDest();
      builder.setInsertionPointAfter(newCall);
      cir::BrOp::create(builder, loc, normalDest);
      tryInvokeCall.erase();
      cir::emitOptimizationRemark(
          newCall, "cir-function-devirt",
          appliedIPARemark(placement, /*fnPtrPayload=*/true));
      continue;
    }

    auto callableFnTy = callableOp.getFunctionType();
    auto callableThisTy = callableFnTy.getInput(0);

    auto callableThisPtr = clonePayloadThis(
        builder, loc, tryInvokeCall.getOperand(0), placement, callableThisTy);
    if (!callableThisPtr)
      continue;

    llvm::SmallVector<mlir::Value> newArgs;
    newArgs.push_back(callableThisPtr);
    for (unsigned i = 1, e = tryInvokeCall.getNumOperands(); i < e; ++i)
      newArgs.push_back(tryInvokeCall.getOperand(i));

    if (!ipaArgsMatchCallee(callableOp, newArgs)) {
      ++NumFDRejectedIPAArgTypeMismatch;
      cir::emitOptimizationRemarkMissed(
          tryInvokeCall, "cir-function-devirt",
          cir::OptRejectReason::FdIPAArgTypeMismatch,
          "function devirt (IPA): invoke operands do not match the "
          "specialized callee signature");
      continue;
    }

    auto newCall = builder.createCallOp(loc, callableOp, newArgs);

    tryInvokeCall.replaceAllUsesWith(newCall);

    auto *normalDest = tryInvokeCall.getNormalDest();
    builder.setInsertionPointAfter(newCall);
    cir::BrOp::create(builder, loc, normalDest);

    tryInvokeCall.erase();

    cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                                appliedIPARemark(placement,
                                                 /*fnPtrPayload=*/false));
  }

  return clone;
}

// Evaluate-only: record an applied intra devirtualization without mutating IR.
// Mirrors the ++NumDevirtIntra + applied remark emitted at the end of a
// successful transform()/transformFunctionRef()/transformAnyInvocable(); the
// remark is anchored on the original invoke op (no rewritten call exists in a
// dry run).
void FunctionDevirtPass::recordIntraDevirtApplied(mlir::Operation *invokeOp,
                                                  llvm::StringRef message) {
  ++NumDevirtIntra;
  cir::emitOptimizationRemark(invokeOp, "cir-function-devirt", message);
}

// Evaluate-only mirror of cloneAndSpecialize's fire/no-fire decision. Keep in
// lock-step with the top of cloneAndSpecialize: it reproduces the clone-cache
// lookup and the per-function / per-module clone-budget caps (including the
// NumClonesRejectedByCap counter + the cap missed remarks) against a simulated
// budget, so -fclangir-opt-evaluate-only reports the same NumIPADevirt as a
// real transform run WITHOUT materializing any clone.
bool FunctionDevirtPass::wouldSpecialize(cir::FuncOp callee, unsigned paramIdx,
                                         CallablePlacement &placement,
                                         cir::CallOp callerCtorCall) {
  std::string cloneName =
      specializationName(callee, paramIdx, placement.callableOp);

  // Already specialized (simulated cache, or a pre-existing real clone) →
  // reused for free, still fires and does not charge the budget.
  if (evalWouldCloneNames.contains(cloneName))
    return true;
  if (symTable->lookup<cir::FuncOp>(cloneName))
    return true;

  llvm::StringRef originalName = callee.getSymName();
  unsigned &perFuncCount = evalClonesPerFunction[originalName];
  if (perFuncCount >= maxClonesPerFunction) {
    ++NumClonesRejectedByCap;
    cir::emitOptimizationRemarkMissed(
        callerCtorCall, "cir-function-devirt",
        cir::OptRejectReason::FdPerFunctionCloneCap,
        "rejected: per-function clone cap exceeded");
    return false;
  }
  if (evalTotalClones >= maxClonesPerModule) {
    ++NumClonesRejectedByCap;
    cir::emitOptimizationRemarkMissed(
        callerCtorCall, "cir-function-devirt",
        cir::OptRejectReason::FdPerModuleCloneCap,
        "rejected: per-module clone cap exceeded");
    return false;
  }

  // Charge the simulated budget for this new specialization.
  evalWouldCloneNames.insert(cloneName);
  ++perFuncCount;
  ++evalTotalClones;
  return true;
}

// Check if a call is a std::function copy or move constructor.
static bool isStdFunctionCopyOrMoveCtor(cir::CallOp call,
                                        mlir::SymbolTable *symTable) {
  auto callee = call.getDirectCallee(*symTable);
  if (!callee)
    return false;
  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (!cxxSpecial)
    return false;
  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial);
  if (!ctorAttr)
    return false;
  if (ctorAttr.getCtorKind() != cir::CtorKind::Copy &&
      ctorAttr.getCtorKind() != cir::CtorKind::Move)
    return false;

  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return false;
  auto parentRecord = methodDecl.getParent();
  return parentRecord.isInStdNamespace() &&
         parentRecord.getName().compare("function") == 0;
}

// Also handle try_call version.
static bool isStdFunctionCopyOrMoveCtor(cir::TryCallOp call,
                                        mlir::SymbolTable *symTable) {
  auto callee = call.getDirectCallee(*symTable);
  if (!callee)
    return false;
  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (!cxxSpecial)
    return false;
  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial);
  if (!ctorAttr)
    return false;
  if (ctorAttr.getCtorKind() != cir::CtorKind::Copy &&
      ctorAttr.getCtorKind() != cir::CtorKind::Move)
    return false;

  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return false;
  auto parentRecord = methodDecl.getParent();
  return parentRecord.isInStdNamespace() &&
         parentRecord.getName().compare("function") == 0;
}

// For a std::function alloca that was copy/move-constructed, find the
// source alloca and trace it to a converting ctor with a known callable.
// Returns true if the source is a known callable, filling outCtorCall
// and outSourceAlloca.
static bool traceStdFunctionCopySource(cir::AllocaOp fnAlloca,
                                       mlir::SymbolTable *symTable,
                                       cir::CallOp &outCtorCall,
                                       cir::AllocaOp &outSourceAlloca) {
  // Look for a copy/move ctor on this alloca.
  for (auto &use : fnAlloca.getResult().getUses()) {
    auto *user = use.getOwner();
    if (use.getOperandNumber() != 0)
      continue;

    if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
      if (isStdFunctionCopyOrMoveCtor(call, symTable) &&
          call.getNumOperands() >= 2) {
        // The source is operand 1.
        auto sourceAlloca = traceToAlloca(call.getOperand(1));
        if (sourceAlloca) {
          outSourceAlloca = sourceAlloca;
          return true;
        }
      }
    }
    if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user)) {
      if (isStdFunctionCopyOrMoveCtor(tryCall, symTable) &&
          tryCall.getNumOperands() >= 2) {
        auto sourceAlloca = traceToAlloca(tryCall.getOperand(1));
        if (sourceAlloca) {
          outSourceAlloca = sourceAlloca;
          return true;
        }
      }
    }
  }
  return false;
}

// Run the interprocedural devirtualization phase.
// For each call site where:
// 1. The argument is a std::function constructed from a known callable
//    (or a copy of one)
// 2. The callee's corresponding parameter is "devirtualizable"
// Clone the callee and specialize it with direct calls.
// One IPA candidate on a widened owning family: the caller builds the object
// from a known callable and hands it to a callee that only invokes it.
//
// The funnel is the intra one, on purpose. Whatever proves a payload placeable
// at a dispatch site in this function proves it placeable at a dispatch site in
// the callee, because the gate requires a trivially-copyable, trivially-
// destructible payload that fits the inline buffer with no over-alignment: such
// a payload is copied or moved into the parameter byte-for-byte, at the same
// offset. Nothing weaker would carry across the call.
void FunctionDevirtPass::runIPAPhase() {
  // Structure to hold IPA devirt targets.
  llvm::SmallVector<IPADevirtTarget> ipaTargets;

  // Helper lambda: analyze one call-like op.
  auto analyzeCallSite = [&](auto callSite) {
    auto callee = callSite.getDirectCallee(*symTable);
    if (!callee)
      return;

    // Skip std::function member calls (ctor/dtor/operator()).
    if (auto call = mlir::dyn_cast<cir::CallOp>(callSite.getOperation())) {
      if (isStdFunctionMemberCall(call))
        return;
    }
    if (auto tryCall =
            mlir::dyn_cast<cir::TryCallOp>(callSite.getOperation())) {
      if (isStdFunctionMemberCall(tryCall))
        return;
    }

    // Check each argument.
    for (unsigned i = 0, e = callSite.getNumOperands(); i < e; ++i) {
      auto arg = callSite.getOperand(i);

      auto fnAlloca = traceToAllocaThroughLoad(arg);
      if (!fnAlloca)
        continue;

      // A widened OWNING family: the payload is inline, so it survives the
      // copy or move into the callee's parameter byte-for-byte -- which is
      // exactly what the existing safety gate (trivially copyable + trivially
      // destructible + fits + no over-alignment) guarantees. The non-owning
      // family is deliberately excluded: its referent address lives in a field
      // the clone would have to load, which is a different proof.
      for (auto family : {ExtraCallableFamily::FollyFunction,
                          ExtraCallableFamily::MoveOnlyFunction}) {
        if (!isFamilyType(fnAlloca.getAllocaType(), family))
          continue;
        // The object's own member calls -- its ctor, dtor, operator() -- are
        // not "handing the callable to a callee that invokes it". Specializing
        // folly::Function::Function on its own payload is nonsense, and the
        // std::function path above filters the same shape out.
        if (isCallableMemberCall(callSite.getOperation(), family))
          break;
        analyzeFamilyIPASite(callSite.getOperation(), callee, i, fnAlloca,
                             family, ipaTargets);
        break;
      }

      if (!isStdFunctionAlloca(fnAlloca))
        continue;

      // Try direct converting ctor first.
      cir::CallOp ctorCall;
      cir::AllocaOp sourceAlloca;
      bool found = false;

      if (hasExactlyOneConvertingCtor(fnAlloca, ctorCall)) {
        found = true;
      } else {
        // The argument alloca might be a copy of another std::function
        // that was constructed from a known callable. Trace through
        // copy/move ctors.
        if (traceStdFunctionCopySource(fnAlloca, symTable, ctorCall,
                                       sourceAlloca)) {
          // Now check the source alloca for a converting ctor.
          if (hasExactlyOneConvertingCtor(sourceAlloca, ctorCall)) {
            found = true;
          }
        }
      }

      if (!found) {
        ++NumFDRejectedNotExactlyOneCtor;
        cir::emitOptimizationRemarkMissed(
            callSite, "cir-function-devirt",
            cir::OptRejectReason::FdIpaNoConvertingCtor,
            "rejected (IPA): no converting ctor found for std::function "
            "argument");
        continue;
      }

      // Check SBO fit.
      if (auto residency = classifySBOResidency(ctorCall);
          residency != SBOResidency::Yes) {
        auto [reason, detail] = sboRejectFor(residency);
        emitMissedRemark(callSite, &NumFDRejectedNotInSBO, reason,
                         "rejected (IPA): " + detail);
        continue;
      }

      // Get the callable's operator().
      auto callableOp = getCallableOperator(ctorCall);
      if (!callableOp) {
        ++NumFDRejectedCalleeNotResolved;
        cir::emitOptimizationRemarkMissed(
            callSite, "cir-function-devirt",
            cir::OptRejectReason::FdCalleeUnresolved,
            "rejected (IPA): could not resolve callable operator()");
        continue;
      }

      // Check if the callee's corresponding parameter is
      // devirtualizable.
      const auto &summary = getOrComputeIPASummary(callee, std::nullopt);
      if (i >= summary.devirtualizableParams.size() ||
          !summary.devirtualizableParams[i]) {
        ++NumFDRejectedParamNotDevirtualizable;
        cir::emitOptimizationRemarkMissed(
            callSite, "cir-function-devirt",
            cir::OptRejectReason::FdParamNotDevirtualizable,
            "rejected (IPA): callee parameter is not devirtualizable");
        continue;
      }

      ipaTargets.push_back(
          {callSite.getOperation(),
           callee,
           i,
           ctorCall,
           {std::nullopt, callableOp,
            isFreeFunctionCallable(callableOp, callSite.getNumOperands()),
            std::nullopt}});
    }
  };

  // Walk all call sites in the module (both CallOp and TryCallOp).
  theModule.walk([&](cir::CallOp callSite) { analyzeCallSite(callSite); });
  theModule.walk([&](cir::TryCallOp callSite) { analyzeCallSite(callSite); });

  // Transform: for each IPA target, clone the callee and redirect
  // the call site.
  //
  // Detection above (analyzeCallSite) already ran unconditionally, bumping the
  // per-reason rejection counters + missed remarks. Evaluate-only
  // (-fclangir-opt-evaluate-only) is a dry run: for each target it still
  // records the applied firing (bump NumIPADevirt + emit the applied remark)
  // via the non-mutating wouldSpecialize() decision, which reproduces
  // cloneAndSpecialize's clone-cache / clone-budget fire-or-reject outcome
  // WITHOUT materializing a clone or redirecting the call site. When
  // evaluateOnly is false this is byte-identical to before.
  for (auto &target : ipaTargets) {
    if (evaluateOnly) {
      if (wouldSpecialize(target.callee, target.paramIdx, target.placement,
                          target.ctorCall)) {
        ++NumIPADevirt;
        cir::emitOptimizationRemark(
            target.callSite, "cir-function-devirt",
            "function devirt: redirected to specialized callee (IPA)");
      }
      continue;
    }

    auto specializedCallee = cloneAndSpecialize(
        target.callee, target.paramIdx, target.placement, target.ctorCall);
    if (!specializedCallee)
      continue;

    // Redirect the call site to the specialized clone.
    if (auto call = mlir::dyn_cast<cir::CallOp>(target.callSite)) {
      call.setCalleeAttr(
          mlir::FlatSymbolRefAttr::get(specializedCallee.getSymNameAttr()));
    } else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(target.callSite)) {
      tryCall.setCalleeAttr(
          mlir::FlatSymbolRefAttr::get(specializedCallee.getSymNameAttr()));
    }

    ++NumIPADevirt;
    cir::emitOptimizationRemark(
        target.callSite, "cir-function-devirt",
        "function devirt: redirected to specialized callee (IPA)");
  }
}

//===----------------------------------------------------------------------===//
// Main pass driver
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Detector for callable families the transform does
// not handle yet (folly::Function, folly::FunctionRef,
// std::move_only_function, unifex's sender vtables).
//
// Everything below is measurement: counters + categorized missed remarks, no
// IR mutation on any path, so it is identical under -fclangir-opt-evaluate-only
// and in a real run. It answers one question per family: how many invocation
// sites WOULD devirtualize if the layout were taught, under the *existing*
// safety gate (trivially copyable + trivially destructible payload resident in
// the inline buffer). That gate is measured, never relaxed.
//===----------------------------------------------------------------------===//

void FunctionDevirtPass::emitMissedRemark(mlir::Operation *op,
                                          llvm::TrackingStatistic *counter,
                                          cir::OptRejectReason reason,
                                          const llvm::Twine &detail) {
  ++(*counter);
  cir::emitOptimizationRemarkMissed(op, "cir-function-devirt", reason, detail);
}

namespace {

using ExtraCallableFamily = FunctionDevirtPass::ExtraCallableFamily;

// The funnel taxonomy for one family: the (reason, counter) pair per bucket.
// `ownsPayload` is false for the non-owning reference family, which has no
// payload and therefore no inline-buffer bucket.
struct FamilyTaxonomy {
  llvm::StringRef name;
  bool ownsPayload;
  cir::OptRejectReason noCtorReason;
  llvm::TrackingStatistic *noCtorCnt;
  cir::OptRejectReason escapedReason;
  llvm::TrackingStatistic *escapedCnt;
  cir::OptRejectReason calleeReason;
  llvm::TrackingStatistic *calleeCnt;
  cir::OptRejectReason notSBOReason;
  llvm::TrackingStatistic *notSBOCnt;
  cir::OptRejectReason ceilingReason;
  llvm::TrackingStatistic *ceilingCnt;
};

FamilyTaxonomy taxonomyFor(ExtraCallableFamily family) {
  switch (family) {
  case ExtraCallableFamily::FollyFunction:
    return {"folly::Function",
            /*ownsPayload=*/true,
            cir::OptRejectReason::FdFollyFunctionNoSingleCtor,
            &NumFDFollyFunctionNoSingleCtor,
            cir::OptRejectReason::FdFollyFunctionEscaped,
            &NumFDFollyFunctionEscaped,
            cir::OptRejectReason::FdFollyFunctionCalleeUnresolved,
            &NumFDFollyFunctionCalleeUnresolved,
            cir::OptRejectReason::FdFollyFunctionPayloadNotSBO,
            &NumFDFollyFunctionPayloadNotSBO,
            cir::OptRejectReason::FdFollyFunctionPayloadSBOResident,
            &NumFDFollyFunctionPayloadSBOResident};
  case ExtraCallableFamily::FollyFunctionRef:
    return {"folly::FunctionRef",
            /*ownsPayload=*/false,
            cir::OptRejectReason::FdFollyFunctionRefNoSingleCtor,
            &NumFDFollyFunctionRefNoSingleCtor,
            cir::OptRejectReason::FdFollyFunctionRefEscaped,
            &NumFDFollyFunctionRefEscaped,
            cir::OptRejectReason::FdFollyFunctionRefCalleeUnresolved,
            &NumFDFollyFunctionRefCalleeUnresolved,
            cir::OptRejectReason::FdFollyFunctionRefTransformable,
            &NumFDFollyFunctionRefTransformable,
            cir::OptRejectReason::FdFollyFunctionRefTransformable,
            &NumFDFollyFunctionRefTransformable};
  case ExtraCallableFamily::MoveOnlyFunction:
    return {"std::move_only_function",
            /*ownsPayload=*/true,
            cir::OptRejectReason::FdMoveOnlyFunctionNoSingleCtor,
            &NumFDMoveOnlyFunctionNoSingleCtor,
            cir::OptRejectReason::FdMoveOnlyFunctionEscaped,
            &NumFDMoveOnlyFunctionEscaped,
            cir::OptRejectReason::FdMoveOnlyFunctionCalleeUnresolved,
            &NumFDMoveOnlyFunctionCalleeUnresolved,
            cir::OptRejectReason::FdMoveOnlyFunctionPayloadNotSBO,
            &NumFDMoveOnlyFunctionPayloadNotSBO,
            cir::OptRejectReason::FdMoveOnlyFunctionPayloadSBOResident,
            &NumFDMoveOnlyFunctionPayloadSBOResident};
  }
  llvm_unreachable("unhandled ExtraCallableFamily");
}

// The type of the callable object itself.
bool isFamilyType(mlir::Type t, ExtraCallableFamily family) {
  switch (family) {
  case ExtraCallableFamily::FollyFunction:
    return cir::isFollyFunctionType(t);
  case ExtraCallableFamily::FollyFunctionRef:
    return cir::isFollyFunctionRefType(t);
  case ExtraCallableFamily::MoveOnlyFunction:
    return cir::isStdMoveOnlyFunctionType(t);
  }
  llvm_unreachable("unhandled ExtraCallableFamily");
}

cir::ASTRecordDeclInterface parentRecordOf(cir::FuncOp callee) {
  auto methodDecl = mlir::dyn_cast_if_present<cir::ASTCXXMethodDeclInterface>(
      callee.getAstAttr());
  if (!methodDecl)
    return {};
  return methodDecl.getParent();
}

bool isFamilyOwnerRecord(cir::ASTRecordDeclInterface rec,
                         ExtraCallableFamily family) {
  switch (family) {
  case ExtraCallableFamily::FollyFunction:
    return rec.getName() == "Function" &&
           cir::isRecordInNamespacePath(rec, {"folly"});
  case ExtraCallableFamily::FollyFunctionRef:
    return rec.getName() == "FunctionRef" &&
           cir::isRecordInNamespacePath(rec, {"folly"});
  case ExtraCallableFamily::MoveOnlyFunction:
    return rec.getName() == "move_only_function" && rec.isInStdNamespace();
  }
  llvm_unreachable("unhandled ExtraCallableFamily");
}

// The record that HOSTS the family's members. folly::Function inherits both
// operator() and the dispatch machinery from its private base
// folly::detail::function::FunctionTraits<Sig>, so an invocation's callee
// parent is that base and its `this` operand arrives via cir.base_class_addr.
bool isFamilyHostRecord(cir::ASTRecordDeclInterface rec,
                        ExtraCallableFamily family) {
  if (isFamilyOwnerRecord(rec, family))
    return true;
  return family == ExtraCallableFamily::FollyFunction &&
         rec.getName() == "FunctionTraits" &&
         cir::isRecordInNamespacePath(rec, {"folly", "detail", "function"});
}

bool isFamilyMember(cir::FuncOp callee, ExtraCallableFamily family) {
  auto rec = parentRecordOf(callee);
  return rec && isFamilyHostRecord(rec, family);
}

bool isFamilyOperatorCall(cir::FuncOp callee, ExtraCallableFamily family) {
  if (!isFamilyMember(callee, family))
    return false;
  auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      callee.getAstAttr());
  if (!funcDecl || !funcDecl.isOverloadedOperator())
    return false;
  return funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Call;
}

// The converting ctor is the only one that stores a known callable. Like the
// llvm::function_ref / absl::AnyInvocable matchers we accept >2 operands: these
// are template constructors and may carry defaulted SFINAE arguments.
bool isFamilyConvertingCtor(cir::FuncOp callee, ExtraCallableFamily family,
                            unsigned numOperands) {
  if (!isFamilyOwnerRecord(parentRecordOf(callee), family))
    return false;
  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (!cxxSpecial)
    return false;
  auto ctorAttr = mlir::dyn_cast<cir::CXXCtorAttr>(cxxSpecial);
  if (!ctorAttr || ctorAttr.getCtorKind() != cir::CtorKind::Custom)
    return false;
  return numOperands >= 2;
}

// operator=/assign/swap rebind the stored callable, so the object's payload is
// no longer pinned by its constructor.
bool isFamilyRebindingCall(cir::FuncOp callee, ExtraCallableFamily family) {
  if (!isFamilyMember(callee, family))
    return false;
  auto cxxSpecial = callee.getCxxSpecialMemberAttr();
  if (cxxSpecial && mlir::isa<cir::CXXAssignAttr>(cxxSpecial))
    return true;
  auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      callee.getAstAttr());
  if (!funcDecl)
    return false;
  if (funcDecl.isOverloadedOperator())
    return funcDecl.getDeclName().getCXXOverloadedOperator() == clang::OO_Equal;
  if (!funcDecl.getDeclName().isIdentifier())
    return false;
  return funcDecl.getName() == "swap" || funcDecl.getName() == "assign";
}

// Every address that denotes the same callable object: the alloca plus the
// value-preserving address ops derived from it (casts, and the base_class_addr
// CIRGen emits to reach folly::Function's FunctionTraits base).
void collectDerivedAddrs(mlir::Value root,
                         llvm::SmallVectorImpl<mlir::Value> &out,
                         unsigned depth = 0) {
  if (depth > 4)
    return;
  out.push_back(root);
  for (auto &use : root.getUses()) {
    mlir::Operation *user = use.getOwner();
    if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp>(user))
      collectDerivedAddrs(user->getResult(0), out, depth + 1);
  }
}

struct FamilyUses {
  llvm::SmallVector<mlir::Operation *> invokes;
  cir::CallOp ctorCall;
  unsigned ctorCount = 0;
  bool rebound = false;
  bool escaped = false;
};

FamilyUses collectFamilyUses(cir::AllocaOp alloca, ExtraCallableFamily family,
                             mlir::SymbolTable *symTable) {
  FamilyUses result;
  llvm::SmallVector<mlir::Value> addrs;
  collectDerivedAddrs(alloca.getResult(), addrs);

  for (mlir::Value addr : addrs) {
    for (auto &use : addr.getUses()) {
      mlir::Operation *user = use.getOwner();

      // Already covered by collectDerivedAddrs, and lifetime markers never
      // escape an address.
      if (mlir::isa<cir::CastOp, cir::BaseClassAddrOp, cir::LifetimeStartOp,
                    cir::LifetimeEndOp>(user))
        continue;

      cir::FuncOp callee;
      if (auto call = mlir::dyn_cast<cir::CallOp>(user))
        callee = call.getDirectCallee(*symTable);
      else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(user))
        callee = tryCall.getDirectCallee(*symTable);

      // Anything that is not a member call on this object (a non-this operand
      // included: the object is being handed to someone else) escapes.
      if (!callee || use.getOperandNumber() != 0 ||
          !isFamilyMember(callee, family)) {
        result.escaped = true;
        continue;
      }

      if (isFamilyOperatorCall(callee, family)) {
        result.invokes.push_back(user);
        continue;
      }
      if (isFamilyRebindingCall(callee, family)) {
        result.rebound = true;
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
        if (isFamilyConvertingCtor(callee, family, call.getNumOperands())) {
          result.ctorCall = call;
          ++result.ctorCount;
        }
      }
      // Other member calls (destructor, operator bool, …) are inert.
    }
  }
  return result;
}

// The inline-buffer field of each owning family.
//   * folly::Function            — `mutable Data data_`, a union whose largest
//                                  member is 6 * sizeof(void*).
//   * std::move_only_function    — `_M_storage` in libstdc++'s _Mofunc_base,
//                                  `__buf_` in libc++.
llvm::ArrayRef<llvm::StringRef>
inlineBufferFieldNames(ExtraCallableFamily family) {
  static const llvm::StringRef follyNames[] = {"data_"};
  static const llvm::StringRef moveOnlyNames[] = {"_M_storage", "__buf_",
                                                  "_M_functor", "__buffer_"};
  switch (family) {
  case ExtraCallableFamily::FollyFunction:
    return follyNames;
  case ExtraCallableFamily::MoveOnlyFunction:
    return moveOnlyNames;
  case ExtraCallableFamily::FollyFunctionRef:
    return {};
  }
  llvm_unreachable("unhandled ExtraCallableFamily");
}

llvm::StringRef appliedRemarkFor(ExtraCallableFamily family) {
  switch (family) {
  case ExtraCallableFamily::FollyFunction:
    return "devirtualized folly::Function call";
  case ExtraCallableFamily::FollyFunctionRef:
    return "devirtualized folly::FunctionRef call";
  case ExtraCallableFamily::MoveOnlyFunction:
    return "devirtualized std::move_only_function call";
  }
  llvm_unreachable("unhandled ExtraCallableFamily");
}

// A payload the wrapper may decide is "empty" and therefore never store.
//
// folly::Function and folly::FunctionRef both open their converting ctor with
//
//   if constexpr (IsNullptrCompatible<Fun>)
//     if (isEmptyFunction(fun)) return;         // object stays EMPTY
//
// and an empty object dispatches to a trampoline that throws
// std::bad_function_call. Whether that branch is taken is a *runtime* property
// of the payload's value, so for any payload the trait accepts we cannot prove
// the stored callable is the one we resolved -- devirtualizing would turn a
// throw into a call. IsNullptrCompatible<T> is `T(nullptr) == nullptr`; the
// conservative structural proxy is "T has a constructor from std::nullptr_t",
// which accepts every closure type and rejects the wrapped-callable payloads
// (std::function, folly::Function, member pointers) that motivate the check.
//
// Plain function pointers are nullptr-compatible too, and are handled before
// this: they only reach the transform via tryGetFunctionPointerCallee, which
// requires the pointer to come from a cir.get_global naming a defined function,
// i.e. provably not null.
bool isNullptrCompatiblePayload(const clang::CXXRecordDecl *payload) {
  for (const auto *ctor : payload->ctors()) {
    if (ctor->isDeleted())
      continue;
    unsigned required = ctor->getMinRequiredArguments();
    if (required > 1 || ctor->getNumParams() == 0)
      continue;
    if (ctor->getParamDecl(0)->getType()->isNullPtrType())
      return true;
  }
  return false;
}

// The wrapper's operator() and the payload's operator() are two different
// declarations, and their signatures agree only up to the conversions the
// wrapper performs for you. folly::Function<short(int)> holding a
// `[](int) -> int` is ordinary, idiomatic code: the trampoline converts the
// argument on the way in and the result on the way out
//
//   static_cast<ReturnType>(std::invoke(fun, static_cast<Args&&>(args)...))
//
// so a direct call has to reproduce those conversions rather than forward the
// operands untouched, which would build a call whose operands do not match its
// callee. This pair answers "which conversions can be reproduced exactly", and
// reproduces them.
//
// Only same-category numeric conversions qualify: int->int and float->float are
// a single CIR cast that means precisely what the wrapper's static_cast means.
// bool is excluded (its conversions are a comparison and a widening, not a
// cast), and so is everything with a representation change the pass would have
// to invent -- int<->float saturation semantics, derived-to-base pointer
// adjustment, or a by-value argument the payload takes by reference.
// float-to-int is excluded on purpose: whether it saturates depends on
// -fno-strict-float-cast-overflow, so there is no single cast that is always
// right. Int-to-float has no such ambiguity.
std::optional<cir::CastKind> numericCastKind(mlir::Type from, mlir::Type to) {
  if (mlir::isa<cir::BoolType>(from) || mlir::isa<cir::BoolType>(to))
    return std::nullopt;
  bool fromInt = mlir::isa<cir::IntType>(from);
  bool toInt = mlir::isa<cir::IntType>(to);
  bool fromFP = mlir::isa<cir::FPTypeInterface>(from);
  bool toFP = mlir::isa<cir::FPTypeInterface>(to);
  if (fromInt && toInt)
    return cir::CastKind::integral;
  if (fromFP && toFP)
    return cir::CastKind::floating;
  if (fromInt && toFP)
    return cir::CastKind::int_to_float;
  return std::nullopt;
}

bool isAdaptableNumeric(mlir::Type from, mlir::Type to) {
  return from == to || numericCastKind(from, to).has_value();
}

mlir::Value adaptNumeric(cir::CIRBaseBuilderTy &builder, mlir::Location loc,
                         mlir::Value value, mlir::Type to) {
  if (value.getType() == to)
    return value;
  return builder.createCast(loc, *numericCastKind(value.getType(), to), value,
                            to);
}

// "(!s32i) -> !s16i vs (!cir.ptr<!s32i>) -> !s32i" -- what the dispatch site
// passes against what the payload declares. Without it the reject only says
// the two disagree, and the next layout worth teaching is invisible.
std::string describeSignatureMismatch(llvm::ArrayRef<cir::FuncOp> callables,
                                      mlir::ValueRange args,
                                      mlir::TypeRange results,
                                      bool freeFunction) {
  std::string text;
  llvm::raw_string_ostream os(text);
  auto printSig = [&](mlir::TypeRange inputs, bool varArg,
                      mlir::TypeRange rets) {
    os << '(';
    llvm::interleaveComma(inputs, os);
    if (varArg)
      os << (inputs.empty() ? "..." : ", ...");
    os << ") -> ";
    if (rets.empty())
      os << "void";
    else
      llvm::interleaveComma(rets, os);
  };

  printSig(args.getTypes(), /*varArg=*/false, results);
  os << " vs ";
  // Every candidate, not just the first: with an overload set the interesting
  // fact is that NONE of them fit.
  llvm::interleave(
      callables, os,
      [&](cir::FuncOp callable) {
        auto fnTy = callable.getFunctionType();
        printSig(fnTy.getInputs().drop_front(freeFunction ? 0 : 1),
                 fnTy.isVarArg(),
                 fnTy.hasVoidReturn() ? mlir::TypeRange()
                                      : mlir::TypeRange(fnTy.getReturnType()));
      },
      " | ");
  return text;
}

bool callableSignatureAdaptable(cir::FuncOp callableOp, mlir::ValueRange args,
                                mlir::TypeRange results, bool freeFunction) {
  auto fnTy = callableOp.getFunctionType();
  unsigned firstArg = freeFunction ? 0 : 1;
  if (fnTy.getNumInputs() != args.size() + firstArg)
    return false;
  if (fnTy.isVarArg())
    return false;
  for (auto [i, arg] : llvm::enumerate(args))
    if (!isAdaptableNumeric(arg.getType(), fnTy.getInput(i + firstArg)))
      return false;
  // A wrapper whose signature returns void discards whatever the payload
  // returns -- folly::Function<void()> over a value-returning lambda is
  // ordinary -- so the direct call simply leaves the result unused.
  if (results.empty())
    return true;
  return results.size() == 1 && !fnTy.hasVoidReturn() &&
         isAdaptableNumeric(fnTy.getReturnType(), results[0]);
}

} // namespace

// THE payload gate. Both the intra rewrite and IPA hold exactly this proof --
// which is the point: a past miscompile came from a payload that was not where
// the pass assumed, so there is one place that decides, and widening coverage
// means teaching it a layout rather than letting a caller settle for less.
bool FunctionDevirtPass::proveFamilyPlacement(
    ExtraCallableFamily family, cir::AllocaOp alloca, cir::CallOp ctorCall,
    CallablePlacement &out,
    llvm::function_ref<void(llvm::TrackingStatistic *, cir::OptRejectReason,
                            const llvm::Twine &)>
        reject) {
  const FamilyTaxonomy tax = taxonomyFor(family);
  out.family = family;

  // A plain function-pointer payload has no record and needs no `this`: the
  // resolved symbol IS the callee. It is in-situ in every owning family we
  // teach (8 bytes, trivially copyable, nothrow-movable) and provably non-null,
  // because tryGetFunctionPointerCallee only resolves a cir.get_global naming a
  // defined function.
  out.freeFunction =
      static_cast<bool>(tryGetFunctionPointerCallee(ctorCall, symTable));
  const clang::CXXRecordDecl *payload = getCallableCXXRecord(ctorCall);

  if (tax.ownsPayload && !out.freeFunction) {
    // The EXISTING safety gate (trivially copyable + trivially destructible +
    // fits the inline buffer) against this family's buffer, plus the alignment
    // condition the owning family itself imposes: a payload that is more
    // aligned than the buffer is heap-allocated no matter how well it fits, so
    // "fits" alone would be the wrong gate to hand the transform. Nothing here
    // relaxes the existing gate; an unknown buffer size or alignment counts as
    // not resident.
    auto ownerTy = mlir::dyn_cast<cir::RecordType>(alloca.getAllocaType());
    const clang::CXXRecordDecl *owner =
        ownerTy ? recordDeclFromCirRecordType(ownerTy) : nullptr;
    std::optional<unsigned> bufSize, bufAlign;
    if (owner) {
      bufSize =
          findInlineBufferSize(owner, inlineBufferFieldNames(family), *astCtx);
      bufAlign =
          findInlineBufferAlign(owner, inlineBufferFieldNames(family), *astCtx);
    }

    bool trivial = payload && payload->hasTrivialCopyConstructor() &&
                   payload->hasTrivialDestructor();
    unsigned payloadSize =
        payload
            ? astCtx->getTypeSizeInChars(astCtx->getCanonicalTagType(payload))
                  .getQuantity()
            : 0;
    unsigned payloadAlign =
        payload
            ? astCtx->getTypeAlignInChars(astCtx->getCanonicalTagType(payload))
                  .getQuantity()
            : 0;
    if (!trivial || !bufSize || !bufAlign || payloadSize > *bufSize ||
        payloadAlign > *bufAlign) {
      reject(tax.notSBOCnt, tax.notSBOReason,
             tax.name + " invocation: payload is not provably inline-buffer "
                        "resident (trivially copyable + trivially "
                        "destructible + fits + no over-alignment)");
      return false;
    }

    // Where in the object that buffer sits -- the rewrite needs the address,
    // not just the size.
    out.bufferOffset =
        owner ? findInlineBufferOffset(owner, inlineBufferFieldNames(family),
                                       *astCtx)
              : std::nullopt;
    if (!out.bufferOffset) {
      reject(tax.ceilingCnt, tax.ceilingReason,
             tax.name + " invocation: the inline buffer holding the payload "
                        "could not be located in the object's layout");
      return false;
    }
  }

  if (payload && isNullptrCompatiblePayload(payload)) {
    reject(tax.ceilingCnt, tax.ceilingReason,
           tax.name + " invocation: payload is nullptr-compatible, so the "
                      "wrapper may have been left empty and the call may be "
                      "a throw rather than a dispatch");
    return false;
  }
  return true;
}

void FunctionDevirtPass::analyzeExtraCallableFamily(
    ExtraCallableFamily family, cir::AllocaOp alloca,
    llvm::SmallVectorImpl<ExtraCallableTarget> &targets) {
  FamilyUses uses = collectFamilyUses(alloca, family, symTable);

  // No dispatch through this object (constructed/destroyed, or only passed
  // along): there is no call site to devirtualize, so it is not a missed
  // opportunity and must not enter the funnel.
  if (uses.invokes.empty())
    return;

  const FamilyTaxonomy tax = taxonomyFor(family);

  // Every reject below is charged to EVERY invocation site of this object, so
  // the funnel's unit is the same as NumDevirtIntra's.
  auto chargeAll = [&](llvm::TrackingStatistic *counter,
                       cir::OptRejectReason reason, const llvm::Twine &detail) {
    std::string text = detail.str();
    for (mlir::Operation *invoke : uses.invokes)
      emitMissedRemark(invoke, counter, reason, text);
  };

  if (uses.ctorCount != 1 || uses.rebound) {
    chargeAll(tax.noCtorCnt, tax.noCtorReason,
              tax.name + " invocation: object lacks exactly one converting "
                         "ctor (or is rebound by assignment/swap)");
    return;
  }
  if (uses.escaped) {
    chargeAll(tax.escapedCnt, tax.escapedReason,
              tax.name + " invocation: object escapes the analysis");
    return;
  }

  // The whole overload set, not one pick: which operator() a dispatch site
  // calls depends on that site's argument types.
  llvm::SmallVector<cir::FuncOp> callables;
  collectCallableOperators(uses.ctorCall, callables);
  if (callables.empty()) {
    chargeAll(tax.calleeCnt, tax.calleeReason,
              tax.name + " invocation: could not resolve the callable's "
                         "operator()");
    return;
  }

  // The payload gate, shared with IPA. Everything after it is per-site.
  CallablePlacement placement;
  if (!proveFamilyPlacement(family, alloca, uses.ctorCall, placement,
                            chargeAll))
    return;
  const bool freeFunction = placement.freeFunction;
  std::optional<unsigned> bufferOffset = placement.bufferOffset;

  // Per-site placement: pick the overload this site actually calls, and for a
  // non-owning family require the referent to dominate.
  ExtraCallableTarget target{family, alloca, uses.ctorCall, freeFunction,
                             bufferOffset};
  for (mlir::Operation *invoke : uses.invokes) {
    mlir::ValueRange args = llvm::drop_begin(invoke->getOperands());
    mlir::TypeRange results = invoke->getResultTypes();
    cir::FuncOp callableOp;
    for (cir::FuncOp candidate : callables) {
      if (callableSignatureAdaptable(candidate, args, results, freeFunction)) {
        callableOp = candidate;
        break;
      }
    }
    if (!callableOp) {
      emitMissedRemark(
          invoke, tax.ceilingCnt, tax.ceilingReason,
          tax.name +
              " invocation: no operator() of the payload takes what the "
              "dispatch site passes, up to a numeric conversion: " +
              describeSignatureMismatch(callables, args, results,
                                        freeFunction));
      continue;
    }
    if (!tax.ownsPayload &&
        !functionRefWouldDominate(uses.ctorCall.getOperand(1), invoke)) {
      emitMissedRemark(invoke, tax.ceilingCnt, tax.ceilingReason,
                       tax.name + " invocation: the referent does not dominate "
                                  "the dispatch site");
      continue;
    }
    target.invokes.push_back({invoke, callableOp});
  }

  if (!target.invokes.empty())
    targets.push_back(std::move(target));
}

void FunctionDevirtPass::analyzeExtraCallableFamilies(
    mlir::Operation *root,
    llvm::SmallVectorImpl<ExtraCallableTarget> &targets) {
  root->walk([&](cir::AllocaOp alloca) {
    for (auto family : {ExtraCallableFamily::FollyFunction,
                        ExtraCallableFamily::FollyFunctionRef,
                        ExtraCallableFamily::MoveOnlyFunction}) {
      if (isFamilyType(alloca.getAllocaType(), family)) {
        analyzeExtraCallableFamily(family, alloca, targets);
        return;
      }
    }
  });
}

void FunctionDevirtPass::analyzeFamilyIPASite(
    mlir::Operation *callSite, cir::FuncOp callee, unsigned paramIdx,
    cir::AllocaOp fnAlloca, ExtraCallableFamily family,
    llvm::SmallVectorImpl<IPADevirtTarget> &ipaTargets) {
  FamilyUses uses = collectFamilyUses(fnAlloca, family, symTable);
  if (uses.ctorCount != 1 || uses.rebound || !uses.ctorCall)
    return;

  // The overload set is resolved without a visible dispatch site here -- the
  // site is inside the callee -- so decline one rather than guess which member
  // the callee calls.
  cir::FuncOp callableOp = getCallableOperator(uses.ctorCall);
  if (!callableOp)
    return;

  // The SAME gate the intra rewrite uses. It is what makes the parameter safe:
  // a trivially-copyable, trivially-destructible payload that fits the inline
  // buffer with no over-alignment is copied or moved into the callee's
  // parameter byte-for-byte, at the same offset. Nothing weaker carries across
  // a call. Rejects are silent here: the object's own dispatch sites, if any,
  // are charged by the intra funnel, and a parameter-passing site is not one
  // of them.
  CallablePlacement placement;
  auto silent = [](llvm::TrackingStatistic *, cir::OptRejectReason,
                   const llvm::Twine &) {};
  if (!proveFamilyPlacement(family, fnAlloca, uses.ctorCall, placement, silent))
    return;
  placement.callableOp = callableOp;

  const auto &summary = getOrComputeIPASummary(callee, family);
  if (paramIdx >= summary.devirtualizableParams.size() ||
      !summary.devirtualizableParams[paramIdx]) {
    emitMissedRemark(callSite, &NumFDRejectedParamNotDevirtualizable,
                     cir::OptRejectReason::FdParamNotDevirtualizable,
                     "rejected (IPA): callee parameter is not devirtualizable");
    return;
  }

  ipaTargets.push_back({callSite, callee, paramIdx, uses.ctorCall, placement});
}

// The payload's `this`: for an owning family the inline buffer inside the
// object (the payload was placement-new'd at its start), for a non-owning one
// the referent address the converting ctor was handed. Returns null when the
// family's callable needs no `this` at all (function-pointer payload).
mlir::Value FunctionDevirtPass::buildPayloadThis(cir::CIRBaseBuilderTy &builder,
                                                 mlir::Operation *invokeOp,
                                                 ExtraCallableTarget &target,
                                                 cir::FuncOp callableOp) {
  if (target.freeFunction)
    return {};

  auto loc = invokeOp->getLoc();
  auto callableThisTy = callableOp.getFunctionType().getInput(0);

  if (!target.bufferOffset) {
    // Non-owning: the ctor's second operand is the referent's address. Hoist
    // its alloca if that is what it takes to dominate -- behavior-neutral,
    // since a non-owning wrapper never destroys the referent. The analysis
    // admitted this site only after functionRefWouldDominate agreed the hoist
    // would work, so a failure here means the two disagreed: skip the site
    // rather than build a call that does not dominate its operand.
    mlir::Value referent = target.ctorCall.getOperand(1);
    if (!ensureCallablePtrDominates(referent, invokeOp))
      return {};
    return builder.createBitcast(loc, referent, callableThisTy);
  }

  // Owning: start from the object itself rather than the invocation's `this`,
  // which for folly::Function is a cir.base_class_addr of the private
  // FunctionTraits base and so is typed against the base, not the object whose
  // layout the offset is relative to. The alloca dominates every invocation of
  // the object it holds, by construction of the use walk that found them.
  mlir::Value objPtr = target.alloca.getResult();
  if (*target.bufferOffset != 0) {
    auto byteTy = cir::IntType::get(builder.getContext(), 8, /*isSigned=*/true);
    auto bytePtrTy = cir::PointerType::get(builder.getContext(), byteTy);
    mlir::Value bytes = builder.createBitcast(loc, objPtr, bytePtrTy);
    mlir::Value offset = builder.getSignedInt(loc, *target.bufferOffset, 64);
    objPtr = builder.createPtrStride(loc, bytes, offset);
  }
  return builder.createBitcast(loc, objPtr, callableThisTy);
}

namespace {

// The operand list for the direct call: the payload's `this` (unless the
// callable is a free function) followed by the dispatch site's arguments, each
// converted to what the payload's operator() declares -- reproducing the
// conversion the wrapper's trampoline performs on the way in.
llvm::SmallVector<mlir::Value>
buildAdaptedArgs(cir::CIRBaseBuilderTy &builder, mlir::Location loc,
                 mlir::Value payloadThis, mlir::Operation *invokeOp,
                 cir::FuncOp callableOp, bool freeFunction) {
  llvm::SmallVector<mlir::Value> args;
  unsigned firstArg = 0;
  if (!freeFunction) {
    args.push_back(payloadThis);
    firstArg = 1;
  }
  auto fnTy = callableOp.getFunctionType();
  for (auto [i, arg] :
       llvm::enumerate(llvm::drop_begin(invokeOp->getOperands())))
    args.push_back(
        adaptNumeric(builder, loc, arg, fnTy.getInput(i + firstArg)));
  return args;
}

// Hand the dispatch site's users the direct call's result, converted back to
// the type the wrapper's signature promised them -- the conversion on the way
// out. Leaves the builder's insertion point after whatever it created.
void replaceInvokeResult(cir::CIRBaseBuilderTy &builder, mlir::Location loc,
                         mlir::Operation *invokeOp, cir::CallOp newCall) {
  builder.setInsertionPointAfter(newCall);
  // A void-returning dispatch site has no result to hand over -- and the
  // payload it called may well have returned one, which the wrapper discarded
  // and so does the direct call.
  if (invokeOp->getNumResults() != 1)
    return;
  mlir::Value result = adaptNumeric(builder, loc, newCall->getResult(0),
                                    invokeOp->getResult(0).getType());
  invokeOp->getResult(0).replaceAllUsesWith(result);
  if (auto *def = result.getDefiningOp())
    builder.setInsertionPointAfter(def);
}

} // namespace

void FunctionDevirtPass::transformExtraCallable(cir::CallOp invokeCall,
                                                ExtraCallableTarget &target,
                                                cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);
  auto loc = invokeCall.getLoc();

  mlir::Value payloadThis;
  if (!target.freeFunction) {
    payloadThis = buildPayloadThis(builder, invokeCall, target, callableOp);
    if (!payloadThis)
      return;
  }
  auto newArgs = buildAdaptedArgs(builder, loc, payloadThis, invokeCall,
                                  callableOp, target.freeFunction);

  cir::CallOp newCall;
  if (invokeCall.getException()) {
    newCall = builder.createTryCallOp(loc, callableOp, newArgs);
    transferSyntheticTryState(invokeCall, newCall);
  } else {
    newCall = builder.createCallOp(loc, callableOp, newArgs);
  }

  replaceInvokeResult(builder, loc, invokeCall, newCall);
  invokeCall.erase();

  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              appliedRemarkFor(target.family));
}

void FunctionDevirtPass::transformExtraCallable(cir::TryCallOp invokeCall,
                                                ExtraCallableTarget &target,
                                                cir::FuncOp callableOp) {
  cir::CIRBaseBuilderTy builder(*invokeCall.getContext());
  builder.setInsertionPoint(invokeCall);
  auto loc = invokeCall.getLoc();

  mlir::Value payloadThis;
  if (!target.freeFunction) {
    payloadThis = buildPayloadThis(builder, invokeCall, target, callableOp);
    if (!payloadThis)
      return;
  }
  auto newArgs = buildAdaptedArgs(builder, loc, payloadThis, invokeCall,
                                  callableOp, target.freeFunction);

  // Same shape as the std::function try_call path: the payload's operator() is
  // called directly and control falls through to the normal destination.
  auto newCall = builder.createCallOp(loc, callableOp, newArgs);
  auto *normalDest = invokeCall.getNormalDest();
  replaceInvokeResult(builder, loc, invokeCall, newCall);
  cir::BrOp::create(builder, loc, normalDest);
  invokeCall.erase();

  ++NumDevirtIntra;
  cir::emitOptimizationRemark(newCall, "cir-function-devirt",
                              appliedRemarkFor(target.family));
}

namespace {

// A member of unifex::detail::vtable_entry<CPO, Sig> named `method`.
bool isUnifexVtableEntryMember(cir::FuncOp callee, llvm::StringRef method) {
  auto rec = parentRecordOf(callee);
  if (!rec || rec.getName() != "vtable_entry" ||
      !cir::isRecordInNamespacePath(rec, {"unifex", "detail"}))
    return false;
  auto funcDecl = mlir::dyn_cast_if_present<cir::ASTFunctionDeclInterface>(
      callee.getAstAttr());
  return funcDecl && funcDecl.getDeclName().isIdentifier() &&
         funcDecl.getName() == method;
}

// Where does the vtable this entry is read out of come from, as seen from
// *this* function?
//
//   StaticGlobal — the address traces to a constant global (the `static
//                  constexpr vtable v` that indirect_vtable_holder::create<T>()
//                  points at), or to a slot with a single store from one. The
//                  erased type is known here.
//   Parameter    — it traces to a function parameter. This is the dominant
//                  shape in practice: unifex reaches an entry through two
//                  accessor wrappers (`vtable<CPOs...>::get<CPO>()` then
//                  `vtable_entry<CPO,Sig>::get()`), and in both the object is
//                  the `this` parameter. Nothing about the layout is unknown —
//                  the vtable is simply one or two frames up, so resolving it
//                  needs a caller-side (IPA) walk or prior inlining.
//   Unknown      — anything else (opaque member load, rebound slot, ...).
enum class UnifexVtableOrigin { StaticGlobal, Parameter, Unknown };

UnifexVtableOrigin classifyUnifexVtableOrigin(mlir::Value entryAddr) {
  for (unsigned hops = 0; entryAddr && hops < 8; ++hops) {
    if (entryAddr.getDefiningOp<cir::GetGlobalOp>())
      return UnifexVtableOrigin::StaticGlobal;
    mlir::Operation *def = entryAddr.getDefiningOp();
    if (!def) {
      auto blockArg = mlir::dyn_cast<mlir::BlockArgument>(entryAddr);
      return blockArg && blockArg.getOwner()->isEntryBlock() &&
                     mlir::isa_and_present<cir::FuncOp>(
                         blockArg.getOwner()->getParentOp())
                 ? UnifexVtableOrigin::Parameter
                 : UnifexVtableOrigin::Unknown;
    }
    if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::BaseClassAddrOp>(def)) {
      entryAddr = def->getOperand(0);
      continue;
    }
    if (auto load = mlir::dyn_cast<cir::LoadOp>(def)) {
      mlir::Value slot = load.getAddr();
      cir::StoreOp uniqueStore;
      for (auto &use : slot.getUses()) {
        auto store = mlir::dyn_cast<cir::StoreOp>(use.getOwner());
        if (!store || store.getAddr() != slot)
          continue;
        if (uniqueStore)
          return UnifexVtableOrigin::Unknown; // rebound: not one known vtable.
        uniqueStore = store;
      }
      if (!uniqueStore)
        return UnifexVtableOrigin::Unknown;
      entryAddr = uniqueStore.getValue();
      continue;
    }
    return UnifexVtableOrigin::Unknown;
  }
  return UnifexVtableOrigin::Unknown;
}

} // namespace

void FunctionDevirtPass::measureUnifexVtableDispatch(mlir::Operation *root) {
  auto measure = [&](mlir::Operation *op, cir::FuncOp callee,
                     mlir::Value thisArg) {
    if (!callee)
      return;

    // create() is a constexpr *construction* site: it materializes one
    // vtable_entry per erased type. It is not a dispatch site and cannot be
    // devirtualized, so it is reported as analysis, never as a reject. (The
    // census's create() count is therefore not a devirt ceiling; get() is.)
    if (isUnifexVtableEntryMember(callee, "create")) {
      ++NumFDUnifexVtableEntryCreate;
      cir::emitOptimizationRemarkAnalysis(
          op, "cir-function-devirt",
          "unifex vtable_entry::create(): type-erasure construction site, not "
          "a dispatch site");
      return;
    }

    if (!isUnifexVtableEntryMember(callee, "get"))
      return;

    switch (thisArg ? classifyUnifexVtableOrigin(thisArg)
                    : UnifexVtableOrigin::Unknown) {
    case UnifexVtableOrigin::StaticGlobal:
      emitMissedRemark(op, &NumFDUnifexVtableEntryStatic,
                       cir::OptRejectReason::FdUnifexVtableEntryStatic,
                       "unifex vtable_entry::get(): vtable is statically "
                       "known; the indirect call through the returned pointer "
                       "is resolvable but not taught to the transform yet");
      break;
    case UnifexVtableOrigin::Parameter:
      emitMissedRemark(op, &NumFDUnifexVtableEntryParam,
                       cir::OptRejectReason::FdUnifexVtableEntryParam,
                       "unifex vtable_entry::get(): vtable arrives as a "
                       "parameter — the dispatch sits behind unifex's accessor "
                       "wrappers, so reaching the erased type needs a "
                       "caller-side walk, not a payload layout");
      break;
    case UnifexVtableOrigin::Unknown:
      emitMissedRemark(op, &NumFDUnifexVtableEntryDynamic,
                       cir::OptRejectReason::FdUnifexVtableEntryDynamic,
                       "unifex vtable_entry::get(): vtable pointer origin is "
                       "unknown in this function");
      break;
    }
  };

  root->walk([&](mlir::Operation *op) {
    if (auto call = mlir::dyn_cast<cir::CallOp>(op))
      measure(op, call.getDirectCallee(*symTable),
              call.getNumOperands() > 0 ? call.getOperand(0) : mlir::Value());
    else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(op))
      measure(op, tryCall.getDirectCallee(*symTable),
              tryCall.getNumOperands() > 0 ? tryCall.getOperand(0)
                                           : mlir::Value());
  });
}

void FunctionDevirtPass::runOnOperation() {
  assert(astCtx && "Missing ASTContext");

  mlir::Operation *op = getOperation();
  if (mlir::isa<mlir::ModuleOp>(op))
    theModule = mlir::cast<mlir::ModuleOp>(op);

  mlir::SymbolTable symTableStorage(theModule);
  symTable = &symTableStorage;

  //--- Phase 0: The callable families beyond std::function.
  //    Analysis only here -- counters and missed remarks, no IR mutation --
  //    and it runs BEFORE any transform so the numbers are identical under
  //    -fclangir-opt-evaluate-only and in a real run. The sites that clear the
  //    funnel are rewritten in Phase 3 below. unifex has no transform: its
  //    dispatch is parameter-sourced, which is a caller-side problem rather
  //    than a payload layout, so it is measured and left alone.
  llvm::SmallVector<ExtraCallableTarget> extraCallableTargets;
  analyzeExtraCallableFamilies(op, extraCallableTargets);
  measureUnifexVtableDispatch(op);

  //--- Phase 1: Collect all std::function, function_ref, and AnyInvocable
  //    allocas. ---

  llvm::SmallVector<cir::AllocaOp> fnAllocas;
  llvm::SmallVector<cir::AllocaOp> funcRefAllocas;
  llvm::SmallVector<cir::AllocaOp> anyInvocableAllocas;
  op->walk([&](cir::AllocaOp alloca) {
    if (isStdFunctionAlloca(alloca))
      fnAllocas.push_back(alloca);
    else if (isFunctionRefAlloca(alloca))
      funcRefAllocas.push_back(alloca);
    else if (isAnyInvocableAlloca(alloca))
      anyInvocableAllocas.push_back(alloca);
  });

  //--- Phase 2a: std::function devirt targets. ---

  struct DevirtTarget {
    cir::AllocaOp fnAlloca;
    cir::CallOp ctorCall;
    cir::FuncOp callableOp;
    llvm::SmallVector<cir::CallOp> invokeCalls;
    llvm::SmallVector<cir::TryCallOp> tryInvokeCalls;
  };
  llvm::SmallVector<DevirtTarget> targets;

  for (auto fnAlloca : fnAllocas) {
    cir::CallOp ctorCall;
    if (!hasExactlyOneConvertingCtor(fnAlloca, ctorCall)) {
      ++NumFDRejectedNotExactlyOneCtor;
      cir::emitOptimizationRemarkMissed(
          fnAlloca, "cir-function-devirt",
          cir::OptRejectReason::FdNotExactlyOneCtor,
          "rejected: std::function alloca lacks exactly one converting ctor "
          "(or has assignment/swap)");
      continue;
    }

    if (auto residency = classifySBOResidency(ctorCall);
        residency != SBOResidency::Yes) {
      auto [reason, detail] = sboRejectFor(residency);
      emitMissedRemark(fnAlloca, &NumFDRejectedNotInSBO, reason,
                       "rejected: " + detail);
      continue;
    }

    if (hasEscaped(fnAlloca)) {
      // hasEscaped already emitted a more specific remark and bumped the
      // appropriate per-reason rejection counter.
      continue;
    }

    auto callableOp = getCallableOperator(ctorCall);
    if (!callableOp) {
      ++NumFDRejectedCalleeNotResolved;
      cir::emitOptimizationRemarkMissed(
          fnAlloca, "cir-function-devirt",
          cir::OptRejectReason::FdCalleeUnresolved,
          "rejected: could not resolve callable operator()");
      continue;
    }

    DevirtTarget target{fnAlloca, ctorCall, callableOp, {}, {}};
    // The direct call passes the invoke's operands unchanged, so they must
    // already have the callable's parameter types: std::function<long(int)>
    // may hold a lambda taking `long`, which std::function's invoker converts.
    auto argsMatch = [&](mlir::Operation *invoke) {
      llvm::SmallVector<mlir::Value> args;
      bool freeFn =
          isFreeFunctionCallable(callableOp, invoke->getNumOperands());
      if (!freeFn)
        args.push_back(fnAlloca.getResult());
      for (unsigned i = 1, e = invoke->getNumOperands(); i < e; ++i)
        args.push_back(invoke->getOperand(i));
      auto fnTy = callableOp.getFunctionType();
      if (fnTy.isVarArg() || args.size() != fnTy.getNumInputs())
        return false;
      for (unsigned i = freeFn ? 0 : 1; i < args.size(); ++i)
        if (args[i].getType() != fnTy.getInput(i))
          return false;
      if (invoke->getNumResults() != fnTy.getReturnTypes().size())
        return false;
      for (auto [r, t] :
           llvm::zip(invoke->getResultTypes(), fnTy.getReturnTypes()))
        if (r != t)
          return false;
      return true;
    };
    auto rejectMismatch = [&](mlir::Operation *invoke) {
      ++NumFDRejectedIPAArgTypeMismatch;
      cir::emitOptimizationRemarkMissed(
          invoke, "cir-function-devirt",
          cir::OptRejectReason::FdIPAArgTypeMismatch,
          "rejected: invoke operands do not match the callable's signature");
    };
    for (auto &use : fnAlloca.getResult().getUses()) {
      if (use.getOperandNumber() != 0)
        continue;
      if (auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner())) {
        if (isStdFunctionInvocation(call)) {
          if (argsMatch(call))
            target.invokeCalls.push_back(call);
          else
            rejectMismatch(call);
        }
      } else if (auto tryCall =
                     mlir::dyn_cast<cir::TryCallOp>(use.getOwner())) {
        if (isStdFunctionInvocation(tryCall)) {
          if (argsMatch(tryCall))
            target.tryInvokeCalls.push_back(tryCall);
          else
            rejectMismatch(tryCall);
        }
      }
    }

    if (!target.invokeCalls.empty() || !target.tryInvokeCalls.empty())
      targets.push_back(std::move(target));
  }

  //--- Phase 2b: function_ref devirt targets. ---

  struct FuncRefDevirtTarget {
    cir::AllocaOp fnAlloca;
    cir::CallOp ctorCall;
    cir::FuncOp callableOp;
    llvm::SmallVector<cir::CallOp> invokeCalls;
    llvm::SmallVector<cir::TryCallOp> tryInvokeCalls;
  };
  llvm::SmallVector<FuncRefDevirtTarget> funcRefTargets;

  for (auto fnAlloca : funcRefAllocas) {
    // These three reject paths used to drop the site
    // silently -- no counter, no remark -- so llvm::function_ref contributed
    // nothing to the opportunity data and its "0 fires" reading was unmeasured
    // rather than measured. They are charged per alloca, matching the
    // std::function loop's unit.
    cir::CallOp ctorCall;
    if (!hasExactlyOneConvertingCtorFunctionRef(fnAlloca, ctorCall)) {
      emitMissedRemark(fnAlloca, &NumFDLlvmFunctionRefNoSingleCtor,
                       cir::OptRejectReason::FdLlvmFunctionRefNoSingleCtor,
                       "rejected: llvm::function_ref alloca lacks exactly one "
                       "converting ctor");
      continue;
    }

    // No SBO check needed for function_ref (it's non-owning).

    if (hasEscapedFunctionRef(fnAlloca)) {
      emitMissedRemark(fnAlloca, &NumFDLlvmFunctionRefEscaped,
                       cir::OptRejectReason::FdLlvmFunctionRefEscaped,
                       "rejected: llvm::function_ref alloca escapes");
      continue;
    }

    // Get the callable's operator() for lambdas/functors.
    auto callableOp = getCallableOperator(ctorCall);
    if (!callableOp) {
      emitMissedRemark(fnAlloca, &NumFDLlvmFunctionRefCalleeUnresolved,
                       cir::OptRejectReason::FdLlvmFunctionRefCalleeUnresolved,
                       "rejected: could not resolve the referent's operator()");
      continue;
    }

    FuncRefDevirtTarget target{fnAlloca, ctorCall, callableOp, {}, {}};
    for (auto &use : fnAlloca.getResult().getUses()) {
      if (use.getOperandNumber() != 0)
        continue;
      if (auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner())) {
        if (isFunctionRefInvocation(call))
          target.invokeCalls.push_back(call);
      } else if (auto tryCall =
                     mlir::dyn_cast<cir::TryCallOp>(use.getOwner())) {
        if (isFunctionRefInvocation(tryCall))
          target.tryInvokeCalls.push_back(tryCall);
      }
    }

    if (!target.invokeCalls.empty() || !target.tryInvokeCalls.empty())
      funcRefTargets.push_back(std::move(target));
  }

  //--- Phase 2c: absl::AnyInvocable devirt targets. ---

  struct AnyInvocableDevirtTarget {
    cir::AllocaOp fnAlloca;
    cir::CallOp ctorCall;
    cir::FuncOp callableOp;
    llvm::SmallVector<cir::CallOp> invokeCalls;
    llvm::SmallVector<cir::TryCallOp> tryInvokeCalls;
  };
  llvm::SmallVector<AnyInvocableDevirtTarget> anyInvocableTargets;

  for (auto fnAlloca : anyInvocableAllocas) {
    // As in the function_ref loop above, these reject paths
    // used to be silent.
    cir::CallOp ctorCall;
    if (!hasExactlyOneConvertingCtorAnyInvocable(fnAlloca, ctorCall)) {
      emitMissedRemark(fnAlloca, &NumFDAnyInvocableNoSingleCtor,
                       cir::OptRejectReason::FdAnyInvocableNoSingleCtor,
                       "rejected: absl::AnyInvocable alloca lacks exactly one "
                       "converting ctor");
      continue;
    }

    // AnyInvocable is owning like std::function. Check SBO fit.
    if (auto residency = classifySBOResidency(ctorCall);
        residency != SBOResidency::Yes) {
      llvm::StringRef detail = sboRejectFor(residency).second;
      emitMissedRemark(fnAlloca, &NumFDAnyInvocableNotInSBO,
                       cir::OptRejectReason::FdAnyInvocableNotInSBO,
                       "rejected: absl::AnyInvocable payload -- " + detail);
      continue;
    }

    if (hasEscapedAnyInvocable(fnAlloca)) {
      emitMissedRemark(fnAlloca, &NumFDAnyInvocableEscaped,
                       cir::OptRejectReason::FdAnyInvocableEscaped,
                       "rejected: absl::AnyInvocable alloca escapes");
      continue;
    }

    auto callableOp = getCallableOperator(ctorCall);
    if (!callableOp) {
      emitMissedRemark(fnAlloca, &NumFDAnyInvocableCalleeUnresolved,
                       cir::OptRejectReason::FdAnyInvocableCalleeUnresolved,
                       "rejected: could not resolve the payload's operator()");
      continue;
    }

    AnyInvocableDevirtTarget target{fnAlloca, ctorCall, callableOp, {}, {}};
    for (auto &use : fnAlloca.getResult().getUses()) {
      if (use.getOperandNumber() != 0)
        continue;
      if (auto call = mlir::dyn_cast<cir::CallOp>(use.getOwner())) {
        if (isAnyInvocableInvocation(call))
          target.invokeCalls.push_back(call);
      } else if (auto tryCall =
                     mlir::dyn_cast<cir::TryCallOp>(use.getOwner())) {
        if (isAnyInvocableInvocation(tryCall))
          target.tryInvokeCalls.push_back(tryCall);
      }
    }

    if (!target.invokeCalls.empty() || !target.tryInvokeCalls.empty())
      anyInvocableTargets.push_back(std::move(target));
  }

  //--- Phase 3: Transform. ---
  //
  // Detection/classification (Phases 1-2 above) already ran unconditionally,
  // bumping the per-reason rejection counters and emitting the missed remarks.
  // Here, evaluate-only (-fclangir-opt-evaluate-only) is a dry run: for every
  // firing it still records the *applied* signal (bump NumDevirtIntra + emit
  // the applied remark, via recordIntraDevirtApplied on the original invoke op)
  // so the would-fire count matches a real transform run exactly, but it skips
  // the IR mutation. When evaluateOnly is false this is byte-identical to
  // before: transform() itself bumps the counter and emits the applied remark
  // at the end (on the newly-created direct call).

  for (auto &target : targets) {
    for (auto invokeCall : target.invokeCalls) {
      if (evaluateOnly)
        recordIntraDevirtApplied(
            invokeCall,
            isFreeFunctionCallable(target.callableOp,
                                   invokeCall.getNumOperands())
                ? "devirtualized std::function call (function pointer payload)"
                : "devirtualized std::function call");
      else
        transform(invokeCall, target.fnAlloca, target.callableOp);
    }
    for (auto tryInvokeCall : target.tryInvokeCalls) {
      if (evaluateOnly)
        recordIntraDevirtApplied(
            tryInvokeCall,
            isFreeFunctionCallable(target.callableOp,
                                   tryInvokeCall.getNumOperands())
                ? "devirtualized std::function call (function pointer payload)"
                : "devirtualized std::function call");
      else
        transform(tryInvokeCall, target.fnAlloca, target.callableOp);
    }
  }

  for (auto &target : funcRefTargets) {
    // function_ref devirt only fires when the callable pointer dominates the
    // invoke (possibly after a behavior-neutral alloca hoist). In evaluate-only
    // we gate the would-fire on the non-mutating predicate so the count matches
    // the transform run (which bails in transformFunctionRef otherwise).
    for (auto invokeCall : target.invokeCalls) {
      if (evaluateOnly) {
        if (functionRefWouldDominate(target.ctorCall.getOperand(1), invokeCall))
          recordIntraDevirtApplied(invokeCall,
                                   "devirtualized llvm::function_ref call");
      } else
        transformFunctionRef(invokeCall, target.fnAlloca, target.ctorCall,
                             target.callableOp);
    }
    for (auto tryInvokeCall : target.tryInvokeCalls) {
      if (evaluateOnly) {
        if (functionRefWouldDominate(target.ctorCall.getOperand(1),
                                     tryInvokeCall))
          recordIntraDevirtApplied(tryInvokeCall,
                                   "devirtualized llvm::function_ref call");
      } else
        transformFunctionRef(tryInvokeCall, target.fnAlloca, target.ctorCall,
                             target.callableOp);
    }
  }

  for (auto &target : anyInvocableTargets) {
    for (auto invokeCall : target.invokeCalls) {
      if (evaluateOnly)
        recordIntraDevirtApplied(invokeCall,
                                 "devirtualized absl::AnyInvocable call");
      else
        transformAnyInvocable(invokeCall, target.fnAlloca, target.callableOp);
    }
    for (auto tryInvokeCall : target.tryInvokeCalls) {
      if (evaluateOnly)
        recordIntraDevirtApplied(tryInvokeCall,
                                 "devirtualized absl::AnyInvocable call");
      else
        transformAnyInvocable(tryInvokeCall, target.fnAlloca,
                              target.callableOp);
    }
  }

  // The widened families. Their funnel already ran in Phase
  // 0; what is left is the rewrite, so evaluate-only records the same firing
  // without touching IR, exactly as the loops above do.
  for (auto &target : extraCallableTargets) {
    for (auto &site : target.invokes) {
      if (evaluateOnly) {
        recordIntraDevirtApplied(site.invoke, appliedRemarkFor(target.family));
        continue;
      }
      if (auto call = mlir::dyn_cast<cir::CallOp>(site.invoke))
        transformExtraCallable(call, target, site.callableOp);
      else if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(site.invoke))
        transformExtraCallable(tryCall, target, site.callableOp);
    }
  }

  //--- Phase 4: Interprocedural devirtualization (if enabled). ---

  if (enableIPA)
    runIPAPhase();
}

void FunctionDevirtPass::setASTContext(clang::ASTContext *astCtx) {
  this->astCtx = astCtx;
}

std::unique_ptr<Pass> mlir::createFunctionDevirtPass() {
  auto pass = std::make_unique<FunctionDevirtPass>();
  return std::move(pass);
}

std::unique_ptr<Pass>
mlir::createFunctionDevirtPass(clang::ASTContext *astCtx) {
  auto pass = std::make_unique<FunctionDevirtPass>();
  pass->setASTContext(astCtx);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createFunctionDevirtPass(clang::ASTContext *astCtx,
                                                     bool ipa) {
  auto pass = std::make_unique<FunctionDevirtPass>();
  pass->setASTContext(astCtx);
  pass->setEnableIPA(ipa);
  return std::move(pass);
}

std::unique_ptr<Pass>
mlir::createFunctionDevirtPass(clang::ASTContext *astCtx, bool ipa,
                               unsigned maxClonesPerFunction,
                               unsigned maxClonesPerModule) {
  auto pass = std::make_unique<FunctionDevirtPass>();
  pass->setASTContext(astCtx);
  pass->setEnableIPA(ipa);
  pass->setMaxClonesPerFunction(maxClonesPerFunction);
  pass->setMaxClonesPerModule(maxClonesPerModule);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createFunctionDevirtPass(
    clang::ASTContext *astCtx, bool ipa, unsigned maxClonesPerFunction,
    unsigned maxClonesPerModule, bool emitMissedRemarks) {
  auto pass = std::make_unique<FunctionDevirtPass>();
  pass->setASTContext(astCtx);
  pass->setEnableIPA(ipa);
  pass->setMaxClonesPerFunction(maxClonesPerFunction);
  pass->setMaxClonesPerModule(maxClonesPerModule);
  pass->setEmitMissedRemarks(emitMissedRemarks);
  return std::move(pass);
}

std::unique_ptr<Pass> mlir::createFunctionDevirtPass(
    clang::ASTContext *astCtx, bool ipa, unsigned maxClonesPerFunction,
    unsigned maxClonesPerModule, bool emitMissedRemarks, bool evaluateOnly) {
  auto pass = std::make_unique<FunctionDevirtPass>();
  pass->setASTContext(astCtx);
  pass->setEnableIPA(ipa);
  pass->setMaxClonesPerFunction(maxClonesPerFunction);
  pass->setMaxClonesPerModule(maxClonesPerModule);
  pass->setEmitMissedRemarks(emitMissedRemarks);
  pass->setEvaluateOnly(evaluateOnly);
  return std::move(pass);
}

// -fclangir-opt-evaluate-only aggregate contributor.
// Applied sums intra- and interprocedural devirtualizations. Some counters are
// coarser than the OptRejectReason enum (e.g. NumFDRejectedCalleeShape lumps
// several callee-shape reasons); each is mapped to a representative reason so
// the category is derived consistently.
void cir::collectFunctionDevirtAggregate(
    llvm::SmallVectorImpl<cir::OptPassAggregate> &out) {
  cir::OptPassAggregate agg;
  agg.pass = "cir-function-devirt";
  agg.applied = NumDevirtIntra.getValue() + NumIPADevirt.getValue();
  cir::addOptReject(agg, NumClonesRejectedByCap,
                    cir::OptRejectReason::FdPerFunctionCloneCap);
  cir::addOptReject(agg, NumFDRejectedAllocaArgNonZeroOperand,
                    cir::OptRejectReason::FdAllocaArgNonZeroOperand);
  cir::addOptReject(agg, NumFDRejectedAllocaUnknownThisCall,
                    cir::OptRejectReason::FdAllocaUnknownThisCall);
  cir::addOptReject(agg, NumFDRejectedLoadConsumed,
                    cir::OptRejectReason::FdLoadConsumed);
  cir::addOptReject(agg, NumFDRejectedCastUse,
                    cir::OptRejectReason::FdCastNonMemberCall);
  cir::addOptReject(agg, NumFDRejectedUnhandledUse,
                    cir::OptRejectReason::FdUnhandledAllocaUse);
  cir::addOptReject(agg, NumFDRejectedNotExactlyOneCtor,
                    cir::OptRejectReason::FdNotExactlyOneCtor);
  cir::addOptReject(agg, NumFDRejectedNotInSBO,
                    cir::OptRejectReason::FdNotInSBO);
  cir::addOptReject(agg, NumFDRejectedCalleeNotResolved,
                    cir::OptRejectReason::FdCalleeUnresolved);
  cir::addOptReject(agg, NumFDRejectedIPAArgTypeMismatch,
                    cir::OptRejectReason::FdIPAArgTypeMismatch);
  cir::addOptReject(agg, NumFDRejectedParamArgNonZeroOperand,
                    cir::OptRejectReason::FdParamArgNonZeroOperand);
  cir::addOptReject(agg, NumFDRejectedParamUnknownThisCall,
                    cir::OptRejectReason::FdParamUnknownThisCall);
  cir::addOptReject(agg, NumFDRejectedParamStored,
                    cir::OptRejectReason::FdParamStoredNonAlloca);
  cir::addOptReject(agg, NumFDRejectedParamReturned,
                    cir::OptRejectReason::FdParamReturned);
  cir::addOptReject(agg, NumFDRejectedParamUnhandled,
                    cir::OptRejectReason::FdParamUnhandledUse);
  cir::addOptReject(agg, NumFDRejectedCalleeShape,
                    cir::OptRejectReason::FdCalleeDeclaration);
  cir::addOptReject(agg, NumFDRejectedParamNotDevirtualizable,
                    cir::OptRejectReason::FdParamNotDevirtualizable);
  // The callable-family detector. Every counter below is paired 1:1 with a
  // missed remark (see FunctionDevirtPass::emitMissedRemark), so the aggregate
  // and per-site layers agree site-for-site. NumFDUnifexVtableEntryCreate is
  // deliberately absent: create() is a construction site reported as analysis,
  // not a reject.
  cir::addOptReject(agg, NumFDFollyFunctionNoSingleCtor,
                    cir::OptRejectReason::FdFollyFunctionNoSingleCtor);
  cir::addOptReject(agg, NumFDFollyFunctionEscaped,
                    cir::OptRejectReason::FdFollyFunctionEscaped);
  cir::addOptReject(agg, NumFDFollyFunctionCalleeUnresolved,
                    cir::OptRejectReason::FdFollyFunctionCalleeUnresolved);
  cir::addOptReject(agg, NumFDFollyFunctionPayloadNotSBO,
                    cir::OptRejectReason::FdFollyFunctionPayloadNotSBO);
  cir::addOptReject(agg, NumFDFollyFunctionPayloadSBOResident,
                    cir::OptRejectReason::FdFollyFunctionPayloadSBOResident);
  cir::addOptReject(agg, NumFDFollyFunctionRefNoSingleCtor,
                    cir::OptRejectReason::FdFollyFunctionRefNoSingleCtor);
  cir::addOptReject(agg, NumFDFollyFunctionRefEscaped,
                    cir::OptRejectReason::FdFollyFunctionRefEscaped);
  cir::addOptReject(agg, NumFDFollyFunctionRefCalleeUnresolved,
                    cir::OptRejectReason::FdFollyFunctionRefCalleeUnresolved);
  cir::addOptReject(agg, NumFDFollyFunctionRefTransformable,
                    cir::OptRejectReason::FdFollyFunctionRefTransformable);
  cir::addOptReject(agg, NumFDMoveOnlyFunctionNoSingleCtor,
                    cir::OptRejectReason::FdMoveOnlyFunctionNoSingleCtor);
  cir::addOptReject(agg, NumFDMoveOnlyFunctionEscaped,
                    cir::OptRejectReason::FdMoveOnlyFunctionEscaped);
  cir::addOptReject(agg, NumFDMoveOnlyFunctionCalleeUnresolved,
                    cir::OptRejectReason::FdMoveOnlyFunctionCalleeUnresolved);
  cir::addOptReject(agg, NumFDMoveOnlyFunctionPayloadNotSBO,
                    cir::OptRejectReason::FdMoveOnlyFunctionPayloadNotSBO);
  cir::addOptReject(agg, NumFDMoveOnlyFunctionPayloadSBOResident,
                    cir::OptRejectReason::FdMoveOnlyFunctionPayloadSBOResident);
  cir::addOptReject(agg, NumFDUnifexVtableEntryStatic,
                    cir::OptRejectReason::FdUnifexVtableEntryStatic);
  cir::addOptReject(agg, NumFDUnifexVtableEntryParam,
                    cir::OptRejectReason::FdUnifexVtableEntryParam);
  cir::addOptReject(agg, NumFDUnifexVtableEntryDynamic,
                    cir::OptRejectReason::FdUnifexVtableEntryDynamic);
  cir::addOptReject(agg, NumFDLlvmFunctionRefNoSingleCtor,
                    cir::OptRejectReason::FdLlvmFunctionRefNoSingleCtor);
  cir::addOptReject(agg, NumFDLlvmFunctionRefEscaped,
                    cir::OptRejectReason::FdLlvmFunctionRefEscaped);
  cir::addOptReject(agg, NumFDLlvmFunctionRefCalleeUnresolved,
                    cir::OptRejectReason::FdLlvmFunctionRefCalleeUnresolved);
  cir::addOptReject(agg, NumFDAnyInvocableNoSingleCtor,
                    cir::OptRejectReason::FdAnyInvocableNoSingleCtor);
  cir::addOptReject(agg, NumFDAnyInvocableEscaped,
                    cir::OptRejectReason::FdAnyInvocableEscaped);
  cir::addOptReject(agg, NumFDAnyInvocableCalleeUnresolved,
                    cir::OptRejectReason::FdAnyInvocableCalleeUnresolved);
  cir::addOptReject(agg, NumFDAnyInvocableNotInSBO,
                    cir::OptRejectReason::FdAnyInvocableNotInSBO);
  out.push_back(std::move(agg));
}
