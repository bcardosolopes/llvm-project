//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements machinery for any CIR <-> CIR passes used by clang.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/BuiltinOps.h"
#include "mlir/Pass/PassManager.h"
#include "clang/AST/ASTContext.h"
#include "clang/CIR/Dialect/IR/CIRClassHierarchy.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/ObjectOps.h"
#include "clang/CIR/Passes.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/TimeProfiler.h"

// Off by default: it removes hardening checks, so a build asks for it.
static llvm::cl::opt<bool> clLibcxxRedundantChecks(
    "cir-libcxx-redundant-checks", llvm::cl::init(false),
    llvm::cl::desc("Remove libc++ hardening checks that the compiler proves "
                   "cannot fail"));

static llvm::cl::opt<bool> clRangePrefetch(
    "cir-range-prefetch", llvm::cl::init(false),
    llvm::cl::desc("Prefetch what members of later vector elements point "
                   "to in range-for loops"));

static llvm::cl::opt<bool> clBranchlessBisect(
    "cir-branchless-bisect", llvm::cl::init(false),
    llvm::cl::desc("Search sorted integer ranges with selects, not "
                   "branches"));

static llvm::cl::opt<bool> clMapLookupOpt(
    "cir-map-lookup-opt", llvm::cl::init(false),
    llvm::cl::desc(
        "Fuse dominated map contains/count + at/operator[] lookups"));

// Off by default. LoweringPrepare then reads what it needs to know about the
// target and the language from module attributes, as it would without a
// compiler front end.
static llvm::cl::opt<bool> clASTFreeLoweringPrepare(
    "cir-ast-free-lowering-prepare", llvm::cl::init(false),
    llvm::cl::desc("Run LoweringPrepare without the ASTContext, on module "
                   "attributes written before the CIR-to-CIR passes"));

/// -cir-lower-verify: verify the module after each of the CIR-to-CIR passes
/// and each pass of the lowering, which otherwise run with the verifier off. A
/// pass that leaves invalid IR then fails the compile instead of passing it
/// on. For asserts builds and audit runners; it changes no output.
static llvm::cl::opt<bool> clLowerVerify(
    "cir-lower-verify",
    llvm::cl::desc("Verify the module after each CIR-to-CIR and lowering pass"),
    llvm::cl::init(false), llvm::cl::Hidden);

bool cir::direct::verifyLowering() { return clLowerVerify; }

namespace cir {
mlir::LogicalResult runCIRToCIRPasses(
    mlir::ModuleOp theModule, mlir::MLIRContext &mlirContext,
    clang::ASTContext &astContext, bool enableVerifier, bool enableLifetime,
    llvm::StringRef lifetimeOpts, bool enableCIRSimplify, bool enableCIRMoveOpt,
    bool enableCIRRefcountOpt, bool enableCIRRefcountOptXfuncClone,
    bool enableMakeSharedStackPromo, bool enableDeadMovedFromDtor,
    bool enableIdiomRecognizer, llvm::StringRef idiomRecognizerOpts,
    bool enableLibOpt, llvm::StringRef libOptOpts,
    std::string &passOptParsingFailure, bool enableFunctionDevirt,
    bool enableFunctionDevirtIPA, bool enableVectorReserveOpt,
    bool enableDeadMovedFromDtorIPA,
    unsigned functionDevirtIPAClonesPerFunction,
    unsigned functionDevirtIPAClonesPerModule, bool emitPassRemarks,
    bool optEvaluateOnly, bool enableCIRRefcountOptAgg) {

  llvm::TimeTraceScope scope("CIR To CIR Passes");

  // -mllvm -cir-object-ops: CIRGen emitted cir.obj.init and cir.obj.destroy.
  // The operations are expanded back to CIRGen's plain output right before
  // the first pass that does not understand them. Canonicalize, cir-simplify,
  // move-opt, dead-moved-from-dtor (without its IPA) and refcount-opt
  // (without its cross-function cloning and aggregate phase) do.
  bool objectOps = cir::objectOpsEnabled();
  cir::ObjectLifetimeCheck lifetimeCheck =
      cir::objectLifetimeCheckMode(objectOps);
  bool checkLifetimes = lifetimeCheck == cir::ObjectLifetimeCheck::Report ||
                        lifetimeCheck == cir::ObjectLifetimeCheck::Error;
  cir::ObjectLifetimeBaseline lifetimeBaseline;
  if (checkLifetimes &&
      mlir::failed(cir::verifyObjectLifetimes(
          theModule, "cirgen", lifetimeCheck, &lifetimeBaseline)))
    return mlir::failure();

  // -mllvm -clangir-structured-inline; off by default.
  std::unique_ptr<mlir::Pass> structuredInliner =
      enableCIRSimplify ? mlir::createStructuredInlinerPassFromCommandLine()
                        : nullptr;
  // -mllvm -clangir-loop-opt=<transforms>; off by default.
  std::unique_ptr<mlir::Pass> loopOpt =
      enableCIRSimplify ? mlir::createLoopOptPassFromCommandLine() : nullptr;

  if (clASTFreeLoweringPrepare &&
      mlir::failed(cir::writeLoweringPrepareFacts(theModule, astContext)))
    return mlir::failure();

  mlir::PassManager pm(&mlirContext);
  pm.addPass(mlir::createCIRCanonicalizePass());
  bool objectOpsExpanded = false;
  auto expandObjectOps = [&] {
    if (objectOps && !objectOpsExpanded)
      pm.addPass(mlir::createExpandObjectOpsPass());
    objectOpsExpanded = true;
  };
  if (enableLifetime || enableIdiomRecognizer || enableLibOpt ||
      enableFunctionDevirt || enableFunctionDevirtIPA ||
      enableVectorReserveOpt || enableDeadMovedFromDtorIPA)
    expandObjectOps();

  // First, so the passes after it see the direct calls.
  if (cir::isHierarchyDevirtEnabled() || cir::isHierarchyVFEEnabled())
    pm.addPass(mlir::createHierarchyDevirtPass(cir::isHierarchyDevirtEnabled(),
                                               cir::isHierarchyVFEEnabled(),
                                               cir::hierarchyStatsFile()));

  auto errorHandler = [](const llvm::Twine &) -> mlir::LogicalResult {
    return mlir::LogicalResult::failure();
  };

  // Before any inliner: it reads which operator() the library's search
  // calls.
  if (clBranchlessBisect)
    pm.addPass(mlir::createBranchlessBisectPass());

  if (enableLifetime) {
    auto lifetimePass = mlir::createLifetimeCheckPass(&astContext);
    if (lifetimePass->initializeOptions(lifetimeOpts, errorHandler).failed()) {
      passOptParsingFailure = lifetimeOpts;
      return mlir::failure();
    }
    pm.addPass(std::move(lifetimePass));
  }

  if (enableIdiomRecognizer) {
    auto idiomPass = mlir::createIdiomRecognizerPass(&astContext);
    if (idiomPass->initializeOptions(idiomRecognizerOpts, errorHandler)
            .failed()) {
      passOptParsingFailure = idiomRecognizerOpts;
      return mlir::failure();
    }
    pm.addPass(std::move(idiomPass));
  }

  // The raised std-library layer: stamps the semantic identity of libc++
  // calls (cir.std). The stamps stay on until just before CXXABI lowering,
  // so the passes in between can read them.
  if (auto stdRaise = mlir::createStdRaisePassIfEnabled())
    pm.addPass(std::move(stdRaise));
  if (auto testState = mlir::createTestContainerStatePassIfEnabled())
    pm.addPass(std::move(testState));
  if (auto stdContainers = mlir::createStdContainerOptPassIfEnabled())
    pm.addPass(std::move(stdContainers));

  if (enableLibOpt) {
    auto libOpPass = mlir::createLibOptPass(&astContext);
    if (libOpPass->initializeOptions(libOptOpts, errorHandler).failed()) {
      passOptParsingFailure = libOptOpts;
      return mlir::failure();
    }
    pm.addPass(std::move(libOpPass));
  }

  if (enableFunctionDevirt || enableFunctionDevirtIPA)
    pm.addPass(mlir::createFunctionDevirtPass(
        &astContext, enableFunctionDevirtIPA,
        functionDevirtIPAClonesPerFunction, functionDevirtIPAClonesPerModule,
        emitPassRemarks, optEvaluateOnly));

  if (enableVectorReserveOpt)
    pm.addPass(mlir::createVectorReserveOptPass(&astContext, optEvaluateOnly));

  // Order matters: copy->move introduces the moves whose sources
  // dead-moved-from-dtor then finds dead destructors for.
  if (enableCIRMoveOpt)
    pm.addPass(mlir::createMoveOptPass(&astContext, optEvaluateOnly));

  if (enableDeadMovedFromDtor || enableDeadMovedFromDtorIPA)
    pm.addPass(mlir::createDeadMovedFromDtorPass(
        &astContext, enableDeadMovedFromDtor, enableDeadMovedFromDtorIPA,
        optEvaluateOnly));

  // -fclangir-refcount-opt-agg runs refcount-opt with its aggregate phase.
  if (enableCIRRefcountOptXfuncClone || enableCIRRefcountOptAgg)
    expandObjectOps();
  if (enableCIRRefcountOpt || enableCIRRefcountOptXfuncClone ||
      enableCIRRefcountOptAgg)
    pm.addPass(mlir::createRefcountOptPass(
        &astContext, enableCIRRefcountOptXfuncClone, emitPassRemarks,
        optEvaluateOnly, /*aggregates=*/enableCIRRefcountOptAgg));

  if (enableMakeSharedStackPromo) {
    expandObjectOps();
    pm.addPass(mlir::createMakeSharedStackPromoPass(optEvaluateOnly));
  }

  if (enableCIRSimplify)
    pm.addPass(mlir::createCIRSimplifyPass());

  if (structuredInliner) {
    expandObjectOps();
    pm.addPass(std::move(structuredInliner));
  }

  if (loopOpt) {
    expandObjectOps();
    pm.addPass(std::move(loopOpt));
  }

  expandObjectOps();

  if (auto stdStrip = mlir::createStdStripPassIfEnabled())
    pm.addPass(std::move(stdStrip));

  // Last before ABI lowering, after every pass that classifies library
  // calls by name.
  if (clLibcxxRedundantChecks)
    pm.addPass(mlir::createLibcxxRedundantChecksPass(&astContext));

  if (clMapLookupOpt)
    pm.addPass(mlir::createMapLookupOptPass(&astContext));

  if (clRangePrefetch)
    pm.addPass(mlir::createRangePrefetchPass());

  pm.addPass(mlir::createCXXABILoweringPass());
  pm.addPass(clASTFreeLoweringPrepare
                 ? mlir::createLoweringPreparePass()
                 : mlir::createLoweringPreparePass(&astContext));

  // Inter-pass verification is off unless -cir-lower-verify asks for it. The
  // CIR module is verified once before this pass pipeline runs (in
  // HandleTranslationUnit). Per-pass verification costs ~0.5s per pass due to
  // symbol-table walks, and with 4+ passes in the pipeline, the cumulative
  // cost is significant (~2s).
  pm.enableVerifier(direct::verifyLowering());
  if (checkLifetimes && cir::objectLifetimeCheckAfterEachPass(objectOps))
    cir::addObjectLifetimeInstrumentation(pm, lifetimeCheck, &lifetimeBaseline);
  (void)mlir::applyPassManagerCLOptions(pm);
  return pm.run(theModule);
}

} // namespace cir
