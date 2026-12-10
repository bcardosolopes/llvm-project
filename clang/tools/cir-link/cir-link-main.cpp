//===- cir-link-main.cpp - The cir-link command line ----------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Links the CIR files and fat objects it is given with cir::linkModules
// (cir-link.cpp) and writes the merged module, as CIR or lowered to LLVM IR.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/CIRPassRemarks.h"
#include "clang/CIR/Dialect/Transforms/OptKnobs.h"
#include "clang/CIR/Link/CIRLink.h"
#include "clang/CIR/LowerToLLVM.h"

#include "mlir/Bytecode/BytecodeWriter.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/IR/MLIRContext.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/ThreadPool.h"
#include "llvm/Support/TimeProfiler.h"
#include "llvm/Support/ToolOutputFile.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

#include <optional>
#include <vector>

using namespace mlir;
using namespace llvm;

static cl::list<std::string> inputFilenames(cl::Positional, cl::OneOrMore,
                                            cl::desc("<input cir files>"));

static cl::opt<std::string> outputFilename("o", cl::desc("Output filename"),
                                           cl::value_desc("filename"),
                                           cl::init("-"));

static cl::opt<bool>
    emitBytecode("emit-bytecode",
                 cl::desc("Write the merged module as MLIR bytecode (default: "
                          "whatever the inputs were)"),
                 cl::init(false));

// clang's -fclangir-inline, for the lowering of the merged module; the
// relink's driver passes it on through cir-link-wrapper.
static cl::opt<bool>
    runInliner("inline", cl::desc("Run the CIR inliner when lowering the "
                                  "merged module (-fclangir-inline)"));
static cl::opt<unsigned> inlineThreshold(
    "cir-inline-threshold",
    cl::desc("Threshold for --inline (-fclangir-inline-threshold=); the "
             "inliner's own when not given"));

static cl::opt<unsigned> partitions(
    "partitions",
    cl::desc("Lower the merged module in this many pieces, in parallel, after "
             "the inliner; piece 0 goes to -o and piece N to <-o>.N, for a "
             "regular LTO link to take together"),
    cl::init(1));

static cir::InlinerOptions getInlinerOptions() {
  cir::InlinerOptions options;
  options.enabled = runInliner;
  if (inlineThreshold.getNumOccurrences())
    options.threshold = inlineThreshold;
  return options;
}

static cl::opt<bool> internalize(
    "internalize",
    cl::desc("After merging, give internal linkage to every definition that is "
             "not named by --keep, so the optimizer may delete or specialize "
             "it"),
    cl::init(false));

static cl::list<std::string>
    keepSymbols("keep",
                cl::desc("Symbol to keep externally visible under "
                         "--internalize (repeatable)"),
                cl::value_desc("symbol"));

static cl::opt<std::string> keepListFile(
    "keep-list",
    cl::desc("File of symbol names, one per line, to keep externally visible"),
    cl::value_desc("filename"));

static cl::opt<std::string> sharedLibrarySymbols(
    "shared-library-symbols",
    cl::desc("File naming, one per line, the symbols the link's shared "
             "libraries define. A linkonce global another input declares is "
             "deferred to its owner only if the owner is one of them"),
    cl::value_desc("filename"), cl::init(""));

static cl::opt<std::string> exportedSymbols(
    "exported-symbols",
    cl::desc("File naming, one per line, the symbols the link exports by "
             "name, as its version script's global list does. A linkonce "
             "global named there keeps its definition instead of deferring "
             "to an owner in a shared library"),
    cl::value_desc("filename"), cl::init(""));

// Where the time goes is not guessable from the outside, and a symbol profile
// answers a different question: it says which *function* is hot, not which
// phase of the link that function was serving. Parsing, record unification and
// the bytecode transfer all bottom out in the same MLIR uniquing code, so a
// profile attributes all three to one place.
static cl::opt<cir::LTOBitcodeOptions::Kind> lto(
    "lto",
    cl::desc("The kind of LTO link the merged module is joining. It is written "
             "the way clang writes bitcode for that kind of link, so it agrees "
             "with the objects it was merged from. The build knows this; "
             "nothing here can work it out"),
    cl::init(cir::LTOBitcodeOptions::Kind::None),
    cl::values(
        clEnumValN(cir::LTOBitcodeOptions::Kind::Full, "full", "regular LTO"),
        clEnumValN(cir::LTOBitcodeOptions::Kind::Thin, "thin", "ThinLTO")));

static cl::opt<bool> splitLTOUnit(
    "split-lto-unit",
    cl::desc("clang's -fsplit-lto-unit, including when it is defaulted on by "
             "-fwhole-program-vtables or CFI. Only affects -lto=thin: for "
             "regular LTO clang writes EnableSplitLTOUnit=1 regardless"),
    cl::init(false));

static cl::opt<std::string> targetTriple(
    "target",
    cl::desc("Target triple to give the merged module when it has none, or to "
             "override the one it has"),
    cl::value_desc("triple"), cl::init(""));

static cl::opt<bool> emitLLVM(
    "emit-llvm",
    cl::desc("Lower the merged module to LLVM IR and write that instead of "
             "CIR. Writes bitcode unless -emit-llvm-text is given"),
    cl::init(false));

static cl::opt<bool>
    emitLLVMText("emit-llvm-text",
                 cl::desc("With -emit-llvm, write textual LLVM IR instead of "
                          "bitcode. For reading, not for feeding to anything"),
                 cl::init(false));

static cl::opt<std::string> emitCIRPath(
    "emit-cir",
    cl::desc("Also write the merged CIR module here. A side output for looking "
             "at, off the path the pipeline takes"),
    cl::value_desc("filename"), cl::init(""));

static cl::opt<unsigned> jobs(
    "j",
    cl::desc("How many inputs to prepare and transfer at once (0: pick from "
             "the hardware, capped). Each one in flight costs the memory of a "
             "parsed module, so this trades peak RSS for wall time"),
    cl::value_desc("n"), cl::init(0));

static cl::opt<bool>
    timeTrace("time-trace", cl::desc("Write a Chrome trace of the link phases"),
              cl::init(false));

// What a whole-app ClangIR entry asks of the link: each input's
// functions keep the input's own debug compile unit.
static cl::opt<bool> compileUnitPerInput(
    "compile-unit-per-input",
    cl::desc("Give the functions of each input the input's own debug "
             "compile unit"),
    cl::init(false), cl::Hidden);

static cl::opt<bool> mergeNoExceptionsInlines(
    "merge-no-exceptions-inlines",
    cl::desc("Where inputs built with and without C++ exceptions both define a "
             "hidden inline function, keep the exception-enabled definition "
             "for every caller instead of keeping the other one apart as "
             "<name>.cirlink.noexcept"),
    cl::init(false));

static cl::opt<std::string> timeTraceFile(
    "time-trace-file",
    cl::desc("Where to write the -time-trace output (default: the output file "
             "with .time-trace.json appended)"),
    cl::value_desc("filename"), cl::init(""));

static cl::opt<unsigned> timeTraceGranularity(
    "time-trace-granularity",
    cl::desc("Minimum time in microseconds for an event to be recorded"),
    cl::init(500));

/// The location of a whole file, as the MLIR parser gives one.
static mlir::Location fileLoc(MLIRContext *context, StringRef filename) {
  return mlir::FileLineColLoc::get(context, filename, 0, 0);
}

/// Opens `path` for writing, reporting a failure at it.
static std::unique_ptr<llvm::ToolOutputFile> openOutput(MLIRContext &context,
                                                        StringRef path) {
  std::error_code ec;
  auto file =
      std::make_unique<llvm::ToolOutputFile>(path, ec, llvm::sys::fs::OF_None);
  if (!ec)
    return file;
  mlir::emitError(fileLoc(&context, path))
      << "cannot open for writing: " << ec.message();
  return nullptr;
}

int main(int argc, char **argv) {
  InitLLVM y(argc, argv);
  // Writing a module's bitcode for LTO builds its symbol table, which parses
  // file-scope asm (ModuleSymbolTable) and so needs the target's asm parser;
  // without one a module with any -- libearlystartup.so has some -- asserts.
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();
  // For --passes: what parsePassPipeline can name.
  mlir::registerCIRPasses();
  cl::ParseCommandLineOptions(argc, argv, "CIR module linker\n");

  if (timeTrace)
    llvm::timeTraceProfilerInitialize(timeTraceGranularity, "cir-link");
  // The trace has to be written even on the error paths, which return from a
  // dozen places, and it is the failing run whose timings are most worth
  // having.
  auto writeTimeTrace = llvm::make_scope_exit([&] {
    if (!llvm::timeTraceProfilerEnabled())
      return;
    std::string path = timeTraceFile;
    if (path.empty())
      path = (outputFilename == "-" ? std::string("cir-link")
                                    : std::string(outputFilename)) +
             ".time-trace.json";
    // Not through the shared context's diagnostics: the context is gone by
    // now when the link lowers to LLVM IR.
    if (llvm::Error err = llvm::timeTraceProfilerWrite(path, outputFilename))
      llvm::WithColor::warning() << "could not write the time trace: "
                                 << llvm::toString(std::move(err)) << "\n";
    llvm::timeTraceProfilerCleanup();
  });

  DialectRegistry registry;
  cir::registerLinkDialects(registry);

  // One context for every input. This is what makes identified records unify
  // across translation units instead of being duplicated per input.
  // Held in an optional so it can be destroyed while main is still running:
  // once the module has been lowered, every byte the MLIR context is holding
  // is dead, and it is holding a lot of them.
  //
  // Its thread pool is as wide as the input window (-j, else 16), not the
  // machine: on libarmerged a 96-wide pool spent over a thousand CPU-seconds
  // contending on the context's locks in the parallel passes, for no wall time
  // a 16-wide one does not also get. Declared first, as the context uses it to
  // the end.
  std::optional<llvm::DefaultThreadPool> threadPool;
  std::optional<MLIRContext> contextStorage;
  contextStorage.emplace(registry, MLIRContext::Threading::DISABLED);
  if (jobs != 1) {
    threadPool.emplace(llvm::hardware_concurrency(jobs ? jobs : 16));
    contextStorage->setThreadPool(*threadPool);
  }
  MLIRContext &context = *contextStorage;
  // What the link reports, it reports as MLIR diagnostics on this context,
  // with the source line shown where the file can be read. Dropped with the
  // context.
  llvm::SourceMgr sourceMgr;
  std::optional<mlir::SourceMgrDiagnosticHandler> diagnostics;
  diagnostics.emplace(sourceMgr, &context);
  context.loadAllAvailableDialects();
  context.allowUnregisteredDialects(false);

  // Only the shared context needs the LLVM IR translation interfaces, and only
  // when we are going to use them. Putting them in the registry the per-input
  // contexts are built from would make all of those load every dialect that
  // has a translation, hundreds of times over, for nothing.
  if (emitLLVM) {
    DialectRegistry translations;
    cir::registerCIRToLLVMIRTranslations(translations);
    context.appendDialectRegistry(translations);
    context.loadAllAvailableDialects();
  }

  std::vector<cir::LinkInput> inputs;
  for (const std::string &filename : inputFilenames)
    inputs.push_back({filename, std::nullopt});
  cir::LinkOptions options;
  options.internalize = internalize;
  options.keepSymbols.assign(keepSymbols.begin(), keepSymbols.end());
  options.keepListFile = keepListFile;
  options.sharedLibrarySymbols = sharedLibrarySymbols;
  options.exportedSymbols = exportedSymbols;
  options.jobs = jobs;
  options.timeTraceGranularity = timeTraceGranularity;
  options.outputName = outputFilename;
  options.compileUnitPerInput = compileUnitPerInput;
  options.mergeNoExceptionsInlines = mergeNoExceptionsInlines;
  FailureOr<cir::LinkResult> linked =
      cir::linkModules(context, registry, inputs, options);
  if (failed(linked))
    return 1;
  OwningOpRef<ModuleOp> merged = std::move(linked->module);
  bool inputWasBytecode = linked->inputsWereBytecode;
  std::string inputReports = std::move(linked->inputReports);
  // As a whole-app ClangIR entry: the inputs' compile unit lists
  // (-fclangir-fat-objects-debug-info, -fclangir-debug-info-at-cirgen) as the
  // module's llvm.dbg.cu, which the translation writes.
  if (compileUnitPerInput)
    if (mlir::Attribute lists =
            merged->getOperation()->removeAttr("cir.debug_cu_lists"))
      merged->getOperation()->setAttr(
          mlir::LLVM::LLVMDialect::getDebugCompileUnitsAttrName(), lists);

  llvm::TimeTraceScope writeOutputScope("writeOutput");
  auto output = openOutput(context, outputFilename);
  if (!output)
    return 1;

  // The output follows the input unless asked otherwise. The .cir section of a
  // fat object is bytecode, so the real link -- hundreds of objects in, one
  // module out -- was converting bytecode to text for the next stage to parse
  // straight back, which on one library meant writing 718 MB where 83 MB says
  // the same thing.
  //
  // And it did not say the same thing. The printer omits locations unless told
  // not to, so every source location in the program was dropped at this seam
  // and the next stage attributed all of it to the merged file: the annotation
  // strings in the lowered module named `merged.cir` instead of the file the
  // annotation came from. Locations are what CIR builds debug info out of, so
  // this is the seam that has to be lossless, not merely small.
  bool writeAsBytecode = emitBytecode.getNumOccurrences()
                             ? emitBytecode.getValue()
                             : inputWasBytecode;

  // Lowering happens here rather than in another process reading this file
  // back. The merged module is already in memory and already correct; writing
  // it out so cir-translate could parse it again moved 83 MB of bytecode one
  // way and 548 MB of textual LLVM IR the other, and carried nothing across
  // the boundary that was not already on this side of it.
  //
  // The merged CIR is still available with -emit-cir, because being able to
  // look at it is worth keeping. It is just not how the pipeline moves.
  if (emitLLVM) {
    std::optional<StringRef> requestedTriple;
    if (targetTriple.getNumOccurrences() > 0)
      requestedTriple = StringRef(targetTriple);
    FailureOr<cir::InlinerOptions> inliner = cir::runLinkPostInlinePasses(
        *merged, context, requestedTriple, getInlinerOptions());
    if (failed(inliner))
      return 1;

    // The merged object replaces the inputs on the link line, so it carries
    // their optimization reports, followed by the counters of the passes run
    // here, for the linker's --cir-opt-stats and --cir-opt-remarks.
    std::string report = inputReports;
    if (cir::linkRunsPasses())
      report += cir::buildOptAggregateReport(cir::OptKnobs::fromModule(*merged),
                                             /*evaluateOnly=*/false, "link");
    auto embedReport = [&](llvm::Module &module) {
      if (!report.empty())
        llvm::embedBufferInModule(
            module, llvm::MemoryBufferRef(report, "cir.opportunity"),
            ".cir_opportunity");
    };

    if (!emitCIRPath.empty()) {
      llvm::TimeTraceScope sideScope("writeSideCIR");
      auto side = openOutput(context, emitCIRPath);
      if (!side)
        return 1;
      if (writeAsBytecode) {
        if (failed(writeBytecodeToFile(*merged, side->os()))) {
          mlir::emitError(fileLoc(&context, emitCIRPath))
              << "cannot write bytecode";
          return 1;
        }
      } else {
        merged->print(side->os(),
                      mlir::OpPrintingFlags().enableDebugInfo(/*enable=*/true));
        side->os() << "\n";
      }
      side->keep();
    }

    if (partitions > 1) {
      // Each piece is written by the thread that lowered it, as soon as it is
      // lowered: piece 0 to the output already open, the others next to it.
      auto writePiece = [&](unsigned piece, llvm::Module &module) {
        llvm::TimeTraceScope writeScope("writeLLVMIR");
        std::unique_ptr<ToolOutputFile> pieceOutput;
        raw_ostream *os = &output->os();
        if (piece != 0) {
          pieceOutput = openOutput(
              context, (Twine(outputFilename) + "." + Twine(piece)).str());
          if (!pieceOutput)
            return failure();
          os = &pieceOutput->os();
        } else {
          embedReport(module);
        }
        if (emitLLVMText)
          module.print(*os, nullptr);
        else
          cir::writeLLVMModuleBitcode(
              module, *os, {/*kind=*/lto, /*splitLTOUnit=*/splitLTOUnit});
        if (pieceOutput)
          pieceOutput->keep();
        return success();
      };
      llvm::TimeTraceScope lowerScope("lowerToLLVMIR");
      if (failed(cir::lowerCIRModuleToLLVMIRInPartitions(
              *merged, requestedTriple, *inliner, partitions, writePiece))) {
        mlir::emitError(fileLoc(&context, outputFilename))
            << "cannot lower the merged module to LLVM IR";
        return 1;
      }
      output->keep();
      return 0;
    }

    llvm::LLVMContext llvmContext;
    std::unique_ptr<llvm::Module> llvmModule;
    {
      llvm::TimeTraceScope lowerScope("lowerToLLVMIR");
      llvmModule = cir::lowerCIRModuleToLLVMIR(*merged, llvmContext,
                                               requestedTriple, *inliner);
    }
    if (!llvmModule) {
      mlir::emitError(fileLoc(&context, outputFilename))
          << "cannot lower the merged module to LLVM IR";
      return 1;
    }

    // CIR is finished with, so it goes now rather than at exit. The module has
    // to be released before the context that uniqued everything in it, and the
    // context is much the larger of the two: every type and attribute the link
    // ever created is still sitting in its allocator.
    {
      llvm::TimeTraceScope dropScope("dropCIR");
      merged = OwningOpRef<ModuleOp>();
      diagnostics.reset();
      contextStorage.reset();
    }

    embedReport(*llvmModule);
    llvm::TimeTraceScope writeLLScope("writeLLVMIR");
    if (emitLLVMText)
      llvmModule->print(output->os(), nullptr);
    else
      cir::writeLLVMModuleBitcode(
          *llvmModule, output->os(),
          {/*kind=*/lto, /*splitLTOUnit=*/splitLTOUnit});
    output->keep();
    return 0;
  }

  if (writeAsBytecode) {
    if (failed(writeBytecodeToFile(*merged, output->os()))) {
      mlir::emitError(fileLoc(&context, outputFilename))
          << "cannot write bytecode";
      return 1;
    }
  } else {
    // Text is now a debugging format rather than a pipeline one, and a
    // debugging format that silently discards where everything came from is
    // worse than a slow one.
    merged->print(output->os(),
                  mlir::OpPrintingFlags().enableDebugInfo(/*enable=*/true));
    output->os() << "\n";
  }
  output->keep();
  return 0;
}
