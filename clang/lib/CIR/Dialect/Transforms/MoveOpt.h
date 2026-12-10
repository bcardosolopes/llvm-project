//===- MoveOpt.h - optimize copies to moves -------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_MOVEOPT_H
#define LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_MOVEOPT_H

#include "LiveObjectAnalysis.h"
#include "PassDetail.h"
#include "mlir/Analysis/DataFlowFramework.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"

#include <mutex>

namespace mlir {
#define GEN_PASS_DEF_MOVEOPT
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

using namespace cir;
using namespace mlir;

// Move optimization pass class
struct MoveOptPass : public mlir::impl::MoveOptBase<MoveOptPass> {
protected:
  clang::ASTContext *astCtx = nullptr;
  mlir::ModuleOp theModule;
  mlir::SymbolTable *symTable = nullptr;

  /// Evaluate-only (analysis-only / dry-run) mode: run the full detection and
  /// classification -- points-to/liveness analysis, all STATISTIC counters,
  /// and the applied/missed remarks -- but skip the IR-mutating callee
  /// rewrite. Set by -fclangir-opt-evaluate-only.
  bool evaluateOnly = false;

  //===--------------------------------------------------------------------===//
  // copy->move resolution tables.
  //
  // Record type -> every move constructor / move assignment operator of that
  // record present in the module (definitions and declarations alike). Built
  // once per module by buildMoveFuncTables(); the alternative is a symbol
  // lookup per candidate, which is what the mangled-name path used to do.
  //
  // A record contributes one entry per emitted structor variant: clang emits
  // both the complete (C1) and the base (C2) constructor. getMoveFuncFor()
  // filters candidates by function type -- which is required for the rewrite
  // to be valid IR anyway, and separates C1 from C2 for a class with virtual
  // bases because the base variant carries the extra VTT parameter -- then
  // breaks any remaining tie with the `variant` field on `#cir.cxx_ctor`.
  //===--------------------------------------------------------------------===//
  llvm::DenseMap<mlir::Type, llvm::SmallVector<cir::FuncOp, 1>> moveCtorsByType;
  llvm::DenseMap<mlir::Type, llvm::SmallVector<cir::FuncOp, 1>>
      moveAssignsByType;

  //===--------------------------------------------------------------------===//
  // copy/move equivalence.
  //
  // A move special member is not the copy one: a user-written copy can log,
  // count or register, and a container's copy runs each element's copy. The
  // rewrite is sound only when the two calls behave the same, which
  // provenEquivalent() decides per (copy, move) pair; see MoveOpt.cpp. The
  // collection walk runs functions in parallel, so the cache is guarded. A
  // cloned pass starts with an empty cache.
  //===--------------------------------------------------------------------===//
  enum class EquivKind : uint8_t { None, Identical, ValueMove };
  struct EquivalenceState {
    std::mutex mutex;
    llvm::DenseMap<std::pair<mlir::Operation *, mlir::Operation *>, EquivKind>
        cache;
    llvm::DenseSet<std::pair<mlir::Operation *, mlir::Operation *>> inProgress;
    EquivalenceState() = default;
    EquivalenceState(const EquivalenceState &) {}
    EquivalenceState &operator=(const EquivalenceState &) { return *this; }
  };
  EquivalenceState equivalence;
  EquivKind provenEquivalentLocked(cir::FuncOp copyFunc, cir::FuncOp moveFunc);
  EquivKind bodiesMatch(cir::FuncOp copyFunc, cir::FuncOp moveFunc);
  EquivKind calleesMatch(cir::FuncOp copyCallee, cir::FuncOp moveCallee);

public:
  MoveOptPass() = default;

  /// Whether calling `moveFunc` in place of `copyFunc` cannot change what the
  /// program does once the copied-from object is dead.
  bool provenEquivalent(cir::FuncOp copyFunc, cir::FuncOp moveFunc);

  bool isCopy(cir::CallOp call);
  bool isLastUse(cir::CallOp call, PointsToAnalysis &pta,
                 LiveObjectAnalysis &liveObjects);
  void buildMoveFuncTables();
  /// Move function to rewrite `call`'s callee to, or null if there is none.
  /// Sets `*ambiguous` when the record has several move functions matching the
  /// copy's signature, which is a distinct (and reportable) outcome from
  /// having none.
  cir::FuncOp getMoveFuncFor(cir::CallOp call, bool *ambiguous = nullptr);
  bool sourceIsConst(cir::CallOp call, PointsToAnalysis &pta);
  bool isApplicable(cir::CallOp call, PointsToAnalysis &pta,
                    LiveObjectAnalysis &liveObjects);
  void transform(cir::CallOp call);

  void runOnOperation() override final;
  void setASTContext(clang::ASTContext *astCtx);
  void setEnableCopyToMove(bool v) { enableCopyToMove = v; }
  void setEvaluateOnly(bool v) { evaluateOnly = v; }
};

#endif // LLVM_CLANG_LIB_CIR_DIALECT_TRANSFORMS_MOVEOPT_H
