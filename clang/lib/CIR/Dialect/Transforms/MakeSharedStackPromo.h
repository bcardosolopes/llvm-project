//===- MakeSharedStackPromo.h - promote make_shared to stack alloca
//--------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_MAKESHAREDSTACKPROMO_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_MAKESHAREDSTACKPROMO_H

#include "PassDetail.h"
#include "PointsToAnalysis.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/RecordLayout.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/SmallVector.h"

namespace mlir {
#define GEN_PASS_DEF_MAKESHAREDSTACKPROMO
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

using namespace cir;
using namespace mlir;

// Fully-classified promotion of a single make_shared call site. Produced by the
// pure detect step (classifyPromotion) and consumed by the pure transform step
// (applyPromotion). Splitting detect from transform is what lets
// -fclangir-opt-evaluate-only run the real matcher (counters + applied/missed
// remarks) without mutating IR.
struct MakeSharedPromotionPlan {
  cir::CallOp call;
  mlir::Value sharedPtrAlloca;
  cir::StoreOp resultStore; // by-value result store to erase, or null (sret)
  mlir::Type managedObjType;
  // The arguments make_shared passes to T's constructor, each a reference.
  llvm::SmallVector<mlir::Value, 4> ctorArgs;
  // T's alignment in bytes, from the AST.
  uint64_t alignment = 0;
};

// Stack use. A promoted object lives in its function's frame for the whole
// call, as a local variable would. The pass keeps that bounded the way a
// local is: at most max-promotion-size bytes promoted per function, none in a
// function that may run again while a call of it is active (mayRecurse), and
// none where LLVM keeps the slot (-O0, optnone, an accessor that is not
// inlined). A deep chain of distinct functions that each promote takes the
// stack that a chain of functions with a local of that size would, the
// precedent LLVM's heap-to-stack promotion in the Attributor accepts.
struct MakeSharedStackPromoPass
    : public mlir::impl::MakeSharedStackPromoBase<MakeSharedStackPromoPass> {
protected:
  mlir::ModuleOp theModule;
  mlir::SymbolTable *symTable = nullptr;

  // Evaluate-only (analysis-only / dry-run) mode: run the full detection and
  // classification (counters + applied/missed remarks) but skip every
  // IR-mutating step (the stack promotion itself). Set by
  // -fclangir-opt-evaluate-only.
  bool evaluateOnly = false;

public:
  MakeSharedStackPromoPass() = default;

  void setEvaluateOnly(bool value) { evaluateOnly = value; }

  // Phase 1: Detection
  bool isMakeShared(cir::CallOp call);
  bool isMakeSharedByName(cir::CallOp call);
  bool isMakeSharedByName(cir::FuncOp func);

  // Phase 2: Analysis
  bool isSharedPtrDestructor(cir::CallOp callOp);
  bool isSharedPtrDestructor(cir::FuncOp callee);
  // What a call of a std::shared_ptr member returns about the managed object.
  enum class AccessorKind {
    None,    // not an accessor this pass knows
    Address, // the managed object's address: operator->, operator*, get()
    Value    // a value that does not depend on the control block: bool
  };
  AccessorKind sharedPtrAccessorKind(cir::FuncOp callee);
  bool managedAddressStaysLocal(mlir::Value addr, unsigned depth);
  bool checkUsesAreSafe(mlir::Value val, cir::CallOp makeSharedCall,
                        cir::StoreOp resultStore,
                        llvm::SmallPtrSetImpl<mlir::Value> &visited);
  bool findDestination(cir::CallOp call, mlir::Value &sharedPtrAlloca,
                       cir::StoreOp &resultStore);
  bool canPromote(cir::CallOp call, PointsToAnalysis &pta);
  bool constructionIsModeled(mlir::Type managedObjType,
                             llvm::ArrayRef<mlir::Value> ctorArgs);
  bool mayRecurse(cir::FuncOp func, cir::CallOp candidate,
                  mlir::Value sharedPtrAlloca);
  bool slotWillBeRemoved(mlir::Value addr, unsigned depth);
  bool managedTypeIsModeled(cir::CallOp call, mlir::Value sharedPtrAlloca,
                            cir::StoreOp resultStore);
  // Bytes promoted so far in each function: a function's promoted objects
  // share one max-promotion-size budget.
  llvm::DenseMap<mlir::Operation *, uint64_t> promotedBytes;

  // Phase 2: Transformation
  // Returns the allocation size from the _Znwm call inside the make_shared
  // function body, or 0 if it cannot be determined.
  uint64_t getAllocSizeFromMakeShared(cir::FuncOp makeSharedFunc);

  // Extract the managed type T from a shared_ptr<T> alloca's type.
  mlir::Type getManagedTypeFromSharedPtr(mlir::Value sharedPtrAlloca);

  // Compute the allocation size in bytes for a CIR type.
  uint64_t getTypeAllocSize(mlir::Type type);

  // Pure detect/classify step for a single make_shared call site. Runs every
  // reject check (bumping the matching reject counter + emitting a missed
  // remark) WITHOUT mutating IR; on success bumps NumMSPromoted + emits the
  // applied remark and fills `plan`. Returns true iff the site would be
  // promoted. The applied counter/remark are gated on classification, NOT on
  // whether the transform runs, so evaluate-only reports exactly what a
  // transform run would fire on.
  bool classifyPromotion(cir::CallOp call, MakeSharedPromotionPlan &plan);

  // Pure transform step: perform the stack promotion described by a plan that
  // classifyPromotion already validated. Mutates IR; emits no remarks and bumps
  // no counters.
  void applyPromotion(const MakeSharedPromotionPlan &plan);

  // Check whether the managed type T (or any of its base classes) inherits
  // from a class named "enable_shared_from_this". Such types require that
  // every shared_ptr<T> owns a real control block so that shared_from_this()
  // can return a valid shared_ptr aliased to it. Stack-promoting these types
  // would leave the embedded weak_ptr/control-block uninitialized and
  // produce a runtime crash on the first shared_from_this() call.
  bool managedTypeUsesEnableSharedFromThis(mlir::Type managedObjType);

  // Remove the shared_ptr destructor calls on a promoted shared_ptr. The
  // managed type is trivially destructible, so nothing replaces them.
  void handleDestructorCalls(mlir::Value sharedPtrAlloca);

  void runOnOperation() override final;
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_MAKESHAREDSTACKPROMO_H
