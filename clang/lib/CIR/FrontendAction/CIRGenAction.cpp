//===--- CIRGenAction.cpp - LLVM Code generation Frontend Action ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/FrontendAction/CIRGenAction.h"
#include "../../CodeGen/BackendConsumer.h"
#include "../../CodeGen/CGCall.h"
#include "../../CodeGen/CoverageMappingGen.h"
#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/Location.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Interfaces/MemorySlotInterfaces.h"
#include "mlir/Parser/Parser.h"
#include "mlir/Pass/PassManager.h"
#include "mlir/Target/LLVMIR/DebugInfoImport.h"
#include "mlir/Transforms/Mem2Reg.h"
#include "clang/Basic/DiagnosticDriver.h"
#include "clang/Basic/DiagnosticFrontend.h"
#include "clang/Basic/LangStandard.h"
#include "clang/CIR/CIRGenerator.h"
#include "clang/CIR/CIRToCIRPasses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/IR/CIRStage.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Dialect/Transforms/OptKnobs.h"
#include "clang/CIR/FrontendAction/ScopeChainMove.h"
#include "clang/CIR/LowerToLLVM.h"
#include "clang/CIR/Passes.h"
#include "clang/CIR/Target/RecordLayoutFacts.h"
#include "clang/CodeGen/BackendUtil.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Sema/Sema.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/Bitcode/BitcodeWriterPass.h"
#include "llvm/Frontend/Debug/Options.h"
#include "llvm/Frontend/Driver/CodeGenOptions.h"
#include "llvm/IR/DebugInfo.h"
#include "llvm/IR/DebugProgramInstruction.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMRemarkStreamer.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Linker/Linker.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Regex.h"
#include "llvm/Support/Signals.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TimeProfiler.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "llvm/Transforms/IPO/ThinLTOBitcodeWriter.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/Transforms/Utils/NameAnonGlobals.h"

using namespace cir;
using namespace clang;

static llvm::cl::opt<bool> ClangIRStructuredMem2Reg(
    "clangir-structured-mem2reg",
    llvm::cl::desc("Promote the locals of the structured ClangIR module to "
                   "SSA values (cir-structured-mem2reg) after the ClangIR "
                   "passes, before a fat object is written and before "
                   "lowering. A compile with debug information beyond line "
                   "tables is left as it is"),
    llvm::cl::init(false), llvm::cl::Hidden);

static llvm::cl::opt<bool> ClangIRDebugInfoFromAllocas(
    "clangir-debug-info-from-allocas",
    llvm::cl::desc("Without -fclangir-debug-info-at-cirgen, the lowering "
                   "builds the variables' debug information from the allocas "
                   "that survive the conversion and promotes the locals only "
                   "after that, as before CIRGen described it by default"),
    llvm::cl::init(false), llvm::cl::Hidden);

static llvm::cl::opt<bool> ClangIRFatObjectsPromoteLocals(
    "cir-fat-objects-promote-locals",
    llvm::cl::desc("With -fclangir-fat-objects, promote the scalar locals of "
                   "the object's ClangIR to SSA values before it is written; "
                   "the compile's own code is unchanged. A compile with "
                   "debug information beyond line tables is left as it is"),
    llvm::cl::init(false), llvm::cl::Hidden);

static llvm::cl::opt<bool> ClangIRFatObjectsSymbolDCE(
    "cir-fat-objects-symbol-dce",
    llvm::cl::desc("With -fclangir-fat-objects, erase from the object's "
                   "ClangIR the local and available_externally definitions "
                   "and the declarations nothing live references "
                   "(cir-symbol-dce without linkonce definitions, which the "
                   "object's symbol table, written from the compile's own "
                   "module, still offers to the linker); the compile's own "
                   "code is unchanged"),
    llvm::cl::init(false), llvm::cl::Hidden);

/// Whether a local of `type` is promoted before CallConvLowering: the types
/// whose values every Android ABI passes and returns as they are, in one
/// register of their own size. Aggregates, vectors, complex numbers,
/// _BitInt and 128-bit integers, half and long double keep their slots,
/// which CallConvLowering coerces arguments and results through.
static bool isPromotedBeforeABI(mlir::Type type) {
  if (mlir::isa<cir::BoolType, cir::PointerType, cir::SingleType,
                cir::DoubleType>(type))
    return true;
  if (auto integer = mlir::dyn_cast<cir::IntType>(type))
    return llvm::is_contained({8u, 16u, 32u, 64u}, integer.getWidth());
  return false;
}

/// Whether `alloca` holds an argument in another representation than the
/// argument's type, as a _BitInt argument is held as a wider integer:
/// CallConvLowering coerces such an argument through the slot.
static bool holdsConvertedArgument(cir::AllocaOp alloca) {
  for (mlir::Operation *user : alloca->getUsers()) {
    auto store = mlir::dyn_cast<cir::StoreOp>(user);
    if (!store || store.getAddr() != alloca.getResult())
      continue;
    mlir::Value value = store.getValue();
    while (auto cast = value.getDefiningOp<cir::CastOp>())
      value = cast.getSrc();
    if (value != store.getValue() && mlir::isa<mlir::BlockArgument>(value))
      return true;
  }
  return false;
}

/// Whether a load of `alloca` reaches, through the loads, casts and pointer
/// strides CallConvLowering's findAlloca walks back through, the address of a
/// memory operation on a value of another type than the promoted ones.
/// CallConvLowering aligns the loads and stores it coerces such a value
/// through by the first alloca that walk reaches; promoting the slot would
/// make the walk reach another, which can be aligned more than the address
/// is.
static bool feedsCoercedAddress(cir::AllocaOp alloca) {
  llvm::SmallVector<mlir::Value> worklist;
  llvm::SmallPtrSet<mlir::Value, 8> seen;
  for (mlir::Operation *user : alloca->getUsers())
    if (auto load = mlir::dyn_cast<cir::LoadOp>(user);
        load && load.getAddr() == alloca.getResult())
      worklist.push_back(load.getResult());
  while (!worklist.empty()) {
    mlir::Value value = worklist.pop_back_val();
    if (!seen.insert(value).second)
      continue;
    for (mlir::OpOperand &use : value.getUses()) {
      mlir::Operation *user = use.getOwner();
      if (auto cast = mlir::dyn_cast<cir::CastOp>(user)) {
        worklist.push_back(cast.getResult());
      } else if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(user)) {
        if (stride.getBase() == value)
          worklist.push_back(stride.getResult());
      } else if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
        if (load.getAddr() != value)
          continue;
        if (!isPromotedBeforeABI(load.getType()))
          return true;
        worklist.push_back(load.getResult());
      } else if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() == value &&
            !isPromotedBeforeABI(store.getValue().getType()))
          return true;
      } else if (mlir::isa<cir::CopyOp>(user)) {
        return true;
      }
    }
  }
  return false;
}

/// Whether `func` has a case label nested in a statement of its case, as in
/// Duff's device. In structured ClangIR the code after such a label can sit
/// in a block with no predecessors, which the switch reaches only once
/// FlattenCFG has run.
static bool hasNestedCaseLabel(cir::FuncOp func) {
  return func
      .walk([](cir::CaseOp caseOp) {
        return mlir::isa<cir::SwitchOp>(caseOp->getParentOp())
                   ? mlir::WalkResult::advance()
                   : mlir::WalkResult::interrupt();
      })
      .wasInterrupted();
}

/// Whether a user of `alloca` sits in a block, other than a region's entry,
/// with no predecessors: before FlattenCFG such a block can be reached from a
/// label the structured form does not show as a predecessor, and mem2reg
/// gives what it finds there the slot's default value.
static bool usedInBlockWithoutPredecessors(cir::AllocaOp alloca) {
  for (mlir::Operation *user : alloca->getUsers()) {
    mlir::Block *block = user->getBlock();
    if (!block->isEntryBlock() && block->hasNoPredecessors())
      return true;
  }
  return false;
}

/// Promotes the scalar locals of `module`'s functions to SSA values (see
/// isPromotedBeforeABI, holdsConvertedArgument, feedsCoercedAddress and
/// usedInBlockWithoutPredecessors). It leaves alone every function with a
/// case label nested in a statement of its case. It leaves alone every
/// function whose arguments or result CallConvLowering converts as
/// _BitInts, and every function with a goto, label, indirect branch, asm
/// goto or block address: until the goto solver runs, a goto's target is not
/// a successor in the function's control flow.
static void promoteScalarLocals(mlir::ModuleOp module) {
  mlir::DataLayout dataLayout(module);
  for (cir::FuncOp func : module.getOps<cir::FuncOp>()) {
    if (func.isDeclaration() || func->hasAttr("cir.bitint_args") ||
        func->hasAttr("cir.ret.bitint"))
      continue;
    bool unstructured =
        func.walk([](mlir::Operation *op) {
              return mlir::isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp,
                               cir::InlineAsmGotoOp, cir::BlockAddressOp>(op)
                         ? mlir::WalkResult::interrupt()
                         : mlir::WalkResult::advance();
            })
            .wasInterrupted();
    if (unstructured || hasNestedCaseLabel(func))
      continue;
    llvm::SmallVector<mlir::PromotableAllocationOpInterface> slots;
    func.walk([&](cir::AllocaOp alloca) {
      if (isPromotedBeforeABI(alloca.getAllocaType()) &&
          !holdsConvertedArgument(alloca) && !feedsCoercedAddress(alloca) &&
          !usedInBlockWithoutPredecessors(alloca))
        slots.push_back(alloca);
    });
    if (slots.empty())
      continue;
    mlir::DominanceInfo dominance(func);
    mlir::OpBuilder builder(&func.getBody().front(),
                            func.getBody().front().begin());
    // A function with nothing to promote reports failure, which is fine.
    (void)mlir::tryToPromoteMemorySlots(slots, builder, dataLayout, dominance,
                                        /*statistics=*/{},
                                        /*followPromotableChains=*/true);
  }
}

static llvm::cl::opt<bool> ClangIRReportBytecodeFallback(
    "clangir-report-bytecode-fallback",
    llvm::cl::desc("Report each CIR attribute or type that a fat object's "
                   "bytecode writes as text holding an expanded record"),
    llvm::cl::init(false));

// The bytecode writer prints an attribute or type that has no encoding of its
// own, and prints every record inside that text in full. Each such text is
// reported once per mnemonic, with its count and size; nothing fails.
static void reportBytecodeFallback(clang::DiagnosticsEngine &diags,
                                   llvm::StringRef bytecode) {
  llvm::MapVector<llvm::StringRef, std::pair<uint64_t, uint64_t>> found;
  size_t pos = 0;
  while ((pos = bytecode.find("!cir.record<", pos)) != llvm::StringRef::npos) {
    size_t start = pos, end = pos;
    while (start > 0 && llvm::isPrint(bytecode[start - 1]))
      --start;
    while (end < bytecode.size() && llvm::isPrint(bytecode[end]))
      ++end;
    llvm::StringRef text = bytecode.slice(start, end);
    llvm::StringRef name = text.take_while([](char c) {
      return llvm::isAlnum(c) || c == '#' || c == '!' || c == '.' || c == '_';
    });
    auto &entry = found[name];
    entry.first += text.size();
    ++entry.second;
    pos = end;
  }
  unsigned id = diags.getCustomDiagID(
      clang::DiagnosticsEngine::Remark,
      "ClangIR fat object writes '%0' as text with an expanded record: %1 "
      "times, %2 bytes");
  for (auto &[name, entry] : found)
    diags.Report(id) << name << std::to_string(entry.second)
                     << std::to_string(entry.first);
}

static std::string sanitizePassOptions(llvm::StringRef O) {
  if (O.empty())
    return "";
  std::string Opts{O};
  // MLIR pass options are space separated, but we use ';' in clang since
  // space aren't well supported, switch it back.
  for (unsigned I = 0, E = Opts.size(); I < E; ++I)
    if (Opts[I] == ';')
      Opts[I] = ' ';
  // If arguments are surrounded with '"', trim them off
  return llvm::StringRef(Opts).trim('"').str();
}

// Read the opportunity report stashed on the MLIR module (as the
// "cir.opportunity_report" StringAttr) by the aggregate evaluate-only path
// (-fclangir-opt-evaluate-only) and/or the per-site
// -fclangir-emit-pass-remarks= embed path. Returns "" when the attr is absent
// (neither path ran).
static std::string takeOpportunityScanReport(mlir::ModuleOp mod) {
  if (!mod)
    return {};
  if (auto attr =
          mod->getAttrOfType<mlir::StringAttr>("cir.opportunity_report"))
    return attr.getValue().str();
  return {};
}

// Embed the opportunity-scan report (if any) into a dedicated section of the
// output object as an @llvm.embedded.object global.
//
// NOTE: the section is currently emitted with embedBufferInModule's default
// flags (SHF_ALLOC for a named data section). It is *meant* to be a non-alloc,
// metadata-only section that is stripped before packaging. Making it non-alloc
// from the compiler side, adding ".cir_opportunity" to the NDK strip lists
// and providing an objcopy-based extractor
// are follow-ups.
static void embedOpportunityScanReport(llvm::Module &M,
                                       llvm::StringRef report) {
  if (report.empty())
    return;
  llvm::embedBufferInModule(M, llvm::MemoryBufferRef(report, "cir.opportunity"),
                            ".cir_opportunity");
}

// Resolve an MLIR location to a source (file, line, col) triple for the
// per-site pass-remark records embedded by -fclangir-emit-pass-remarks=embed.
// Unwraps the common wrapper locations to find the first FileLineColLoc.
// Returns false when no file location is reachable (file/line/col untouched).
static bool resolveFileLineCol(mlir::Location loc, std::string &file,
                               unsigned &line, unsigned &col) {
  if (auto flc = mlir::dyn_cast<mlir::FileLineColLoc>(loc)) {
    file = flc.getFilename().getValue().str();
    line = flc.getLine();
    col = flc.getColumn();
    return true;
  }
  if (auto named = mlir::dyn_cast<mlir::NameLoc>(loc))
    return resolveFileLineCol(named.getChildLoc(), file, line, col);
  if (auto call = mlir::dyn_cast<mlir::CallSiteLoc>(loc))
    return resolveFileLineCol(call.getCallee(), file, line, col);
  if (auto opaque = mlir::dyn_cast<mlir::OpaqueLoc>(loc))
    return resolveFileLineCol(opaque.getFallbackLocation(), file, line, col);
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
    for (mlir::Location sub : fused.getLocations())
      if (resolveFileLineCol(sub, file, line, col))
        return true;
  }
  return false;
}

// Split a CIR missed-remark body into (message, category). Missed remarks carry
// a trailing " [fundamental]" / " [addressable]" marker (see CIRPassRemarks.h);
// strip it and return the category separately. Applied/analysis remarks have no
// marker -> category is empty.
static llvm::StringRef splitRemarkCategory(llvm::StringRef msg,
                                           llvm::StringRef &category) {
  category = "";
  for (llvm::StringRef cat : {"fundamental", "addressable"}) {
    std::string marker = (" [" + cat + "]").str();
    if (msg.ends_with(marker)) {
      category = cat;
      return msg.drop_back(marker.size());
    }
  }
  return msg;
}

namespace {

/// Strip the `personality` attribute from a function when no exception-handling
/// instruction survives in its body.
///
/// CIR-to-LLVM lowering eagerly attaches `personality` to any function that
/// contains a `cir.try` (and the landing-pad lowering also installs a fallback
/// personality). After downstream LLVM optimisations (inliner, simplifycfg,
/// DCE) eliminate every `invoke`/`landingpad`/funclet instruction, the
/// `personality` reference becomes stale: the function is provably non-
/// unwinding, yet the IR still pulls in `__gxx_personality_v0` and signals
/// to consumers that the function may throw. AST CodeGen exhibits the same
/// pattern less often because its EH lowering produces fewer easily-DCE'd
/// `invoke`s. Stripping the stale attribute brings CIR closer to AST-CodeGen
/// parity, removes an unused symbol reference, and avoids confusing downstream
/// passes that gate on `hasPersonalityFn()`.
///
/// Invariant: only strip when the function body contains *no* EH instruction
/// (no `invoke`, `landingpad`, `resume`, or funclet pad). Functions with
/// surviving EH legitimately need the personality and are left untouched.
static bool stripStalePersonality(llvm::Function &F) {
  if (!F.hasPersonalityFn() || F.isDeclaration())
    return false;
  for (const llvm::BasicBlock &BB : F) {
    for (const llvm::Instruction &I : BB) {
      if (llvm::isa<llvm::InvokeInst>(I) ||
          llvm::isa<llvm::LandingPadInst>(I) ||
          llvm::isa<llvm::ResumeInst>(I) ||
          llvm::isa<llvm::CatchSwitchInst>(I) ||
          llvm::isa<llvm::CatchPadInst>(I) ||
          llvm::isa<llvm::CleanupPadInst>(I))
        return false;
    }
  }
  F.setPersonalityFn(nullptr);
  return true;
}

/// Module pass that runs `stripStalePersonality` over every function and, if
/// the resulting `__gxx_personality_v0` (or related personality) declaration
/// has no remaining users, erases the dead declaration.
class CIRStripStalePersonalityPass
    : public llvm::PassInfoMixin<CIRStripStalePersonalityPass> {
public:
  llvm::PreservedAnalyses run(llvm::Module &M, llvm::ModuleAnalysisManager &) {
    llvm::SmallPtrSet<llvm::Constant *, 4> touchedPersonalities;
    bool changed = false;
    for (llvm::Function &F : M) {
      if (!F.hasPersonalityFn() || F.isDeclaration())
        continue;
      llvm::Constant *pers = F.getPersonalityFn();
      if (stripStalePersonality(F)) {
        changed = true;
        touchedPersonalities.insert(pers);
      }
    }
    // Best-effort cleanup of now-unused personality declarations. Strip the
    // ConstantExpr cast (if any) to find the underlying GlobalValue.
    for (llvm::Constant *pers : touchedPersonalities) {
      llvm::Value *stripped = pers->stripPointerCasts();
      if (auto *GV = llvm::dyn_cast<llvm::GlobalValue>(stripped)) {
        if (GV->use_empty() && GV->isDeclaration())
          GV->eraseFromParent();
      }
    }
    return changed ? llvm::PreservedAnalyses::none()
                   : llvm::PreservedAnalyses::all();
  }
};

/// Append a CIR-only PassBuilder callback to `CGO.PassBuilderCallbacks` that
/// runs `CIRStripStalePersonalityPass` at OptimizerLast (i.e. after the LLVM
/// optimisation pipeline has had a chance to eliminate `invoke`s).
static void registerCIRPersonalityCleanup(clang::CodeGenOptions &CGO) {
  CGO.PassBuilderCallbacks.push_back([](llvm::PassBuilder &PB) {
    PB.registerOptimizerLastEPCallback([](llvm::ModulePassManager &MPM,
                                          llvm::OptimizationLevel,
                                          llvm::ThinOrFullLTOPhase) {
      MPM.addPass(CIRStripStalePersonalityPass());
    });
  });
}

} // namespace

namespace cir {

static BackendAction
getBackendActionFromOutputType(CIRGenAction::OutputType Action) {
  switch (Action) {
  case CIRGenAction::OutputType::EmitCIR:
  case CIRGenAction::OutputType::EmitMLIR:
    llvm_unreachable(
        "Unsupported output type for getBackendActionFromOutputType!");
  case CIRGenAction::OutputType::EmitAssembly:
    return BackendAction::Backend_EmitAssembly;
  case CIRGenAction::OutputType::EmitBC:
    return BackendAction::Backend_EmitBC;
  case CIRGenAction::OutputType::EmitLLVM:
    return BackendAction::Backend_EmitLL;
  case CIRGenAction::OutputType::EmitObj:
    return BackendAction::Backend_EmitObj;
  }
  // We should only get here if a non-enum value is passed in
  llvm_unreachable("Unsupported output type!");
}

static std::unique_ptr<llvm::Module> lowerFromCIRToLLVMIR(
    mlir::ModuleOp MLIRModule, llvm::LLVMContext &LLVMCtx,
    bool DisableDebugInfo, bool EnableVerifier, bool RunCallConvLowering = true,
    bool RunMem2RegAfterDebugInfo = false, bool RunMem2RegInLowering = false,
    const std::function<void(llvm::StringRef, llvm::StringRef)>
        &reportProfileReadError = {},
    cir::InlinerOptions Inliner = {}, bool KeepSourceSlots = false) {
  return direct::lowerDirectlyFromCIRToLLVMIR(
      MLIRModule, LLVMCtx, DisableDebugInfo, EnableVerifier,
      RunCallConvLowering, RunMem2RegAfterDebugInfo, RunMem2RegInLowering,
      reportProfileReadError, Inliner, /*startAtConversion=*/false,
      KeepSourceSlots);
}

namespace {

class CIRDiagnosticHandler final : public llvm::DiagnosticHandler {
public:
  CIRDiagnosticHandler(const CodeGenOptions &CGOpts, BackendConsumer *BCon)
      : CodeGenOpts(CGOpts), BackendCon(BCon) {}

  bool handleDiagnostics(const llvm::DiagnosticInfo &DI) override {
    BackendCon->DiagnosticHandlerImpl(DI);
    return true;
  }

  bool isAnalysisRemarkEnabled(llvm::StringRef PassName) const override {
    return CodeGenOpts.OptimizationRemarkAnalysis.patternMatches(PassName);
  }
  bool isMissedOptRemarkEnabled(llvm::StringRef PassName) const override {
    return CodeGenOpts.OptimizationRemarkMissed.patternMatches(PassName);
  }
  bool isPassedOptRemarkEnabled(llvm::StringRef PassName) const override {
    return CodeGenOpts.OptimizationRemark.patternMatches(PassName);
  }

  bool isAnyRemarkEnabled() const override {
    return CodeGenOpts.OptimizationRemarkAnalysis.hasValidPattern() ||
           CodeGenOpts.OptimizationRemarkMissed.hasValidPattern() ||
           CodeGenOpts.OptimizationRemark.hasValidPattern();
  }

private:
  const CodeGenOptions &CodeGenOpts;
  BackendConsumer *BackendCon;
};

/// Custom MLIR diagnostic handler that filters CIR optimization pass remarks
/// based on -Rpass= command line flags.
class CIRPassRemarkHandler : public mlir::SourceMgrDiagnosticHandler {
public:
  CIRPassRemarkHandler(llvm::SourceMgr &srcMgr, mlir::MLIRContext *ctx,
                       DiagnosticsEngine &diags,
                       const CodeGenOptions &codeGenOpts,
                       ClangIREmitPassRemarksKind mode)
      : mlir::SourceMgrDiagnosticHandler(srcMgr, ctx), Diags(diags),
        CodeGenOpts(codeGenOpts), Mode(mode) {
    // Register our custom handler with the MLIR context.
    setHandler([this](mlir::Diagnostic &diag) {
      this->handleCIRDiagnostic(diag);
      return mlir::success();
    });
  }

  /// True if any per-site records were collected for =embed.
  bool hasEmbeddedRecords() const { return !EmbedRecords.empty(); }

  /// Serialize the collected per-site records as a single JSON document for the
  /// `.cir_opportunity` object-file section (empty when nothing was collected).
  /// Schema: {"version":2,"records":[{pass,kind,reason,category,file,line,col,
  /// func,message}, ...]}. `reason` is the blocker text for missed remarks
  /// (null otherwise); `category` is "fundamental"|"addressable"|null; `func`
  /// is the mangled enclosing function (null when unknown) and is the key that
  /// joins these records to the -fstd-lib-stats API census. Version 2 adds
  /// `func`; it is otherwise a superset of version 1.
  std::string takeEmbeddedReport() {
    if (EmbedRecords.empty())
      return {};
    std::string out;
    llvm::raw_string_ostream os(out);
    llvm::json::OStream J(os, /*IndentSize=*/2);
    J.object([&] {
      J.attribute("version", 2);
      J.attributeArray("records", [&] {
        for (const llvm::json::Value &rec : EmbedRecords)
          J.value(rec);
      });
    });
    os << "\n";
    EmbedRecords = llvm::json::Array();
    return os.str();
  }

private:
  void handleCIRDiagnostic(mlir::Diagnostic &diag) {
    // Only filter remarks; let errors and warnings through unchanged.
    if (diag.getSeverity() != mlir::DiagnosticSeverity::Remark) {
      // Emit non-remarks through the default handler.
      emitDiagnostic(diag);
      return;
    }

    // Check if this is a CIR optimization pass remark.
    std::string msgStr = diag.str();
    llvm::StringRef msg = msgStr;
    llvm::StringRef passName;
    llvm::StringRef actualMsg;
    unsigned diagID = diag::remark_fe_backend_optimization_remark;
    bool isCIRRemark = false;

    // Parse the remark format: [CIR-PASS:<pass-name>] <message>
    if (msg.starts_with("[CIR-PASS:")) {
      size_t endBracket = msg.find(']');
      if (endBracket != llvm::StringRef::npos) {
        isCIRRemark = true;
        passName = msg.slice(10, endBracket);
        // The message follows "] "; tolerate a missing space.
        actualMsg = msg.substr(endBracket + 1);
        actualMsg.consume_front(" ");
      }
    } else if (msg.starts_with("[CIR-PASS-MISSED:")) {
      size_t endBracket = msg.find(']');
      if (endBracket != llvm::StringRef::npos) {
        isCIRRemark = true;
        passName = msg.slice(17, endBracket);
        actualMsg = msg.substr(endBracket + 1);
        actualMsg.consume_front(" ");
        diagID = diag::remark_fe_backend_optimization_remark_missed;
      }
    } else if (msg.starts_with("[CIR-PASS-ANALYSIS:")) {
      size_t endBracket = msg.find(']');
      if (endBracket != llvm::StringRef::npos) {
        isCIRRemark = true;
        passName = msg.slice(19, endBracket);
        actualMsg = msg.substr(endBracket + 1);
        actualMsg.consume_front(" ");
        diagID = diag::remark_fe_backend_optimization_remark_analysis;
      }
    }

    // A remark with the CIR prefix but no pass name still takes the CIR route,
    // under a placeholder name, instead of going out with its raw prefix.
    if (isCIRRemark && passName.empty())
      passName = "cir-unknown";

    // If we parsed a CIR pass remark, route it per the emit transport.
    if (isCIRRemark) {
      // =embed: serialize the record into the .cir_opportunity section instead
      // of streaming it. Collect ALL cir-* records (the section is OOM-safe;
      // -Rpass filtering only gates the stderr stream).
      if (Mode == CIR_EmitPassRemarks_Embed) {
        collectEmbeddedRecord(diag, passName, actualMsg, diagID);
        return;
      }

      // =stream (default): apply -Rpass / -Rpass-missed filtering.
      bool shouldEmit = false;
      if (diagID == diag::remark_fe_backend_optimization_remark) {
        shouldEmit = CodeGenOpts.OptimizationRemark.patternMatches(passName);
      } else if (diagID == diag::remark_fe_backend_optimization_remark_missed) {
        shouldEmit =
            CodeGenOpts.OptimizationRemarkMissed.patternMatches(passName);
      } else if (diagID ==
                 diag::remark_fe_backend_optimization_remark_analysis) {
        shouldEmit =
            CodeGenOpts.OptimizationRemarkAnalysis.patternMatches(passName);
      }

      if (shouldEmit) {
        // Convert MLIR location to clang SourceLocation if possible.
        // For now, emit at an invalid location (the MLIR handler will
        // include location info in the message).
        Diags.Report(diagID) << AddFlagValue(passName) << actualMsg.str();
      }
      // If not enabled, silently drop the remark.
      return;
    }

    // Not a CIR pass remark, emit through default handler.
    emitDiagnostic(diag);
  }

  // Build one per-site JSON record for -fclangir-emit-pass-remarks=embed and
  // append it to EmbedRecords. Loc-only (never dumps IR): the location comes
  // from the diagnostic's MLIR location, resolved to file/line/col.
  void collectEmbeddedRecord(mlir::Diagnostic &diag, llvm::StringRef passName,
                             llvm::StringRef actualMsg, unsigned diagID) {
    llvm::StringRef kind =
        diagID == diag::remark_fe_backend_optimization_remark_missed ? "missed"
        : diagID == diag::remark_fe_backend_optimization_remark_analysis
            ? "analysis"
            : "applied";

    llvm::StringRef category;
    llvm::StringRef message = splitRemarkCategory(actualMsg, category);

    // NOTE: json::Value(StringRef) stores the StringRef by *reference*. The
    // pass/message/reason StringRefs point into `diag.str()`'s buffer, which
    // dies when this call returns, so store owned std::strings (T_String).
    llvm::json::Object rec;
    rec["pass"] = passName.str();
    rec["kind"] = kind.str();
    // reason = the blocker text for missed remarks; null for applied/analysis.
    if (kind == "missed")
      rec["reason"] = message.str();
    else
      rec["reason"] = nullptr;
    rec["category"] = category.empty() ? llvm::json::Value(nullptr)
                                       : llvm::json::Value(category.str());

    std::string file;
    unsigned line = 0, col = 0;
    if (resolveFileLineCol(diag.getLocation(), file, line, col)) {
      rec["file"] = file;
      rec["line"] = static_cast<int64_t>(line);
      rec["col"] = static_cast<int64_t>(col);
    } else {
      rec["file"] = nullptr;
      rec["line"] = nullptr;
      rec["col"] = nullptr;
    }
    // The join key. file:line:col alone cannot be crossed with the
    // -fstd-lib-stats API census, which knows callers only by mangled name; the
    // emitter puts the enclosing cir.func's symbol in diagnostic metadata[0]
    // (see cir::attachEnclosingSymbol) precisely so the two datasets meet at
    // function granularity instead of library granularity. Null when the remark
    // came from an op with no symbol ancestor.
    rec["func"] = nullptr;
    for (const mlir::DiagnosticArgument &arg : diag.getMetadata()) {
      if (arg.getKind() ==
          mlir::DiagnosticArgument::DiagnosticArgumentKind::String) {
        rec["func"] = arg.getAsString().str();
        break;
      }
    }
    rec["message"] = message.str();

    EmbedRecords.push_back(std::move(rec));
  }

  DiagnosticsEngine &Diags;
  const CodeGenOptions &CodeGenOpts;
  ClangIREmitPassRemarksKind Mode;
  llvm::json::Array EmbedRecords;
};

static void reportOptRecordError(llvm::Error E, DiagnosticsEngine &Diags,
                                 const CodeGenOptions &CodeGenOpts) {
  llvm::handleAllErrors(
      std::move(E),
      [&](const llvm::LLVMRemarkSetupFileError &E) {
        Diags.Report(diag::err_cannot_open_file)
            << CodeGenOpts.OptRecordFile << E.message();
      },
      [&](const llvm::LLVMRemarkSetupPatternError &E) {
        Diags.Report(diag::err_drv_optimization_remark_pattern)
            << E.message() << CodeGenOpts.OptRecordPasses;
      },
      [&](const llvm::LLVMRemarkSetupFormatError &E) {
        Diags.Report(diag::err_drv_optimization_remark_format)
            << CodeGenOpts.OptRecordFormat;
      });
}

// Multiple paths can emit the same LLVM module flag into the lowered module
// (for example the i386 NumRegisterParameters flag is emitted both by CIR
// lowering and again when profile/coverage instrumentation augments the
// module), which fails verification because module flag identifiers must be
// unique. Drop duplicate flag keys, keeping the first occurrence, before the
// backend runs the verifier.
static void dropDuplicateModuleFlags(llvm::Module &M) {
  if (auto *FlagsMD = M.getModuleFlagsMetadata()) {
    llvm::SmallVector<llvm::MDNode *, 8> UniqueFlags;
    llvm::SmallPtrSet<llvm::MDString *, 8> SeenKeys;
    bool FoundDuplicate = false;
    for (llvm::MDNode *Flag : FlagsMD->operands()) {
      auto *Key = Flag->getNumOperands() >= 2
                      ? llvm::dyn_cast<llvm::MDString>(Flag->getOperand(1))
                      : nullptr;
      if (Key && !SeenKeys.insert(Key).second) {
        FoundDuplicate = true;
        continue;
      }
      UniqueFlags.push_back(Flag);
    }
    if (FoundDuplicate) {
      M.eraseNamedMetadata(FlagsMD);
      auto *NewFlags = M.getOrInsertModuleFlagsMetadata();
      for (llvm::MDNode *Flag : UniqueFlags)
        NewFlags->addOperand(Flag);
    }
  }
}

/// The positions of the lexical blocks around `scope`, innermost first, as the
/// lowering keys them (lexicalBlockChain).
static cir::ScopeChain blockChain(mlir::LLVM::DIScopeAttr scope) {
  cir::ScopeChain chain;
  while (auto block =
             mlir::dyn_cast_or_null<mlir::LLVM::DILexicalBlockAttr>(scope)) {
    chain.emplace_back(block.getLine(), block.getColumn());
    scope = block.getScope();
  }
  return chain;
}

/// -fclangir-fat-objects-debug-info: records on the allocas of `func` the
/// local variables the compile's lowering of it described: on each alloca,
/// the variable of its name declared on its line (or with no line, as an
/// artificial `this` has), as `cir.debug_local`; the
/// location of the variable's first record, on the alloca's file and in the
/// lexical block the compile gave it, as `cir.debug_local_loc`; and a
/// declaration's expression, when it has one, as `cir.debug_local_expr`.
/// Variables of inlined code are left out. `moves` gets, for each variable in
/// a lexical block, the positions CIRGen noted on its alloca and the positions
/// of the blocks the compile gave the variable.
static void
recordLocalVariables(cir::FuncOp func, llvm::Function &function,
                     mlir::LLVM::DebugInfoImporter &importer,
                     llvm::SmallVectorImpl<cir::ScopeChainMove> &moves) {
  struct Described {
    llvm::DbgVariableRecord *record;
    bool taken = false;
  };
  llvm::StringMap<llvm::SmallVector<Described, 1>> byName;
  llvm::SmallPtrSet<llvm::DILocalVariable *, 16> seen;
  for (llvm::Instruction &inst : llvm::instructions(function))
    for (llvm::DbgVariableRecord &record :
         llvm::filterDbgVars(inst.getDbgRecordRange())) {
      llvm::DILocalVariable *variable = record.getVariable();
      if (!record.getDebugLoc() || record.getDebugLoc()->getInlinedAt() ||
          !seen.insert(variable).second)
        continue;
      byName[variable->getName()].push_back({&record});
    }
  if (byName.empty())
    return;
  mlir::MLIRContext *context = func.getContext();
  func.walk([&](cir::AllocaOp alloca) {
    auto found = byName.find(alloca.getName());
    if (found == byName.end())
      return;
    auto fileLoc = alloca.getLoc()->findInstanceOf<mlir::FileLineColLoc>();
    if (!fileLoc)
      return;
    Described *match = nullptr;
    // An artificial variable (`this`) has no line.
    for (Described &described : found->second)
      if (!described.taken &&
          (described.record->getVariable()->getLine() == fileLoc.getLine() ||
           !described.record->getVariable()->getLine())) {
        match = &described;
        break;
      }
    if (!match)
      return;
    match->taken = true;
    llvm::DbgVariableRecord &record = *match->record;
    auto variable = mlir::dyn_cast_or_null<mlir::LLVM::DILocalVariableAttr>(
        importer.translate(record.getVariable()));
    auto scope = mlir::dyn_cast_or_null<mlir::LLVM::DILocalScopeAttr>(
        importer.translate(record.getDebugLoc()->getScope()));
    if (!variable || !scope)
      return;
    bool innermostOnly = false;
    cir::ScopeChain noted = cir::noteScopeChain(alloca.getLoc(), innermostOnly);
    cir::ScopeChain given = blockChain(variable.getScope());
    if (!noted.empty() && !given.empty() && noted != given)
      moves.push_back({std::move(noted), innermostOnly, std::move(given)});
    alloca->setAttr("cir.debug_local", variable);
    alloca->setAttr("cir.debug_local_loc",
                    mlir::FusedLoc::get(context,
                                        {mlir::FileLineColLoc::get(
                                            fileLoc.getFilename(),
                                            record.getDebugLoc()->getLine(),
                                            record.getDebugLoc()->getColumn())},
                                        scope));
    if (record.isDbgDeclare() && record.getExpression()->getNumElements())
      if (mlir::LLVM::DIExpressionAttr expression =
              importer.translate(record.getExpression()))
        alloca->setAttr("cir.debug_local_expr", expression);
  });
}

/// -fclangir-fat-objects-debug-info: the lists of the compile unit, as the
/// LLVM IR import writes them in `llvm.dbg.cu`, as
/// `cir.debug_harvested_cu_lists`: its imported entities, enumeration types,
/// retained types and global variables, which DWARF emission reads from the
/// unit rather than from the code.
static void recordCompileUnitLists(mlir::ModuleOp fat,
                                   llvm::DICompileUnit *unit,
                                   mlir::LLVM::DICompileUnitAttr attr,
                                   mlir::LLVM::DebugInfoImporter &importer) {
  auto nodes = [&](llvm::MDTuple *tuple) {
    llvm::SmallVector<mlir::LLVM::DINodeAttr> translated;
    if (!tuple)
      return translated;
    for (const llvm::MDOperand &operand : tuple->operands())
      if (auto *node = llvm::dyn_cast_or_null<llvm::DINode>(operand.get()))
        if (mlir::LLVM::DINodeAttr nodeAttr = importer.translate(node))
          translated.push_back(nodeAttr);
    return translated;
  };
  llvm::SmallVector<mlir::LLVM::DIGlobalVariableExpressionAttr> globals;
  for (llvm::DIGlobalVariableExpression *expression :
       unit->getGlobalVariables())
    if (auto global = importer.translate(expression))
      globals.push_back(global);
  llvm::SmallVector<mlir::LLVM::DINodeAttr> imported =
      nodes(unit->getImportedEntities().get());
  llvm::SmallVector<mlir::LLVM::DINodeAttr> enums =
      nodes(unit->getEnumTypes().get());
  llvm::SmallVector<mlir::LLVM::DINodeAttr> retained =
      nodes(unit->getRetainedTypes().get());
  if (globals.empty() && imported.empty() && enums.empty() && retained.empty())
    return;
  fat->setAttr("cir.debug_harvested_cu_lists",
               mlir::LLVM::DICompileUnitListsAttr::get(
                   fat.getContext(), attr, imported, enums, retained, globals));
}

/// -fclangir-fat-objects-debug-info: records on `fat`, the ClangIR the object
/// carries, the debug information this compile's lowering finished for it,
/// as LLVM dialect attributes: the translation unit's compile unit as
/// `cir.debug_harvested_cu`; on each function with a subprogram, that
/// subprogram as `cir.debug_subprogram`: a definition's, and the declaration
/// a call site names for a function defined elsewhere; and on each variable
/// with debug information, its global variable expressions as
/// `cir.debug_global_exprs`; and the local variables of each definition
/// (recordLocalVariables). Whoever lowers the ClangIR without the AST then
/// emits the same subprograms and variables, with their types, scopes and
/// declarations.
static void recordDebugInfo(mlir::ModuleOp fat, llvm::Module &llvmModule) {
  fat.getContext()->getOrLoadDialect<mlir::LLVM::LLVMDialect>();
  // Flat composite types, as a whole-app import records them:
  // each type is defined once, in `llvm.di_composite_types`, and named by its
  // recId everywhere else.
  mlir::LLVM::DebugInfoImporter importer(
      fat, [](llvm::GlobalValue *global) { return global->getName(); },
      /*flatCompositeTypes=*/true);
  if (llvm::NamedMDNode *units = llvmModule.getNamedMetadata("llvm.dbg.cu"))
    if (units->getNumOperands() == 1)
      if (auto *unit =
              llvm::dyn_cast<llvm::DICompileUnit>(units->getOperand(0)))
        if (mlir::LLVM::DICompileUnitAttr attr = importer.translate(unit)) {
          fat->setAttr("cir.debug_harvested_cu", attr);
          recordCompileUnitLists(fat, unit, attr, importer);
        }
  for (cir::FuncOp func : fat.getOps<cir::FuncOp>()) {
    llvm::Function *function = llvmModule.getFunction(func.getSymName());
    if (!function)
      continue;
    llvm::DISubprogram *subprogram = function->getSubprogram();
    if (!subprogram)
      continue;
    if (mlir::LLVM::DISubprogramAttr attr = importer.translate(subprogram)) {
      func->setAttr("cir.debug_subprogram", attr);
      if (!func.isDeclaration()) {
        // Whoever lowers the ClangIR puts the code of a scope in the block of
        // the positions CIRGen noted on it, and each recorded variable in the
        // block the compile gave it. When the compile's lowering took CIRGen's
        // debug information, those blocks nest as classic CodeGen nests them,
        // which can differ from the noted positions, and DWARF leaves out a
        // block that holds a variable but no code. So the positions noted on
        // a variable's alloca, and on the scopes inside it, move to the
        // positions of the variable's blocks.
        llvm::SmallVector<cir::ScopeChainMove> moves;
        recordLocalVariables(func, *function, importer, moves);
        if (!moves.empty()) {
          llvm::DenseMap<mlir::Location, mlir::Location> cache;
          func.walk([&](mlir::Operation *op) {
            op->setLoc(cir::moveScopeChain(op->getLoc(), moves, cache));
          });
        }
      }
    }
  }
  for (cir::GlobalOp global : fat.getOps<cir::GlobalOp>()) {
    llvm::GlobalVariable *variable = llvmModule.getGlobalVariable(
        global.getSymName(), /*AllowInternal=*/true);
    if (!variable)
      continue;
    llvm::SmallVector<llvm::DIGlobalVariableExpression *> expressions;
    variable->getDebugInfo(expressions);
    llvm::SmallVector<mlir::Attribute> attrs;
    for (llvm::DIGlobalVariableExpression *expression : expressions)
      if (mlir::Attribute attr = importer.translate(expression))
        attrs.push_back(attr);
    if (!attrs.empty())
      global->setAttr("cir.debug_global_exprs",
                      mlir::ArrayAttr::get(fat.getContext(), attrs));
  }
  // The compile's lowering can describe a type twice under one identifier,
  // once without some of its members or template parameters. Flat types name
  // both by that identifier, and a reader keeps one definition per name, so
  // the fuller one is kept.
  llvm::MapVector<mlir::Attribute, mlir::LLVM::DICompositeTypeAttr> types;
  auto size = [](mlir::LLVM::DICompositeTypeAttr type) {
    return type.getElements().size() + type.getTemplateParams().size();
  };
  for (mlir::Attribute attr : importer.translateCompositeTypes()) {
    auto type = mlir::cast<mlir::LLVM::DICompositeTypeAttr>(attr);
    auto [it, inserted] = types.try_emplace(type.getRecId(), type);
    if (!inserted && size(type) > size(it->second))
      it->second = type;
  }
  if (!types.empty()) {
    llvm::SmallVector<mlir::Attribute> list;
    for (auto &entry : types)
      list.push_back(entry.second);
    fat->setAttr(mlir::LLVM::LLVMDialect::getDebugCompositeTypesAttrName(),
                 mlir::ArrayAttr::get(fat.getContext(), list));
  }
}

/// -fclangir-only-objects: what a fat LTO object carries in .llvm.lto,
/// written from the unoptimized module. The module flags and the writer are
/// the ones BackendUtil and EmbedBitcodePass use for an object that carries
/// bitcode, so a link reads the result as it reads a fat object's bitcode.
static std::string writeLTOBitcode(llvm::Module &M,
                                   const CodeGenOptions &CodeGenOpts) {
  bool ThinLTO = CodeGenOpts.PrepareForThinLTO;
  bool EmitSummary = CodeGenOpts.PrepareForLTO &&
                     !CodeGenOpts.DisableLLVMPasses &&
                     M.getTargetTriple().getVendor() != llvm::Triple::Apple;
  if (ThinLTO) {
    if (!M.getModuleFlag("EnableSplitLTOUnit"))
      M.addModuleFlag(llvm::Module::Error, "EnableSplitLTOUnit",
                      CodeGenOpts.EnableSplitLTOUnit);
  } else if (EmitSummary) {
    if (!M.getModuleFlag("ThinLTO") && !CodeGenOpts.UnifiedLTO)
      M.addModuleFlag(llvm::Module::Error, "ThinLTO", uint32_t(0));
    if (!M.getModuleFlag("EnableSplitLTOUnit"))
      M.addModuleFlag(llvm::Module::Error, "EnableSplitLTOUnit", uint32_t(1));
  }
  if (CodeGenOpts.UnifiedLTO && (ThinLTO || EmitSummary) &&
      !M.getModuleFlag("UnifiedLTO"))
    M.addModuleFlag(llvm::Module::Error, "UnifiedLTO", uint32_t(1));

  llvm::LoopAnalysisManager LAM;
  llvm::FunctionAnalysisManager FAM;
  llvm::CGSCCAnalysisManager CGAM;
  llvm::ModuleAnalysisManager MAM;
  llvm::PassBuilder PB;
  PB.registerModuleAnalyses(MAM);
  PB.registerCGSCCAnalyses(CGAM);
  PB.registerFunctionAnalyses(FAM);
  PB.registerLoopAnalyses(LAM);
  PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);
  // A summary keys each global by its name, so the unnamed globals the
  // translation makes are named first, as the LTO pre-link pipelines do
  // (NameAnonGlobalPass) before they write bitcode.
  if (ThinLTO || EmitSummary)
    llvm::NameAnonGlobalPass().run(M, MAM);
  std::string Data;
  llvm::raw_string_ostream OS(Data);
  if (ThinLTO)
    llvm::ThinLTOBitcodeWriterPass(OS, /*ThinLinkOS=*/nullptr).run(M, MAM);
  else
    llvm::BitcodeWriterPass(OS, /*ShouldPreserveUseListOrder=*/false,
                            EmitSummary)
        .run(M, MAM);
  return Data;
}

/// -fclangir-symtab-objects: what a link reads of an object's bitcode when
/// the code comes from its ClangIR is the symbol table, so the module keeps
/// only what an irsymtab records of each symbol (name, linkage, visibility,
/// comdat, section, TLS, unnamed_addr, `llvm.used`): variables become zero,
/// except the profile variables a capture copies, and function bodies
/// unreachable. The `clangir.symbols-only` flag makes
/// LTO refuse to generate code from it, and an IR link keeps the flag.
static void keepOnlySymbols(llvm::Module &M) {
  for (llvm::GlobalVariable &GV : M.globals())
    if (GV.hasInitializer() && !GV.getName().starts_with("llvm.") &&
        !GV.getName().starts_with("__llvm_profile_"))
      GV.setInitializer(llvm::Constant::getNullValue(GV.getValueType()));
  llvm::LLVMContext &Ctx = M.getContext();
  for (llvm::Function &F : M) {
    if (F.isDeclaration())
      continue;
    llvm::SmallVector<std::pair<unsigned, llvm::MDNode *>> Metadata;
    F.getAllMetadata(Metadata);
    F.dropAllReferences();
    new llvm::UnreachableInst(Ctx, llvm::BasicBlock::Create(Ctx, "", &F));
    for (auto [Kind, Node] : Metadata)
      F.setMetadata(Kind, Node);
  }
  M.addModuleFlag(llvm::Module::Max, "clangir.symbols-only", uint32_t(1));
}

static bool emitBackendOutputWithDiagnosticHandler(
    CompilerInstance &CI, CodeGenOptions &CodeGenOpts, StringRef DataLayout,
    llvm::Module *LLVMModule, BackendAction BEAction,
    IntrusiveRefCntPtr<llvm::vfs::FileSystem> FS,
    std::unique_ptr<raw_pwrite_stream> OS, ASTContext *Context = nullptr,
    CIRGenerator *Gen = nullptr) {
  llvm::LLVMContext &LLVMCtx = LLVMModule->getContext();
  using DiagnosticConsumerPtr =
      std::unique_ptr<BackendConsumer, void (*)(BackendConsumer *)>;
  struct RestoreDiagnosticHandler {
    llvm::LLVMContext &Ctx;
    std::unique_ptr<llvm::DiagnosticHandler> PrevHandler =
        Ctx.getDiagnosticHandler();
    ~RestoreDiagnosticHandler() {
      Ctx.setDiagnosticHandler(std::move(PrevHandler));
    }
  } Restore{LLVMCtx};

  DiagnosticConsumerPtr DiagConsumer(
      CreateBackendConsumer(CI, BEAction, FS, LLVMCtx, "", nullptr, nullptr,
                            Context ? nullptr : LLVMModule),
      DestroyBackendConsumer);
  if (Context) {
    DiagConsumer->Initialize(*Context);
    if (Gen)
      Gen->populateFunctionSourceLocations(*DiagConsumer);
  }

  LLVMCtx.setDiagnosticHandler(
      std::make_unique<CIRDiagnosticHandler>(CodeGenOpts, DiagConsumer.get()));
  LLVMCtx.setDefaultTargetCPU(CI.getTargetOpts().CPU);
  LLVMCtx.setDefaultTargetFeatures(
      llvm::join(CI.getTargetOpts().Features, ","));

  llvm::Expected<llvm::LLVMRemarkFileHandle> OptRecordFileOrErr =
      llvm::setupLLVMOptimizationRemarks(
          LLVMCtx, CodeGenOpts.OptRecordFile, CodeGenOpts.OptRecordPasses,
          CodeGenOpts.OptRecordFormat, CodeGenOpts.DiagnosticsWithHotness,
          CodeGenOpts.DiagnosticsHotnessThreshold);
  if (llvm::Error E = OptRecordFileOrErr.takeError()) {
    reportOptRecordError(std::move(E), CI.getDiagnostics(), CodeGenOpts);
    return false;
  }

  llvm::LLVMRemarkFileHandle OptRecordFile = std::move(*OptRecordFileOrErr);
  if (OptRecordFile && CodeGenOpts.getProfileUse() !=
                           llvm::driver::ProfileInstrKind::ProfileNone)
    LLVMCtx.setDiagnosticsHotnessRequested(true);
  if (CodeGenOpts.MisExpect)
    LLVMCtx.setMisExpectWarningRequested(true);
  if (CodeGenOpts.DiagnosticsMisExpectTolerance)
    LLVMCtx.setDiagnosticsMisExpectTolerance(
        CodeGenOpts.DiagnosticsMisExpectTolerance);

  dropDuplicateModuleFlags(*LLVMModule);

  emitBackendOutput(CI, CodeGenOpts, DataLayout, LLVMModule, BEAction, FS,
                    std::move(OS), DiagConsumer.get());
  if (OptRecordFile)
    OptRecordFile->keep();
  return true;
}

} // namespace

// The AST attributes on cir.func/cir.global wrap raw clang::Decl pointers.
// They are valid only inside the cc1 invocation that produced them, they have
// no serialized form, and a reader hits "cannot be parsed" the moment one
// shows up in a bytecode file. Strip them before writing a fat object.
//
// Every consumer in the lowering path reaches these through dyn_cast_or_null
// and copes with their absence. Whether "copes" also means "emits the same
// code" is a question for measurement, not for reading the sources: lowering
// the stripped module and lowering the original produce byte-identical LLVM
// IR across the cir-link sweep (virtual dispatch, exceptions, member
// pointers, RTTI, multiple inheritance, lambdas, templates, std::function).
// So the strip is free on everything exercised so far -- which is not the
// same as free in general, since these attributes do feed call-site
// attribute inference and special-member handling.
/// Record, for the calling convention, what the AST knows about passing each
/// record that is passed by value, before serialization takes the AST away.
///
/// The calling convention of a C++ record depends on more than its layout: one
/// with a non-trivial copy, move or destructor is passed by invisible reference
/// and returned through sret, and the caller of one with a non-trivial
/// destructor destroys it, so its memory is not dead when the call returns.
/// Target lowering reads that off the record's AST, which the CIR a fat object
/// carries does not have -- and whoever lowers it (cir-link) got registers and
/// dead_on_return for std::string and every other such class. The facts go
/// into cir.record_abi, record name to RecordABIFactBits, for the records that
/// appear in function signatures and calls: the only ones the calling
/// convention asks about. Trivially passable records are left out.
static void recordABIFactsForSerialization(mlir::ModuleOp Mod) {
  llvm::MapVector<mlir::StringAttr, unsigned> Facts;
  // With the record facts (-cir-record-layout-facts), lowering reads a named
  // record's absence from the table as "passable in registers", which it also
  // asks of the record a pointer argument points to (a by-value argument CIRGen
  // already passes by address). So those records go in too.
  bool Pointees = cir::recordLayoutFactsEnabled();
  auto Note = [&](mlir::Type Ty) {
    if (auto Ptr = mlir::dyn_cast<cir::PointerType>(Ty); Ptr && Pointees)
      Ty = Ptr.getPointee();
    auto Rec = mlir::dyn_cast<cir::RecordType>(Ty);
    if (!Rec || !Rec.getName())
      return;
    auto Ast = Rec.getAst();
    if (!Ast || !Ast.getRawDecl())
      return;
    const clang::RecordDecl *RD = Ast.getRawDecl();
    unsigned Bits = 0;
    if (RD->getArgPassingRestrictions() !=
        clang::RecordArgPassingKind::CanPassInRegs)
      Bits |= 1u << 0;
    if (const auto *CXXRD = llvm::dyn_cast<clang::CXXRecordDecl>(RD))
      if (!CXXRD->hasTrivialDestructor())
        Bits |= 1u << 1;
    if (RD->isParamDestroyedInCallee())
      Bits |= 1u << 2;
    if (Bits)
      Facts[Rec.getName()] = Bits;
  };
  Mod.walk([&](mlir::Operation *Op) {
    if (auto Fn = mlir::dyn_cast<cir::FuncOp>(Op)) {
      cir::FuncType FnTy = Fn.getFunctionType();
      for (mlir::Type In : FnTy.getInputs())
        Note(In);
      Note(FnTy.getReturnType());
    } else if (mlir::isa<cir::CallOp, cir::TryCallOp>(Op)) {
      for (mlir::Value Operand : Op->getOperands())
        Note(Operand.getType());
      for (mlir::Type Result : Op->getResultTypes())
        Note(Result);
    }
  });
  if (Facts.empty())
    return;
  mlir::MLIRContext *Ctx = Mod.getContext();
  llvm::SmallVector<mlir::NamedAttribute> Entries;
  for (auto &[Name, Bits] : Facts)
    Entries.emplace_back(
        Name, mlir::IntegerAttr::get(mlir::IntegerType::get(Ctx, 32), Bits));
  Mod->setAttr(cir::CIRDialect::getRecordABIFactsAttrName(),
               mlir::DictionaryAttr::get(Ctx, Entries));
}

/// Prints `Mod` as text for whoever lowers it later (cir-translate, cir-opt).
/// The text carries no clang AST, so the facts target lowering reads from it
/// about passing a record go into cir.record_abi first, as a fat object's do.
/// The module is left as it was.
static void printWithRecordABIFacts(mlir::ModuleOp Mod, llvm::raw_ostream &OS,
                                    const mlir::OpPrintingFlags &Flags) {
  // The record facts also go on the functions' parameters, which cannot be
  // put back as they were; those are written on a copy.
  if (cir::recordLayoutFactsEnabled()) {
    mlir::OwningOpRef<mlir::ModuleOp> Copy(Mod.clone());
    recordABIFactsForSerialization(*Copy);
    cir::recordLayoutFactsForSerialization(*Copy);
    cir::recordCopyFactsForSerialization(*Copy);
    cir::functionABIFactsForSerialization(*Copy);
    Copy->print(OS, Flags);
    return;
  }
  llvm::StringRef Name = cir::CIRDialect::getRecordABIFactsAttrName();
  mlir::Attribute Previous = Mod->getAttr(Name);
  recordABIFactsForSerialization(Mod);
  llvm::StringRef LayoutName = cir::CIRDialect::getRecordLayoutFactsAttrName();
  llvm::StringRef FactsName = cir::CIRDialect::getRecordFactsAttrName();
  mlir::Attribute PreviousLayout = Mod->getAttr(LayoutName);
  mlir::Attribute PreviousFacts = Mod->getAttr(FactsName);
  bool recordedLayout = cir::recordLayoutFactsEnabled();
  mlir::Attribute PreviousLost = Mod->getAttr(cir::RecordLayoutLostAttrName);
  if (recordedLayout)
    cir::recordLayoutFactsForSerialization(Mod);
  else
    cir::recordLayoutLossForSerialization(Mod);
  Mod->print(OS, Flags);
  if (PreviousLost)
    Mod->setAttr(cir::RecordLayoutLostAttrName, PreviousLost);
  else
    Mod->removeAttr(cir::RecordLayoutLostAttrName);
  if (recordedLayout) {
    if (PreviousLayout)
      Mod->setAttr(LayoutName, PreviousLayout);
    else
      Mod->removeAttr(LayoutName);
    if (PreviousFacts)
      Mod->setAttr(FactsName, PreviousFacts);
    else
      Mod->removeAttr(FactsName);
  }
  if (Previous)
    Mod->setAttr(Name, Previous);
  else
    Mod->removeAttr(Name);
}

static void stripASTAttrsForSerialization(mlir::ModuleOp Mod) {
  Mod.walk([](mlir::Operation *Op) {
    Op->removeAttr("ast");
    Op->removeAttr("cir.debug.var_decl");
  });
}

class CIRGenConsumer : public clang::ASTConsumer {

  virtual void anchor();

  CIRGenAction::OutputType Action;

  CompilerInstance &CI;

  std::unique_ptr<raw_pwrite_stream> OutputStream;

  ASTContext *Context{nullptr};
  IntrusiveRefCntPtr<llvm::vfs::FileSystem> FS;
  std::unique_ptr<CIRGenerator> Gen;
  const FrontendOptions &FEOptions;
  CodeGenOptions &CGO;

  /// Info about module to link into a module we're generating.
  struct LinkModule {
    /// The module to link in.
    std::unique_ptr<llvm::Module> Module;

    /// If true, we set attributes on Module's functions according to our
    /// CodeGenOptions and LangOptions, as though we were generating the
    /// function ourselves.
    bool PropagateAttrs;

    /// If true, we use LLVM module internalizer.
    bool Internalize;

    /// Bitwise combination of llvm::LinkerFlags used when we link the module.
    unsigned LinkFlags;
  };
  /// Bitcode modules to link in to our module.
  SmallVector<LinkModule, 4> LinkModules;

  /// Whether a fat-object compile lowers its own module with CIRGen's debug
  /// information: one that makes its own native code, which is not an object
  /// with only ClangIR and symbols; and one that harvests the lowering's debug
  /// information for its ClangIR (-fclangir-fat-objects-debug-info), an object
  /// with only ClangIR and symbols too, so that the harvest records what that
  /// lowering made. A compile that records CIRGen's debug information on its
  /// ClangIR
  /// (-fclangir-debug-info-at-cirgen) keeps the lowering it has.
  bool fatObjectLowersWithDebugInfoAtCIRGen() const {
    if (!FEOptions.ClangIRFatObjects || FEOptions.ClangIRDebugInfoAtCIRGen)
      return false;
    bool lto = CGO.PrepareForLTO || CGO.PrepareForThinLTO;
    if (FEOptions.ClangIROnlyObjects && lto &&
        !FEOptions.ClangIRFatObjectsDebugInfo &&
        (Action == CIRGenAction::OutputType::EmitObj ||
         Action == CIRGenAction::OutputType::EmitAssembly))
      return false;
    return true;
  }

  /// Whether CIRGen describes the unit's debug information while it runs:
  /// with -fclangir-debug-info-at-cirgen, and in every object lowered here
  /// that has variable debug information, with or without fat objects. The
  /// lowering then takes that debug information and keeps CIR mem2reg, so the
  /// code is the same as without -g, as in classic CodeGen. Otherwise the
  /// lowering builds the variables' debug information from the allocas that
  /// survive the conversion and promotes only after that, with another
  /// promotion.
  bool describesDebugInfoAtCIRGen() const {
    if (FEOptions.ClangIRDebugInfoAtCIRGen)
      return true;
    if (ClangIRDebugInfoFromAllocas)
      return false;
    if (FEOptions.ClangIRFatObjects && !fatObjectLowersWithDebugInfoAtCIRGen())
      return false;
    bool lowersToLLVMIR = Action == CIRGenAction::OutputType::EmitLLVM ||
                          Action == CIRGenAction::OutputType::EmitBC ||
                          Action == CIRGenAction::OutputType::EmitObj ||
                          Action == CIRGenAction::OutputType::EmitAssembly;
    if (!lowersToLLVMIR)
      return false;
    switch (CGO.getDebugInfo()) {
    case llvm::codegenoptions::NoDebugInfo:
    case llvm::codegenoptions::LocTrackingOnly:
    case llvm::codegenoptions::DebugDirectivesOnly:
    case llvm::codegenoptions::DebugLineTablesOnly:
      return false;
    case llvm::codegenoptions::DebugInfoConstructor:
    case llvm::codegenoptions::LimitedDebugInfo:
    case llvm::codegenoptions::FullDebugInfo:
    case llvm::codegenoptions::UnusedTypeInfo:
      return true;
    }
    llvm_unreachable("unknown debug info kind");
  }

  /// The object's own lowering takes the debug information CIRGen described,
  /// as cir-link takes it from a fat object, in place of the debug information
  /// the lowering otherwise builds after the conversion: without fat objects,
  /// and in a fat object whose native code this compile makes or whose
  /// lowering the harvest records (fatObjectLowersWithDebugInfoAtCIRGen). That
  /// fat object's ClangIR does not carry it.
  bool directDebugInfoAtCIRGen() const {
    if (!Gen->hasDebugInfoAtCIRGen())
      return false;
    return !FEOptions.ClangIRFatObjects ||
           fatObjectLowersWithDebugInfoAtCIRGen();
  }

  /// Whether this compile's lowering keeps, in cir-dead-slots, the locals
  /// that may be source variables or that parameters are stored into: it
  /// describes its variables from the allocas that survive it, unless it
  /// takes the debug information CIRGen described. That is decided by the
  /// options alone, not by `-g`, so that `-g` does not change the code.
  bool keepSourceSlotsInLowering() const {
    return !(FEOptions.ClangIRDebugInfoAtCIRGen &&
             !FEOptions.ClangIRFatObjects);
  }

  /// Writes that debug information on `module` and gives each function it
  /// defines the unit's compile unit, as cir-link gives a fat object's
  /// functions theirs (`noteInputCompileUnit`).
  void adoptDebugInfoAtCIRGen(mlir::ModuleOp module) {
    Gen->writeDebugInfoAtCIRGen(module);
    auto unit = module->getAttrOfType<mlir::LLVM::DICompileUnitAttr>(
        "cir.debug_harvested_cu");
    module->removeAttr("cir.debug_harvested_cu");
    // The unit's compile unit lists, as the module's `llvm.dbg.cu`, which the
    // translation writes and the conversion keeps, as a cross-library optimizer
    // gives a link of fat objects theirs.
    if (mlir::Attribute lists =
            module->removeAttr("cir.debug_harvested_cu_lists"))
      module->setAttr(mlir::LLVM::LLVMDialect::getDebugCompileUnitsAttrName(),
                      mlir::ArrayAttr::get(module.getContext(), {lists}));
    if (!unit)
      return;
    for (auto fn : module.getOps<cir::FuncOp>())
      if (!fn.isDeclaration())
        fn->setAttr("cir.debug_compile_unit", unit);
  }

public:
  CIRGenConsumer(CIRGenAction::OutputType Action, CompilerInstance &CI,
                 CodeGenOptions &CGO, std::unique_ptr<raw_pwrite_stream> OS,
                 CoverageSourceInfo *CoverageInfo)
      : Action(Action), CI(CI), OutputStream(std::move(OS)),
        FS(&CI.getVirtualFileSystem()),
        Gen(std::make_unique<CIRGenerator>(
            CI.getDiagnostics(), std::move(FS), CI.getCodeGenOpts(),
            CI.getFrontendOpts(),
            Action == CIRGenAction::OutputType::EmitLLVM ||
                Action == CIRGenAction::OutputType::EmitBC ||
                Action == CIRGenAction::OutputType::EmitObj ||
                Action == CIRGenAction::OutputType::EmitAssembly,
            CoverageInfo)),
        FEOptions(CI.getFrontendOpts()), CGO(CGO) {
    // The old route builds the variables' debug information in the lowering,
    // which CIRGen's description would replace.
    if (ClangIRDebugInfoFromAllocas && FEOptions.ClangIRDebugInfoAtCIRGen)
      CI.getDiagnostics().Report(CI.getDiagnostics().getCustomDiagID(
          DiagnosticsEngine::Error,
          "-clangir-debug-info-from-allocas is not allowed with "
          "-fclangir-debug-info-at-cirgen"));
    // -fclangir-debug-info-at-cirgen: CIRGen describes the debug information
    // while it runs, named after the main input as classic CodeGen's module.
    // The object's own lowering takes it, with or without fat objects (see
    // directDebugInfoAtCIRGen above).
    if (describesDebugInfoAtCIRGen())
      Gen->enableDebugInfoAtCIRGen(
          CI.getHeaderSearchOpts(), CI.getPreprocessorOpts(),
          FEOptions.Inputs.empty() ? StringRef()
                                   : FEOptions.Inputs[0].getFile());
  }

  void Initialize(ASTContext &Ctx) override {
    assert(!Context && "initialized multiple times");
    Context = &Ctx;
    Gen->Initialize(Ctx);
    // Make Sema available during top-level emission so on-demand implicit
    // template instantiation can happen while declarations are created.
    if (CI.hasSema())
      Gen->setSema(CI.getSema());
  }

  bool HandleTopLevelDecl(DeclGroupRef D) override {
    if (CI.hasSema())
      Gen->setSema(CI.getSema());
    Gen->HandleTopLevelDecl(D);
    return true;
  }

  void HandleCXXStaticMemberVarInstantiation(clang::VarDecl *VD) override {
    Gen->HandleCXXStaticMemberVarInstantiation(VD);
  }

  void HandleOpenACCRoutineReference(const FunctionDecl *FD,
                                     const OpenACCRoutineDecl *RD) override {
    Gen->HandleOpenACCRoutineReference(FD, RD);
  }

  void HandleInlineFunctionDefinition(FunctionDecl *D) override {
    Gen->HandleInlineFunctionDefinition(D);
  }

  void HandleTranslationUnit(ASTContext &C) override {
    llvm::TimeTraceScope cirGenScope("CIRGen AST Consumer");

    // Pass Sema to CIRGenModule for on-demand template instantiation.
    // This must happen before release() so that implicit template
    // instantiations (e.g. std::forward<int>) can have their bodies
    // instantiated on demand during deferred emission.
    if (CI.hasSema())
      Gen->setSema(CI.getSema());
    Gen->HandleTranslationUnit(C);
    llvm::scope_exit releaseOnExit([this] { Gen->releaseModule(); });

    // CIRGen may already have diagnosed an unsupported codegen mode. Stop
    // before verifier/passes/backend work so we don't continue past a known
    // fatal frontend error.
    if (CI.getDiagnostics().hasErrorOccurred())
      return;

    if (!FEOptions.ClangIRDisableCIRVerifier) {
      if (!Gen->verifyModule()) {
        CI.getDiagnostics().Report(
            diag::err_cir_verification_failed_pre_passes);
        return;
      }
    }

    mlir::ModuleOp MlirModule = Gen->getModule();
    mlir::MLIRContext &MlirCtx = Gen->getMLIRContext();
    bool runMem2RegAfterDebugInfo = false;
    // CIR mem2reg runs in the direct-to-LLVM pipeline, after CallConvLowering:
    // run any earlier and it promotes a by-value aggregate return slot that
    // CallConvLowering is about to turn into an sret store, and the return
    // value is lost.
    bool runMem2RegInLowering = false;

    auto SetupCirPipelineAndExecute = [&] {
      llvm::TimeTraceScope cirPipelineScope("CIR Pipeline Driver");

      std::string LifetimeOpts, IdiomRecognizerOpts, LibOptOpts;
      if (FEOptions.ClangIRLifetimeCheck)
        LifetimeOpts = sanitizePassOptions(FEOptions.ClangIRLifetimeCheckOpts);
      if (FEOptions.ClangIRIdiomRecognizer)
        IdiomRecognizerOpts =
            sanitizePassOptions(FEOptions.ClangIRIdiomRecognizerOpts);
      if (FEOptions.ClangIRLibOpt)
        LibOptOpts = sanitizePassOptions(FEOptions.ClangIRLibOptOpts);

      // Without CIRGen's records, CIR local/parameter variable debug
      // info is materialized from surviving LLVM allocas during the lowering.
      // Running CIR mem2reg before conversion erases those source allocas and
      // drops variable debug info entirely, so mem2reg moves past debug-info
      // materialization whenever variable debug info is requested. When
      // CIRGen records the variables, CIR mem2reg stays.
      bool enableCIRMem2Reg = FEOptions.ClangIREnableMem2Reg;
      bool lowersToLLVMIR = Action == CIRGenAction::OutputType::EmitLLVM ||
                            Action == CIRGenAction::OutputType::EmitBC ||
                            Action == CIRGenAction::OutputType::EmitObj ||
                            Action == CIRGenAction::OutputType::EmitAssembly;
      if (enableCIRMem2Reg && lowersToLLVMIR) {
        switch (CGO.getDebugInfo()) {
        case llvm::codegenoptions::NoDebugInfo:
        case llvm::codegenoptions::LocTrackingOnly:
        case llvm::codegenoptions::DebugDirectivesOnly:
        case llvm::codegenoptions::DebugLineTablesOnly:
          break;
        case llvm::codegenoptions::DebugInfoConstructor:
        case llvm::codegenoptions::LimitedDebugInfo:
        case llvm::codegenoptions::FullDebugInfo:
        case llvm::codegenoptions::UnusedTypeInfo:
          // When CIRGen describes the debug information, the variables are
          // recorded on their slots before the lowering, which declares them,
          // so CIR mem2reg keeps them as it promotes, as in cir-link.
          // Otherwise (-clangir-debug-info-from-allocas, and fat objects whose
          // ClangIR records CIRGen's debug information) the lowering builds
          // the variables' debug information and promotes after it.
          if (directDebugInfoAtCIRGen())
            break;
          enableCIRMem2Reg = false;
          runMem2RegAfterDebugInfo = true;
          break;
        }
      }

      runMem2RegInLowering = enableCIRMem2Reg;

      // Attach per-pass tuning knobs to the module before anything reads them.
      // This has to precede runCIRToCIRPasses: PointsToAnalysis picks the
      // values up in its CONSTRUCTOR, which the first pass to request the
      // analysis triggers, and its budgets are consulted from the very first
      // complexity pre-check. Attaching afterwards would be a silent no-op.
      //
      // With no -fclangir-opt-knobs the attribute is never created, so the
      // module -- and therefore the emitted IR -- is byte-identical to before.
      if (!FEOptions.ClangIROptKnobsFile.empty()) {
        auto KnobBuf =
            llvm::MemoryBuffer::getFile(FEOptions.ClangIROptKnobsFile);
        if (!KnobBuf) {
          CI.getDiagnostics().Report(diag::err_drv_cir_opt_knobs)
              << (FEOptions.ClangIROptKnobsFile + ": " +
                  KnobBuf.getError().message());
          return;
        }
        auto Knobs = cir::OptKnobs::parse((*KnobBuf)->getBuffer());
        if (!Knobs) {
          CI.getDiagnostics().Report(diag::err_drv_cir_opt_knobs)
              << llvm::toString(Knobs.takeError());
          return;
        }
        Knobs->attachTo(MlirModule);
      }

      // The aggregate phase of cir-refcount-opt reads how a record travels by
      // value from the module's ABI facts, which is all a fat object's CIR
      // has, rather than from the AST, so both compiles decide alike.
      if (FEOptions.ClangIREnableRefcountOptAgg)
        recordABIFactsForSerialization(MlirModule);

      std::string PassOptParsingFailure;
      if (runCIRToCIRPasses(
              MlirModule, MlirCtx, C, !FEOptions.ClangIRDisableCIRVerifier,
              FEOptions.ClangIRLifetimeCheck, LifetimeOpts,
              CGO.OptimizationLevel > 0, FEOptions.ClangIREnableMoveOpt,
              FEOptions.ClangIREnableRefcountOpt,
              FEOptions.ClangIREnableRefcountOptXfuncClone,
              FEOptions.ClangIREnableMakeSharedStackPromo,
              FEOptions.ClangIREnableDeadMovedFromDtor,
              FEOptions.ClangIRIdiomRecognizer, IdiomRecognizerOpts,
              FEOptions.ClangIRLibOpt, LibOptOpts, PassOptParsingFailure,
              FEOptions.ClangIREnableFunctionDevirt,
              FEOptions.ClangIREnableFunctionDevirtIPA,
              FEOptions.ClangIREnableVectorReserveOpt,
              FEOptions.ClangIREnableDeadMovedFromDtorIPA,
              FEOptions.ClangIRFunctionDevirtIPAClonesPerFunction,
              FEOptions.ClangIRFunctionDevirtIPAClonesPerModule,
              FEOptions.ClangIREmitPassRemarks != CIR_EmitPassRemarks_Off,
              FEOptions.ClangIROptEvaluateOnly,
              FEOptions.ClangIREnableRefcountOptAgg)
              .failed()) {
        if (!PassOptParsingFailure.empty()) {
          auto D =
              CI.getDiagnostics().Report(diag::err_drv_cir_pass_opt_parsing);
          D << PassOptParsingFailure;
        } else
          CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
        return;
      }

      // The lowering records variable debug information from the allocas it
      // lowers, so a compile that emits it keeps its slots here.
      if (ClangIRStructuredMem2Reg &&
          CGO.getDebugInfo() <= llvm::codegenoptions::DebugLineTablesOnly) {
        mlir::PassManager PM(&MlirCtx);
        PM.addNestedPass<cir::FuncOp>(mlir::createStructuredMem2RegPass());
        PM.enableVerifier(!FEOptions.ClangIRDisableCIRVerifier);
        if (mlir::failed(PM.run(MlirModule))) {
          CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
          return;
        }
      }
    };

    if (!FEOptions.ClangIRDisablePasses) {
      // Handle source manager properly given that lifetime analysis
      // might emit warnings and remarks.
      auto &ClangSourceMgr = C.getSourceManager();
      FileID MainFileID = ClangSourceMgr.getMainFileID();

      std::unique_ptr<llvm::MemoryBuffer> FileBuf =
          llvm::MemoryBuffer::getMemBuffer(
              ClangSourceMgr.getBufferOrFake(MainFileID));

      llvm::SourceMgr MlirSourceMgr;
      MlirSourceMgr.AddNewSourceBuffer(std::move(FileBuf), llvm::SMLoc());

      if (FEOptions.ClangIRVerifyDiags) {
        // OnlyExpected checks that each expected-* line matched and drops every
        // other diagnostic on the floor. A test wants that when it pins a few
        // specific remarks in a TU where a pass legitimately emits many more:
        // cir-refcount-opt emits one missed remark per reject site, and a test
        // that hand-rolls a std::shared_ptr collects dozens of them from inside
        // its own mimic's dtor and accessors. Without this, broadening a pass's
        // remark coverage forces every such test to re-pin unrelated noise.
        mlir::SourceMgrDiagnosticVerifierHandler SourceMgrHandler(
            MlirSourceMgr, &MlirCtx,
            FEOptions.ClangIRVerifyDiagsOnlyExpected
                ? mlir::SourceMgrDiagnosticVerifierHandler::Level::OnlyExpected
                : mlir::SourceMgrDiagnosticVerifierHandler::Level::All);
        MlirCtx.printOpOnDiagnostic(false);
        SetupCirPipelineAndExecute();

        // Verify the diagnostic handler to make sure that each of the
        // diagnostics matched.
        if (SourceMgrHandler.verify().failed()) {
          // Report the verification failure through the diagnostics engine
          // so the compilation is considered failed. Previously this called
          // exit(1) directly, which crashed under -fintegrated-cc1 because
          // CrashRecoveryContext::HandleExit intercepted the exit.
          CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
        }
      } else {
        // Use custom handler that filters CIR optimization pass remarks
        // based on -Rpass= command line flags.
        //
        // Defensively disable per-op IR serialization in diagnostics. The
        // default Operation::emitRemark attaches a "see current operation"
        // note that prints the entire op's IR. For optimization passes that
        // emit a missed/analysis remark per call site, this can dump tens
        // of MB per remark and OOM the compiler on large TUs (we've seen
        // 657MB+ of stderr on gRPC compiles). Pass remarks routed through
        // cir::emitOptimizationRemark* are already loc-only via the
        // CIRPassRemarkHandler, but this guards any stray op->emitRemark
        // call that could be added later.
        MlirCtx.printOpOnDiagnostic(false);

        // -fclangir-emit-pass-remarks: ensure the CIR-pass remark stream is
        // visible without the user remembering to also pass -Rpass-missed=
        // and -Rpass=. We inject a "cir-.*" pattern into both
        // OptimizationRemark and OptimizationRemarkMissed if the user has
        // not already specified a wider one. Saved/restored around the
        // pipeline run so we don't leak the synthesized pattern into later
        // backend remarks.
        struct RestoreOptRemarks {
          CodeGenOptions::OptRemark SavedRemark;
          CodeGenOptions::OptRemark SavedMissed;
          CodeGenOptions &CGO;
          bool Active;
          ~RestoreOptRemarks() {
            if (!Active)
              return;
            CGO.OptimizationRemark = std::move(SavedRemark);
            CGO.OptimizationRemarkMissed = std::move(SavedMissed);
          }
        } RestoreRemarks{
            CGO.OptimizationRemark, CGO.OptimizationRemarkMissed, CGO,
            FEOptions.ClangIREmitPassRemarks == CIR_EmitPassRemarks_Stream};
        // Only =stream injects the cir-.* -Rpass patterns (they route remarks
        // to stderr). =embed collects every record into the object-file section
        // regardless of -Rpass, so it needs no pattern injection.
        if (FEOptions.ClangIREmitPassRemarks == CIR_EmitPassRemarks_Stream) {
          auto installCIR = [](CodeGenOptions::OptRemark &slot) {
            // Build a regex that accepts existing matches OR cir-* pass names.
            std::string newPattern;
            if (slot.hasValidPattern() && !slot.Pattern.empty())
              newPattern = "(" + slot.Pattern + ")|(cir-.*)";
            else
              newPattern = "cir-.*";
            slot.Pattern = newPattern;
            slot.Regex = std::make_shared<llvm::Regex>(newPattern);
            slot.Kind = CodeGenOptions::RK_WithPattern;
          };
          installCIR(CGO.OptimizationRemark);
          installCIR(CGO.OptimizationRemarkMissed);
        }

        CIRPassRemarkHandler RemarkHandler(MlirSourceMgr, &MlirCtx,
                                           CI.getDiagnostics(), CGO,
                                           FEOptions.ClangIREmitPassRemarks);
        SetupCirPipelineAndExecute();

        // -fclangir-emit-pass-remarks=embed: stash the collected per-site
        // records on the module so the existing .cir_opportunity embed path
        // (takeOpportunityScanReport / embedOpportunityScanReport) writes them
        // into the object file. Append to any pre-existing report so the
        // section holds concatenated JSON documents (same streaming model the
        // extractor already uses across TUs), e.g. alongside the evaluate-only
        // aggregate.
        if (RemarkHandler.hasEmbeddedRecords() && MlirModule) {
          std::string report = RemarkHandler.takeEmbeddedReport();
          if (auto existing = MlirModule->getAttrOfType<mlir::StringAttr>(
                  "cir.opportunity_report"))
            report = existing.getValue().str() + report;
          MlirModule->setAttr(
              "cir.opportunity_report",
              mlir::StringAttr::get(MlirModule->getContext(), report));
        }

        // -fclangir-opt-evaluate-only or -fclangir-emit-pass-remarks=embed:
        // serialize the per-TU AGGREGATE counter snapshot into the SAME
        // cir.opportunity_report attr so the existing takeOpportunityScanReport
        // / embedOpportunityScanReport path writes it into .cir_opportunity.
        // Under =embed alone this is the counters of a build whose transforms
        // really ran, which is what a CI build tracks over time. Appended so
        // the section holds concatenated JSON documents (the streaming model
        // the extractor already uses). When both flags are OFF this block is
        // skipped => this path writes nothing => byte-identical output.
        if ((FEOptions.ClangIROptEvaluateOnly ||
             FEOptions.ClangIREmitPassRemarks == CIR_EmitPassRemarks_Embed) &&
            MlirModule) {
          std::string aggregate = cir::buildOptAggregateReport(
              cir::OptKnobs::fromModule(MlirModule),
              FEOptions.ClangIROptEvaluateOnly);
          if (auto existing = MlirModule->getAttrOfType<mlir::StringAttr>(
                  "cir.opportunity_report"))
            aggregate = existing.getValue().str() + aggregate;
          MlirModule->setAttr(
              "cir.opportunity_report",
              mlir::StringAttr::get(MlirModule->getContext(), aggregate));
        }
      }
    }

    // If the CIR-to-CIR pipeline already emitted errors, stop here instead of
    // continuing into later emission/lowering stages. This avoids cascading
    // diagnostics (and potential crashes in unsupported backends) after a
    // known pass failure.
    if (CI.getDiagnostics().hasErrorOccurred())
      return;

    // If -fcir-output=<file> was specified, save CIR to the given file.
    if (!FEOptions.ClangIROutputFile.empty() && MlirModule) {
      std::error_code EC;
      llvm::raw_fd_ostream CIROut(FEOptions.ClangIROutputFile, EC);
      if (EC) {
        CI.getDiagnostics().Report(diag::err_fe_unable_to_open_output)
            << FEOptions.ClangIROutputFile << EC.message();
      } else {
        mlir::OpPrintingFlags Flags;
        Flags.enableDebugInfo(/*enable=*/true, /*prettyForm=*/false);
        printWithRecordABIFacts(MlirModule, CIROut, Flags);
      }
    }

    cir::InlinerOptions Inliner;
    Inliner.enabled = FEOptions.ClangIREnableInline;
    if (FEOptions.ClangIRInlineThreshold != ~0u)
      Inliner.threshold = FEOptions.ClangIRInlineThreshold;

    // The pass list real lowering runs, with the arguments it runs with. The
    // emit kinds that show CIR at a later stage take a prefix of it.
    auto PopulateLowering = [&](mlir::OpPassManager &pm,
                                std::optional<cir::CIRStage> StopAt) {
      cir::direct::populateCIRToLLVMPasses(
          pm, cir::getStage(MlirModule),
          /*runCallConvLowering=*/FEOptions.ClangIRCallConvLowering,
          /*runMem2Reg=*/runMem2RegInLowering, StopAt, Inliner,
          /*stopBeforeConversion=*/false, /*startAtConversion=*/false,
          keepSourceSlotsInLowering());
    };
    // Print the CIR as lowering has it at Stage.
    auto EmitCIRAt = [&](cir::CIRStage Stage) {
      mlir::PassManager pm(&MlirCtx);
      PopulateLowering(pm, Stage);
      // Like lowering itself, which verifies once before its passes rather
      // than after each one.
      pm.enableVerifier(cir::direct::verifyLowering());
      (void)mlir::applyPassManagerCLOptions(pm);
      if (pm.run(MlirModule).failed()) {
        CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
        return;
      }
      mlir::OpPrintingFlags Flags;
      Flags.enableDebugInfo(/*enable=*/true, /*prettyForm=*/false);
      MlirModule->print(*OutputStream, Flags);
    };

    // -fclangir-debug-info-at-cirgen: ClangIR written as text carries the
    // debug information the fat object would.
    if (MlirModule && (Action == CIRGenAction::OutputType::EmitCIR ||
                       Action == CIRGenAction::OutputType::EmitMLIR))
      Gen->writeDebugInfoAtCIRGen(MlirModule);

    switch (Action) {
    case CIRGenAction::OutputType::EmitCIR:
      if (OutputStream && MlirModule) {
        mlir::OpPrintingFlags Flags;
        Flags.enableDebugInfo(/*enable=*/true, /*prettyForm=*/false);
        printWithRecordABIFacts(MlirModule, *OutputStream, Flags);
      }
      break;
    case CIRGenAction::OutputType::EmitMLIR:
      if (OutputStream && MlirModule) {
        StringRef EmitMLIRKind = FEOptions.ClangIREmitMLIR;
        // "cir" is the older spelling of "cir-prepare".
        if (EmitMLIRKind == "cir" || EmitMLIRKind == "cir-prepare") {
          // Same as EmitCIR
          mlir::OpPrintingFlags Flags;
          Flags.enableDebugInfo(/*enable=*/true, /*prettyForm=*/false);
          printWithRecordABIFacts(MlirModule, *OutputStream, Flags);
        } else if (EmitMLIRKind == "cir-abi") {
          EmitCIRAt(cir::CIRStage::ABI);
        } else if (EmitMLIRKind == "cir-flat") {
          EmitCIRAt(cir::CIRStage::Flat);
        } else if (EmitMLIRKind == "llvm") {
          // Lower to MLIR LLVM dialect and print
          mlir::PassManager pm(&MlirCtx);
          PopulateLowering(pm, /*StopAt=*/std::nullopt);
          (void)mlir::applyPassManagerCLOptions(pm);
          if (pm.run(MlirModule).failed()) {
            CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
            return;
          }
          MlirModule->print(*OutputStream);
        } else if (EmitMLIRKind == "core") {
          if (FEOptions.ClangIRDirectLowering) {
            CI.getDiagnostics().Report(diag::err_drv_incompatible_options)
                << "-fclangir-direct-lowering" << "-emit-mlir=core";
            return;
          }
          // Lower CIR to MLIR core dialects and print
          mlir::PassManager pm(&MlirCtx);
          if (FEOptions.ClangIRCallConvLowering)
            pm.addPass(mlir::createCallConvLoweringPass());
          pm.addPass(mlir::createSCFPreparePass());
          pm.addPass(cir::createConvertCIRToMLIRPass());
          (void)mlir::applyPassManagerCLOptions(pm);
          if (pm.run(MlirModule).failed()) {
            CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
            return;
          }
          MlirModule->print(*OutputStream);
        }
      }
      break;
    case CIRGenAction::OutputType::EmitLLVM:
    case CIRGenAction::OutputType::EmitBC:
    case CIRGenAction::OutputType::EmitObj:
    case CIRGenAction::OutputType::EmitAssembly: {

      llvm::LLVMContext LLVMCtx;
      bool needsGCOVDebugInfo =
          !CGO.CoverageNotesFile.empty() || !CGO.CoverageDataFile.empty();
      bool DisableDebugInfo =
          CGO.getDebugInfo() == llvm::codegenoptions::NoDebugInfo &&
          !needsGCOVDebugInfo;

      // Set default target CPU and features on the LLVMContext so that
      // LLVM passes that create new functions (e.g., ASan's asan.module_ctor
      // via Function::createWithDefaultAttr) inherit the correct target
      // attributes. Matches OGCG's CodeGenAction.cpp setup.
      const auto &TargetOpts = CI.getTargetOpts();
      LLVMCtx.setDefaultTargetCPU(TargetOpts.CPU);
      LLVMCtx.setDefaultTargetFeatures(llvm::join(TargetOpts.Features, ","));

      LoadLinkModules(LLVMCtx);

      // Capture the opportunity report (evaluate-only aggregate and/or
      // emit-pass-remarks=embed) off the MLIR module before it is lowered and
      // freed; we embed it into the LLVM module below.
      std::string OpportunityReport = takeOpportunityScanReport(MlirModule);

      std::unique_ptr<llvm::Module> LLVMModule;
      // -fclangir-fat-objects: capture the CIR *before* lowering, because
      // lowering mutates the module in place and the code just below frees
      // it outright. Bytecode rather than text -- a container is read by
      // tooling, not people, and the text form of a real TU runs to
      // megabytes.
      std::string EmbeddedCIR;
      // And the bitcode of that CIR lowered as cir-link lowers it, without the
      // CIR inliner, for the link steps that read bitcode rather than CIR (see
      // below).
      std::string FatBitcode;
      // CallConvLowering only ever runs here, in lowering; the flag says
      // whether it runs at all.
      bool runCallConvLowering = FEOptions.ClangIRCallConvLowering;
      // -fclangir-only-objects: an object, or its assembly, with the ClangIR
      // and the bitcode a link resolves symbols from, and no code. Only for
      // an LTO compile: a link uses the native code of an object compiled
      // without LTO, so that compile writes its fat object.
      // -fclangir-fat-objects-debug-info: the fat module waits for the
      // lowering below, whose debug information is recorded on it before it is
      // written.
      bool HarvestDebugInfo = FEOptions.ClangIRFatObjects &&
                              FEOptions.ClangIRFatObjectsDebugInfo &&
                              !DisableDebugInfo;
      // -fclangir-debug-info-at-cirgen: the fat module waits as well, for
      // its debug information is written after every lowering of the context.
      bool DebugInfoAtCIRGen = FEOptions.ClangIRFatObjects &&
                               Gen->hasDebugInfoAtCIRGen() &&
                               !directDebugInfoAtCIRGen();
      mlir::OwningOpRef<mlir::ModuleOp> KeptFatModule;
      bool OnlyObject = FEOptions.ClangIROnlyObjects &&
                        (CGO.PrepareForLTO || CGO.PrepareForThinLTO) &&
                        (Action == CIRGenAction::OutputType::EmitObj ||
                         Action == CIRGenAction::OutputType::EmitAssembly);
      if (FEOptions.ClangIRFatObjects) {
        // On a clone, because the AST attributes have to come off before
        // serializing and the module below is still going to be lowered with
        // them in place.
        mlir::OwningOpRef<mlir::ModuleOp> FatModule(MlirModule.clone());
        // -fclangir-debug-info-at-cirgen: the debug information CIRGen
        // described goes on the fat module only, written below; the object's
        // own module is lowered as it is without the option. When the
        // object's own lowering takes it instead, the fat module is as it is
        // without it.
        if (directDebugInfoAtCIRGen())
          Gen->stripDebugInfoAtCIRGen(*FatModule);
        else
          Gen->stripDebugInfoAtCIRGen(MlirModule);
        // -mllvm -cir-std-tags-fat: the std-library layer's stamps, for the
        // whole-app stage. Written from the AST, which the clone still has,
        // after CXXABI lowering and LoweringPrepare, so they describe the
        // functions the fat ClangIR holds; the object's own module never
        // carries them.
        if (mlir::stdTagsInFatObjects())
          mlir::stampStdTagsForFatObject(*FatModule);
        recordABIFactsForSerialization(*FatModule);
        // Every record of the module's signatures was asked about: an empty
        // table says each passes as a value, where no table says nothing is
        // known.
        if (!(*FatModule)
                 ->hasAttr(cir::CIRDialect::getRecordABIFactsAttrName()))
          (*FatModule)
              ->setAttr(cir::CIRDialect::getRecordABIFactsAttrName(),
                        mlir::DictionaryAttr::get(FatModule->getContext()));
        if (cir::recordLayoutFactsEnabled()) {
          cir::recordLayoutFactsForSerialization(*FatModule);
          cir::recordCopyFactsForSerialization(*FatModule);
          cir::functionABIFactsForSerialization(*FatModule);
        } else {
          // What lowering would get wrong without the facts, so that it can
          // refuse to.
          cir::recordLayoutLossForSerialization(*FatModule);
        }
        Gen->addRecordLocations(*FatModule);
        // The exception mode changes what inline code does -- libc++'s
        // __throw_* helpers throw, or abort under -fno-exceptions, under one
        // name -- so whoever merges this with other TUs needs to know it.
        if (CI.getLangOpts().CPlusPlus && !CI.getLangOpts().CXXExceptions)
          (*FatModule)
              ->setAttr(cir::CIRDialect::getNoCXXExceptionsAttrName(),
                        mlir::UnitAttr::get(FatModule->getContext()));
        // Likewise RTTI: a vtable or std::function policy built without it
        // has a null where a copy built with it points at a type_info.
        if (CI.getLangOpts().CPlusPlus && !CI.getLangOpts().RTTIData)
          (*FatModule)
              ->setAttr(cir::CIRDialect::getNoRTTIAttrName(),
                        mlir::UnitAttr::get(FatModule->getContext()));
        stripASTAttrsForSerialization(*FatModule);
        // CIR's mem2reg drops the variable debug information that lives on
        // the allocas it removes, so a compile that has it is not promoted.
        if (ClangIRFatObjectsPromoteLocals &&
            CGO.getDebugInfo() <= llvm::codegenoptions::DebugLineTablesOnly)
          promoteScalarLocals(*FatModule);
        if (ClangIRFatObjectsSymbolDCE)
          (void)cir::eraseDeadSymbols(*FatModule, /*linkonce=*/false);
        if (HarvestDebugInfo || DebugInfoAtCIRGen) {
          // The bitcode below lowers a copy; this one is written later.
          KeptFatModule = FatModule->clone();
          Gen->stripDebugInfoAtCIRGen(*FatModule);
        } else {
          llvm::raw_string_ostream CIROS(EmbeddedCIR);
          if (mlir::failed(mlir::writeBytecodeToFile(*FatModule, CIROS))) {
            CI.getDiagnostics().Report(diag::err_fe_error_backend)
                << "could not serialize ClangIR for -fclangir-fat-objects";
            return;
          }
        }
        // An object without native code has no reader for this bitcode:
        // a cross-library optimizer runs on the native side of a merge link.
        if (!OnlyObject) {
          // A cross-library optimizer decides what a library keeps exported
          // from the bitcode of its fat objects: what
          // their definitions and the available_externally bodies they call
          // reference. A relink takes this object's CIR and inlines it its own
          // way, so the bitcode has to be that CIR's, before any inlining: the
          // object's own lowering below runs the CIR inliner, and a call it
          // inlines here may stay out of line in the relink, which then needs a
          // symbol Middle stopped exporting. The section is not .llvm.lto,
          // which LLD's --fat-lto-objects would link in place of the native
          // code. A context of its own keeps the object's type names as they
          // were.
          llvm::TimeTraceScope bitcodeScope("Lower fat-object CIR to bitcode");
          // Only this bitcode's symbols are read, which the layout facts do
          // not change: the lowering need not refuse the module for lacking
          // them (cir::checkRecordLayoutFacts).
          (*FatModule)->removeAttr(cir::RecordLayoutLostAttrName);
          llvm::LLVMContext FatLLVMCtx;
          std::unique_ptr<llvm::Module> FatLLVMModule = lowerFromCIRToLLVMIR(
              *FatModule, FatLLVMCtx, /*DisableDebugInfo=*/true,
              /*EnableVerifier=*/false, runCallConvLowering,
              /*RunMem2RegAfterDebugInfo=*/false,
              /*RunMem2RegInLowering=*/false,
              /*reportProfileReadError=*/{}, /*Inliner=*/{},
              keepSourceSlotsInLowering());
          // Without it Middle would read the object's .llvm.lto instead, so
          // fail the compile rather than produce an object it misreads.
          if (!FatLLVMModule) {
            CI.getDiagnostics().Report(diag::err_fe_error_backend)
                << "could not lower ClangIR to bitcode for "
                   "-fclangir-fat-objects";
            return;
          }
          llvm::raw_string_ostream BCOS(FatBitcode);
          llvm::WriteBitcodeToFile(*FatLLVMModule, BCOS);
        }
      }

      {
        llvm::TimeTraceScope cirToLLVMScope("CIR To LLVM Lowering");
        auto reportProfileReadError = [&](llvm::StringRef profilePath,
                                          llvm::StringRef reason) {
          CI.getDiagnostics().Report(diag::err_reading_profile)
              << profilePath << reason;
        };
        if (directDebugInfoAtCIRGen() && !DisableDebugInfo)
          adoptDebugInfoAtCIRGen(MlirModule);
        // An object without native code keeps its module only for the
        // link's symbol resolution, which reads no debug information.
        LLVMModule = lowerFromCIRToLLVMIR(
            MlirModule, LLVMCtx,
            DisableDebugInfo || (OnlyObject && !HarvestDebugInfo),
            !FEOptions.ClangIRDisableCIRVerifier, runCallConvLowering,
            runMem2RegAfterDebugInfo, runMem2RegInLowering,
            reportProfileReadError, Inliner, keepSourceSlotsInLowering());
      }
      if (!LLVMModule) {
        if (!CI.getDiagnostics().hasErrorOccurred())
          CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
        return;
      }

      if (FEOptions.ClangIRClassicDebugTypes && !DisableDebugInfo) {
        llvm::TimeTraceScope classicDebugTypesScope("Classic debug types");
        Gen->emitClassicDebugTypes(CI.getHeaderSearchOpts(),
                                   CI.getPreprocessorOpts(), *LLVMModule);
      }

      if (KeptFatModule) {
        if (HarvestDebugInfo)
          recordDebugInfo(*KeptFatModule, *LLVMModule);
        else
          Gen->writeDebugInfoAtCIRGen(*KeptFatModule);
        llvm::raw_string_ostream CIROS(EmbeddedCIR);
        if (mlir::failed(mlir::writeBytecodeToFile(*KeptFatModule, CIROS))) {
          CI.getDiagnostics().Report(diag::err_fe_error_backend)
              << "could not serialize ClangIR for -fclangir-fat-objects";
          return;
        }
        KeptFatModule = {};
      }
      if (ClangIRReportBytecodeFallback)
        reportBytecodeFallback(CI.getDiagnostics(), EmbeddedCIR);

      // Free the CIR module now — after lowering it is dead and can be very
      // large. The top-level ModuleOp is created via mlir::ModuleOp::create and
      // is not held by any OwningOpRef, so merely dropping the local handle
      // frees nothing; the operations must be erased explicitly. Without this,
      // the CIR stays resident through backend emission (where the global RSS
      // peak occurs), inflating peak memory. Nothing past this point reads the
      // CIR: emitCoverageMapping and populateFunctionSourceLocations use only
      // AST-side data and the LLVM module.
      Gen->releaseModule();
      MlirModule = {};

      if (OnlyObject) {
        LinkInModules(*LLVMModule);
        if (!Gen->emitCoverageMapping(CI.getHeaderSearchOpts(),
                                      CI.getPreprocessorOpts(), *LLVMModule))
          return;
        dropDuplicateModuleFlags(*LLVMModule);
        // The debug information was lowered only to be recorded on the
        // ClangIR; the link reads this bitcode for symbols.
        if (HarvestDebugInfo)
          llvm::StripDebugInfo(*LLVMModule);
        // A fat object's native code references what the code generator
        // adds and the IR does not name, and a whole-app capture records
        // those references. Emulated TLS is one
        // of them: code that reads or writes a thread-local variable calls
        // __emutls_get_address.
        bool CallsEmuTLS =
            CI.getCodeGenOpts().EmulatedTLS &&
            llvm::any_of(LLVMModule->globals(),
                         [](const llvm::GlobalVariable &GV) {
                           return GV.isThreadLocal() && !GV.use_empty();
                         });
        if (FEOptions.ClangIRSymtabObjects)
          keepOnlySymbols(*LLVMModule);
        std::string LTOBitcode;
        {
          llvm::TimeTraceScope bitcodeScope(
              "Write ClangIR-only object bitcode");
          LTOBitcode = writeLTOBitcode(*LLVMModule, CI.getCodeGenOpts());
        }
        // The object holds sections and no code: a module with nothing but
        // the embedded buffers, generated without the optimization pipeline
        // or the fat-LTO embedding the command line asks for.
        llvm::Module Carrier(LLVMModule->getModuleIdentifier(), LLVMCtx);
        Carrier.setTargetTriple(LLVMModule->getTargetTriple());
        Carrier.setDataLayout(LLVMModule->getDataLayout());
        // The object keeps the emulated TLS reference undefined.
        if (CallsEmuTLS)
          Carrier.appendModuleInlineAsm(".globl __emutls_get_address");
        LLVMModule.reset();
        llvm::embedBufferInModule(
            Carrier, llvm::MemoryBufferRef(LTOBitcode, "ModuleData"),
            ".llvm.lto");
        llvm::embedBufferInModule(
            Carrier, llvm::MemoryBufferRef(EmbeddedCIR, "ClangIR"), ".cir");
        embedOpportunityScanReport(Carrier, OpportunityReport);
        if (llvm::StringRef Report = CI.getStdLibStatsReport(); !Report.empty())
          llvm::embedBufferInModule(
              Carrier, llvm::MemoryBufferRef(Report, "stdlib.stats"),
              ".stdlib_stats");
        CodeGenOptions CarrierOpts = CI.getCodeGenOpts();
        CarrierOpts.FatLTO = false;
        CarrierOpts.PrepareForLTO = false;
        CarrierOpts.PrepareForThinLTO = false;
        CarrierOpts.DisableLLVMPasses = true;
        llvm::TimeTraceScope llvmBackendScope("LLVM Backend Emission");
        if (!emitBackendOutputWithDiagnosticHandler(
                CI, CarrierOpts, C.getTargetInfo().getDataLayoutString(),
                &Carrier, getBackendActionFromOutputType(Action), FS,
                std::move(OutputStream), &C, Gen.get()))
          return;
        break;
      }

      // Embed the opportunity report (no-op when empty) into the
      // .cir_opportunity section so it rides along with the object.
      embedOpportunityScanReport(*LLVMModule, OpportunityReport);

      LinkInModules(*LLVMModule);

      // Embed the -fstd-lib-stats=embed report (if any) in a dedicated
      // section of the output object as an @llvm.embedded.object global, so
      // that it can be harvested from the per-TU .o files of a whole-app
      // build.
      //
      // NOTE: embedBufferInModule tags the global with !exclude, so the
      // section comes out SHF_EXCLUDE and the linker drops it. That keeps the
      // linked artifact clean, but it also means the report never reaches the
      // .so: harvest it from the per-TU .o files.
      // Same mechanism, and the same caveat as the stats section above: the
      // global is tagged !exclude, so the section is SHF_EXCLUDE and the
      // linker drops it. That is the intent -- the CIR is harvested from the
      // per-TU .o files, which is exactly what a fat-object link-time
      // pipeline consumes, and the shipped .so stays clean.
      if (!EmbeddedCIR.empty())
        llvm::embedBufferInModule(
            *LLVMModule, llvm::MemoryBufferRef(EmbeddedCIR, "ClangIR"), ".cir");
      if (!FatBitcode.empty())
        llvm::embedBufferInModule(
            *LLVMModule, llvm::MemoryBufferRef(FatBitcode, "ClangIR-bitcode"),
            ".llvm.cir.bitcode");

      if (llvm::StringRef Report = CI.getStdLibStatsReport(); !Report.empty())
        llvm::embedBufferInModule(*LLVMModule,
                                  llvm::MemoryBufferRef(Report, "stdlib.stats"),
                                  ".stdlib_stats");

      if (!Gen->emitCoverageMapping(CI.getHeaderSearchOpts(),
                                    CI.getPreprocessorOpts(), *LLVMModule))
        return;

      BackendAction BEAction = getBackendActionFromOutputType(Action);
      {
        llvm::TimeTraceScope llvmBackendScope("LLVM Backend Emission");
        // Schedule the stale-personality stripper at OptimizerLast — after
        // LLVM EH simplification has had a chance to remove invokes.
        registerCIRPersonalityCleanup(CI.getCodeGenOpts());
        if (!emitBackendOutputWithDiagnosticHandler(
                CI, CI.getCodeGenOpts(),
                C.getTargetInfo().getDataLayoutString(), LLVMModule.get(),
                BEAction, FS, std::move(OutputStream), &C, Gen.get()))
          return;
      }
      break;
    }
    }
  }

  void LoadLinkModules(llvm::LLVMContext &LLVMCtx) {
    for (const CodeGenOptions::BitcodeFileToLink &F :
         CI.getCodeGenOpts().LinkBitcodeFiles) {
      auto BCBuf = CI.getFileManager().getBufferForFile(F.Filename);
      if (!BCBuf) {
        CI.getDiagnostics().Report(diag::err_cannot_open_file)
            << F.Filename << BCBuf.getError().message();
        LinkModules.clear();
        return;
      }

      Expected<std::unique_ptr<llvm::Module>> ModuleOrErr =
          getOwningLazyBitcodeModule(std::move(*BCBuf), LLVMCtx);
      if (!ModuleOrErr) {
        handleAllErrors(ModuleOrErr.takeError(), [&](llvm::ErrorInfoBase &EIB) {
          CI.getDiagnostics().Report(diag::err_cannot_open_file)
              << F.Filename << EIB.message();
        });
        LinkModules.clear();
        return;
      }
      LinkModules.push_back({std::move(ModuleOrErr.get()), F.PropagateAttrs,
                             F.Internalize, F.LinkFlags});
    }
  }

  void LinkInModules(llvm::Module &M) {
    for (auto &LM : LinkModules) {
      if (LM.PropagateAttrs)
        for (llvm::Function &F : *LM.Module) {
          if (F.isIntrinsic())
            continue;
          CodeGen::mergeDefaultFunctionDefinitionAttributes(
              F, CI.getCodeGenOpts(), CI.getLangOpts(), CI.getTargetOpts(),
              LM.Internalize);
        }
      bool Err;
      if (LM.Internalize) {
        Err = llvm::Linker::linkModules(
            M, std::move(LM.Module), LM.LinkFlags,
            [](llvm::Module &M, const llvm::StringSet<> &GVS) {
              llvm::internalizeModule(M, [&GVS](const llvm::GlobalValue &GV) {
                return !GV.hasName() || (GVS.count(GV.getName()) == 0);
              });
            });
      } else {
        Err = llvm::Linker::linkModules(M, std::move(LM.Module), LM.LinkFlags);
      }
      if (Err) {
        CI.getDiagnostics().Report(diag::err_fe_linking_module)
            << M.getModuleIdentifier();
        return;
      }
    }
  }

  void HandleTagDeclDefinition(TagDecl *D) override {
    PrettyStackTraceDecl CrashInfo(D, SourceLocation(),
                                   Context->getSourceManager(),
                                   "CIR generation of declaration");
    Gen->HandleTagDeclDefinition(D);
  }

  void HandleTagDeclRequiredDefinition(const TagDecl *D) override {
    Gen->HandleTagDeclRequiredDefinition(D);
  }

  void CompleteTentativeDefinition(VarDecl *D) override {
    Gen->CompleteTentativeDefinition(D);
  }

  void HandleVTable(CXXRecordDecl *RD) override { Gen->HandleVTable(RD); }
};
} // namespace cir

void CIRGenConsumer::anchor() {}

CIRGenAction::CIRGenAction(OutputType Act, mlir::MLIRContext *MLIRCtx)
    : OwnedMLIRCtx(MLIRCtx ? nullptr : std::make_unique<mlir::MLIRContext>()),
      MLIRCtx(MLIRCtx ? MLIRCtx : OwnedMLIRCtx.get()), Action(Act) {}

CIRGenAction::~CIRGenAction() { MLIRMod.release(); }

static std::unique_ptr<raw_pwrite_stream>
getOutputStream(CompilerInstance &CI, StringRef InFile,
                CIRGenAction::OutputType Action) {
  switch (Action) {
  case CIRGenAction::OutputType::EmitAssembly:
    return CI.createDefaultOutputFile(false, InFile, "s");
  case CIRGenAction::OutputType::EmitCIR:
    return CI.createDefaultOutputFile(false, InFile, "cir");
  case CIRGenAction::OutputType::EmitMLIR:
    return CI.createDefaultOutputFile(false, InFile, "mlir");
  case CIRGenAction::OutputType::EmitLLVM:
    return CI.createDefaultOutputFile(false, InFile, "ll");
  case CIRGenAction::OutputType::EmitBC:
    return CI.createDefaultOutputFile(true, InFile, "bc");
  case CIRGenAction::OutputType::EmitObj:
    return CI.createDefaultOutputFile(true, InFile, "o");
  }
  llvm_unreachable("Invalid CIRGenAction::OutputType");
}

std::unique_ptr<ASTConsumer>
CIRGenAction::CreateASTConsumer(CompilerInstance &CI, StringRef InFile) {
  std::unique_ptr<llvm::raw_pwrite_stream> Out = CI.takeOutputStream();

  if (!Out)
    Out = getOutputStream(CI, InFile, Action);

  CoverageSourceInfo *CoverageInfo = nullptr;
  if (CI.getCodeGenOpts().CoverageMapping)
    CoverageInfo = CodeGen::CoverageMappingModuleGen::setUpCoverageCallbacks(
        CI.getPreprocessor());

  auto Result = std::make_unique<cir::CIRGenConsumer>(
      Action, CI, CI.getCodeGenOpts(), std::move(Out), CoverageInfo);

  return Result;
}

void CIRGenAction::ExecuteAction() {
  if (getCurrentFileKind().getLanguage() != Language::CIR) {
    this->ASTFrontendAction::ExecuteAction();
    return;
  }

  // If this is a CIR file, we have to treat it specially.
  CompilerInstance &CI = getCompilerInstance();
  auto &CodeGenOpts = CI.getCodeGenOpts();

  if (CodeGenOpts.CoverageMapping) {
    unsigned diagID = CI.getDiagnostics().getCustomDiagID(
        DiagnosticsEngine::Error, "ClangIR code gen Not Yet Implemented: %0");
    CI.getDiagnostics().Report(diagID)
        << "source-based coverage mapping (-fcoverage-mapping) for .cir input";
    return;
  }

  // Get the output stream.
  std::unique_ptr<raw_pwrite_stream> OS = CI.takeOutputStream();
  if (!OS)
    OS = getOutputStream(CI, getCurrentFileOrBufferName(), Action);
  if (!OS)
    return;

  // Read the input file.
  SourceManager &SM = CI.getSourceManager();
  FileID FID = SM.getMainFileID();
  std::optional<llvm::MemoryBufferRef> MainFile = SM.getBufferOrNone(FID);
  if (!MainFile)
    return;

  // Set up the MLIR context and register CIR dialect.
  MLIRCtx->loadDialect<cir::CIRDialect>();
  MLIRCtx->loadDialect<mlir::DLTIDialect>();

  // Create a source manager for the MLIR parser.
  llvm::SourceMgr SrcMgr;
  SrcMgr.AddNewSourceBuffer(
      llvm::MemoryBuffer::getMemBuffer(MainFile->getBuffer(),
                                       MainFile->getBufferIdentifier()),
      llvm::SMLoc());

  // Parse the CIR module.
  mlir::ParserConfig Config(MLIRCtx);
  mlir::OwningOpRef<mlir::ModuleOp> MlirModule =
      mlir::parseSourceFile<mlir::ModuleOp>(SrcMgr, Config);
  if (!MlirModule) {
    CI.getDiagnostics().Report(diag::err_fe_unable_to_open_output)
        << getCurrentFileOrBufferName() << "failed to parse CIR";
    return;
  }

  // Lower from CIR to LLVM IR.
  llvm::LLVMContext LLVMCtx;
  bool needsGCOVDebugInfo = !CodeGenOpts.CoverageNotesFile.empty() ||
                            !CodeGenOpts.CoverageDataFile.empty();
  bool DisableDebugInfo =
      CodeGenOpts.getDebugInfo() == llvm::codegenoptions::NoDebugInfo &&
      !needsGCOVDebugInfo;

  // Set default target CPU and features on the LLVMContext so that
  // LLVM passes that create new functions (e.g., ASan's asan.module_ctor
  // via Function::createWithDefaultAttr) inherit the correct target
  // attributes. Matches OGCG's CodeGenAction.cpp setup.
  const auto &TargetOpts = CI.getTargetOpts();
  LLVMCtx.setDefaultTargetCPU(TargetOpts.CPU);
  LLVMCtx.setDefaultTargetFeatures(llvm::join(TargetOpts.Features, ","));

  std::unique_ptr<llvm::Module> LLVMModule;
  {
    llvm::TimeTraceScope cirToLLVMScope("CIR To LLVM Lowering");
    auto reportProfileReadError = [&](llvm::StringRef profilePath,
                                      llvm::StringRef reason) {
      CI.getDiagnostics().Report(diag::err_reading_profile)
          << profilePath << reason;
    };
    // The pipeline schedules what the input still needs by the stage it
    // records; CIR written by hand records none and gets every step.
    LLVMModule = lowerFromCIRToLLVMIR(
        *MlirModule, LLVMCtx, DisableDebugInfo,
        !CI.getFrontendOpts().ClangIRDisableCIRVerifier,
        CI.getFrontendOpts().ClangIRCallConvLowering,
        /*RunMem2RegAfterDebugInfo=*/false,
        /*RunMem2RegInLowering=*/false, reportProfileReadError);
  }
  // A pass that fails reports through MLIR's diagnostics, which the
  // DiagnosticsEngine does not count; without an error of its own the
  // compile would succeed with an empty output.
  if (!LLVMModule) {
    if (!CI.getDiagnostics().hasErrorOccurred())
      CI.getDiagnostics().Report(diag::err_cir_to_cir_transform_failed);
    return;
  }

  // If the parsed .cir carried an embedded opportunity report (e.g. it was
  // produced by -emit-cir under -fclangir-opt-evaluate-only or
  // -fclangir-emit-pass-remarks=embed), forward it into the .cir_opportunity
  // section of the emitted object.
  embedOpportunityScanReport(*LLVMModule,
                             takeOpportunityScanReport(*MlirModule));

  BackendAction BEAction = getBackendActionFromOutputType(Action);
  {
    llvm::TimeTraceScope llvmBackendScope("LLVM Backend Emission");
    // Schedule the stale-personality stripper at OptimizerLast — after LLVM
    // EH simplification has had a chance to remove invokes.
    registerCIRPersonalityCleanup(CI.getCodeGenOpts());
    if (!emitBackendOutputWithDiagnosticHandler(
            CI, CI.getCodeGenOpts(), CI.getTarget().getDataLayoutString(),
            LLVMModule.get(), BEAction, CI.getVirtualFileSystemPtr(),
            std::move(OS)))
      return;
  }
}

void cir::EmitAssemblyAction::anchor() {}
cir::EmitAssemblyAction::EmitAssemblyAction(mlir::MLIRContext *MLIRCtx)
    : CIRGenAction(OutputType::EmitAssembly, MLIRCtx) {}

void cir::EmitCIRAction::anchor() {}
cir::EmitCIRAction::EmitCIRAction(mlir::MLIRContext *MLIRCtx)
    : CIRGenAction(OutputType::EmitCIR, MLIRCtx) {}

void cir::EmitMLIRAction::anchor() {}
cir::EmitMLIRAction::EmitMLIRAction(mlir::MLIRContext *MLIRCtx)
    : CIRGenAction(OutputType::EmitMLIR, MLIRCtx) {}

void cir::EmitLLVMAction::anchor() {}
cir::EmitLLVMAction::EmitLLVMAction(mlir::MLIRContext *MLIRCtx)
    : CIRGenAction(OutputType::EmitLLVM, MLIRCtx) {}

void cir::EmitBCAction::anchor() {}
cir::EmitBCAction::EmitBCAction(mlir::MLIRContext *MLIRCtx)
    : CIRGenAction(OutputType::EmitBC, MLIRCtx) {}

void cir::EmitObjAction::anchor() {}
cir::EmitObjAction::EmitObjAction(mlir::MLIRContext *MLIRCtx)
    : CIRGenAction(OutputType::EmitObj, MLIRCtx) {}
