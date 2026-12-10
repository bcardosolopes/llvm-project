//===- FrontendOptions.h ----------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_FRONTEND_FRONTENDOPTIONS_H
#define LLVM_CLANG_FRONTEND_FRONTENDOPTIONS_H

#include "clang/AST/ASTDumperUtils.h"
#include "clang/Basic/LangStandard.h"
#include "clang/Frontend/CommandLineSourceLoc.h"
#include "clang/Sema/CodeCompleteOptions.h"
#include "clang/Serialization/ModuleFileExtension.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/MemoryBuffer.h"
#include <cassert>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace llvm {

class MemoryBuffer;

} // namespace llvm

namespace clang {

namespace frontend {

enum ActionKind {
  /// Parse ASTs and list Decl nodes.
  ASTDeclList,

  /// Parse ASTs and dump them.
  ASTDump,

  /// Parse ASTs and print them.
  ASTPrint,

  /// Parse ASTs and view them in Graphviz.
  ASTView,

  /// Dump the compiler configuration.
  DumpCompilerOptions,

  /// Dump out raw tokens.
  DumpRawTokens,

  /// Dump out preprocessed tokens.
  DumpTokens,

  /// Emit a .s file.
  EmitAssembly,

  /// Emit a .bc file.
  EmitBC,

  /// Translate input source into HTML.
  EmitHTML,

  /// Emit a .cir file
  EmitCIR,

  /// Emit MLIR output
  EmitMLIR,

  /// Emit a .ll file.
  EmitLLVM,

  /// Generate LLVM IR, but do not emit anything.
  EmitLLVMOnly,

  /// Generate machine code, but don't emit anything.
  EmitCodeGenOnly,

  /// Emit a .o file.
  EmitObj,

  // Extract API information
  ExtractAPI,

  /// Parse and apply any fixits to the source.
  FixIt,

  /// Generate pre-compiled module from a module map.
  GenerateModule,

  /// Generate pre-compiled module from a standard C++ module interface unit.
  GenerateModuleInterface,

  /// Generate reduced module interface for a standard C++ module interface
  /// unit.
  GenerateReducedModuleInterface,

  /// Generate a C++20 header unit module from a header file.
  GenerateHeaderUnit,

  /// Generate pre-compiled header.
  GeneratePCH,

  /// Generate Interface Stub Files.
  GenerateInterfaceStubs,

  /// Only execute frontend initialization.
  InitOnly,

  /// Dump information about a module file.
  ModuleFileInfo,

  /// Load and verify that a PCH file is usable.
  VerifyPCH,

  /// Parse and perform semantic analysis.
  ParseSyntaxOnly,

  /// Run a plugin action, \see ActionName.
  PluginAction,

  /// Print the "preamble" of the input file
  PrintPreamble,

  /// -E mode.
  PrintPreprocessedInput,

  /// Expand macros but not \#includes.
  RewriteMacros,

  /// ObjC->C Rewriter.
  RewriteObjC,

  /// Rewriter playground
  RewriteTest,

  /// Run one or more source code analyses.
  RunAnalysis,

  /// Dump template instantiations
  TemplightDump,

  /// Just lex, no output.
  RunPreprocessorOnly,

  /// Print the output of the dependency directives source minimizer.
  PrintDependencyDirectivesSourceMinimizerOutput
};

} // namespace frontend

/// The kind of a file that we've been handed as an input.
class InputKind {
public:
  /// The input file format.
  enum Format { Source, ModuleMap, Precompiled };

  // If we are building a header unit, what kind it is; this affects whether
  // we look for the file in the user or system include search paths before
  // flagging a missing input.
  enum HeaderUnitKind {
    HeaderUnit_None,
    HeaderUnit_User,
    HeaderUnit_System,
    HeaderUnit_Abs
  };

private:
  Language Lang;
  LLVM_PREFERRED_TYPE(Format)
  unsigned Fmt : 3;
  LLVM_PREFERRED_TYPE(bool)
  unsigned Preprocessed : 1;
  LLVM_PREFERRED_TYPE(HeaderUnitKind)
  unsigned HeaderUnit : 3;
  LLVM_PREFERRED_TYPE(bool)
  unsigned IsHeader : 1;

public:
  constexpr InputKind(Language L = Language::Unknown, Format F = Source,
                      bool PP = false, HeaderUnitKind HU = HeaderUnit_None,
                      bool HD = false)
      : Lang(L), Fmt(F), Preprocessed(PP), HeaderUnit(HU), IsHeader(HD) {}

  Language getLanguage() const { return static_cast<Language>(Lang); }
  Format getFormat() const { return static_cast<Format>(Fmt); }
  HeaderUnitKind getHeaderUnitKind() const {
    return static_cast<HeaderUnitKind>(HeaderUnit);
  }
  bool isPreprocessed() const { return Preprocessed; }
  bool isHeader() const { return IsHeader; }
  bool isHeaderUnit() const { return HeaderUnit != HeaderUnit_None; }

  /// Is the input kind fully-unknown?
  bool isUnknown() const { return Lang == Language::Unknown && Fmt == Source; }

  /// Is the language of the input some dialect of Objective-C?
  bool isObjectiveC() const {
    return Lang == Language::ObjC || Lang == Language::ObjCXX;
  }

  InputKind getPreprocessed() const {
    return InputKind(getLanguage(), getFormat(), true, getHeaderUnitKind(),
                     isHeader());
  }

  InputKind getHeader() const {
    return InputKind(getLanguage(), getFormat(), isPreprocessed(),
                     getHeaderUnitKind(), true);
  }

  InputKind withHeaderUnit(HeaderUnitKind HU) const {
    return InputKind(getLanguage(), getFormat(), isPreprocessed(), HU,
                     isHeader());
  }

  InputKind withFormat(Format F) const {
    return InputKind(getLanguage(), F, isPreprocessed(), getHeaderUnitKind(),
                     isHeader());
  }
};

/// An input file for the front end.
class FrontendInputFile {
  /// The file name, or "-" to read from standard input.
  std::string File;

  /// The input, if it comes from a buffer rather than a file. This object
  /// does not own the buffer, and the caller is responsible for ensuring
  /// that it outlives any users.
  std::optional<llvm::MemoryBufferRef> Buffer;

  /// The kind of input, e.g., C source, AST file, LLVM IR.
  InputKind Kind;

  /// Whether we're dealing with a 'system' input (vs. a 'user' input).
  bool IsSystem = false;

  friend class CompilerInvocationBase;

public:
  FrontendInputFile() = default;
  FrontendInputFile(StringRef File, InputKind Kind, bool IsSystem = false)
      : File(File.str()), Kind(Kind), IsSystem(IsSystem) {}
  FrontendInputFile(llvm::MemoryBufferRef Buffer, InputKind Kind,
                    bool IsSystem = false)
      : Buffer(Buffer), Kind(Kind), IsSystem(IsSystem) {}

  InputKind getKind() const { return Kind; }
  bool isSystem() const { return IsSystem; }

  bool isEmpty() const { return File.empty() && Buffer == std::nullopt; }
  bool isFile() const { return !isBuffer(); }
  bool isBuffer() const { return Buffer != std::nullopt; }
  bool isPreprocessed() const { return Kind.isPreprocessed(); }
  bool isHeader() const { return Kind.isHeader(); }
  InputKind::HeaderUnitKind getHeaderUnitKind() const {
    return Kind.getHeaderUnitKind();
  }

  StringRef getFile() const {
    assert(isFile());
    return File;
  }

  llvm::MemoryBufferRef getBuffer() const {
    assert(isBuffer());
    return *Buffer;
  }
};

/// Output transport for CIR optimization-pass applied/missed remarks
/// (`-fclangir-emit-pass-remarks[=stream|embed]`). The two
/// transports carry the identical per-site payload (pass, applied/missed,
/// reason+category, location, message); only where the records go differs.
enum ClangIREmitPassRemarksKind : unsigned {
  /// -fno-clangir-emit-pass-remarks (default): passes emit no remarks.
  CIR_EmitPassRemarks_Off = 0,
  /// -fclangir-emit-pass-remarks[=stream] (bare == stream, back-compat):
  /// route the records through clang's -Rpass / -Rpass-missed infrastructure
  /// (stderr / -fsave-optimization-record YAML), cir-* prefixed.
  CIR_EmitPassRemarks_Stream = 1,
  /// -fclangir-emit-pass-remarks=embed: serialize the SAME records into the
  /// `.cir_opportunity` object-file section instead of the diagnostic stream
  /// (OOM-safe; consumed by the opportunity-analysis pipeline).
  CIR_EmitPassRemarks_Embed = 2,
};

/// FrontendOptions - Options for controlling the behavior of the frontend.
class FrontendOptions {
public:
  /// Disable memory freeing on exit.
  LLVM_PREFERRED_TYPE(bool)
  unsigned DisableFree : 1;

  /// When generating PCH files, instruct the AST writer to create relocatable
  /// PCH files.
  LLVM_PREFERRED_TYPE(bool)
  unsigned RelocatablePCH : 1;

  /// Show the -help text.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ShowHelp : 1;

  /// Show frontend performance metrics and statistics.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ShowStats : 1;

  LLVM_PREFERRED_TYPE(bool)
  unsigned AppendStats : 1;

  /// print the supported cpus for the current target
  LLVM_PREFERRED_TYPE(bool)
  unsigned PrintSupportedCPUs : 1;

  /// Print the supported extensions for the current target.
  LLVM_PREFERRED_TYPE(bool)
  unsigned PrintSupportedExtensions : 1;

  /// Print the extensions enabled for the current target.
  LLVM_PREFERRED_TYPE(bool)
  unsigned PrintEnabledExtensions : 1;

  /// Show the -version text.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ShowVersion : 1;

  /// Apply fixes even if there are unfixable errors.
  LLVM_PREFERRED_TYPE(bool)
  unsigned FixWhatYouCan : 1;

  /// Apply fixes only for warnings.
  LLVM_PREFERRED_TYPE(bool)
  unsigned FixOnlyWarnings : 1;

  /// Apply fixes and recompile.
  LLVM_PREFERRED_TYPE(bool)
  unsigned FixAndRecompile : 1;

  /// Apply fixes to temporary files.
  LLVM_PREFERRED_TYPE(bool)
  unsigned FixToTemporaries : 1;

  /// Skip over function bodies to speed up parsing in cases you do not need
  /// them (e.g. with code completion).
  LLVM_PREFERRED_TYPE(bool)
  unsigned SkipFunctionBodies : 1;

  /// Whether we can use the global module index if available.
  LLVM_PREFERRED_TYPE(bool)
  unsigned UseGlobalModuleIndex : 1;

  /// Whether we can generate the global module index if needed.
  LLVM_PREFERRED_TYPE(bool)
  unsigned GenerateGlobalModuleIndex : 1;

  /// Whether we include declaration dumps in AST dumps.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ASTDumpDecls : 1;

  /// Whether we deserialize all decls when forming AST dumps.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ASTDumpAll : 1;

  /// Whether we include lookup table dumps in AST dumps.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ASTDumpLookups : 1;

  /// Whether we include declaration type dumps in AST dumps.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ASTDumpDeclTypes : 1;

  /// Whether we are performing an implicit module build.
  LLVM_PREFERRED_TYPE(bool)
  unsigned BuildingImplicitModule : 1;

  /// Whether to use a filesystem lock when building implicit modules.
  LLVM_PREFERRED_TYPE(bool)
  unsigned BuildingImplicitModuleUsesLock : 1;

  /// Whether we should embed all used files into the PCM file.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ModulesEmbedAllFiles : 1;

  /// Whether timestamps should be written to the produced PCH file.
  LLVM_PREFERRED_TYPE(bool)
  unsigned IncludeTimestamps : 1;

  /// Should a temporary file be used during compilation.
  LLVM_PREFERRED_TYPE(bool)
  unsigned UseTemporary : 1;

  /// When using -emit-module, treat the modulemap as a system module.
  LLVM_PREFERRED_TYPE(bool)
  unsigned IsSystemModule : 1;

  /// Output (and read) PCM files regardless of compiler errors.
  LLVM_PREFERRED_TYPE(bool)
  unsigned AllowPCMWithCompilerErrors : 1;

  /// Whether to share the FileManager when building modules.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ModulesShareFileManager : 1;

  /// Whether to emit symbol graph files as a side effect of compilation.
  LLVM_PREFERRED_TYPE(bool)
  unsigned EmitSymbolGraph : 1;

  /// Whether to emit additional symbol graphs for extended modules.
  LLVM_PREFERRED_TYPE(bool)
  unsigned EmitExtensionSymbolGraphs : 1;

  /// Whether to emit symbol labels for testing in generated symbol graphs
  LLVM_PREFERRED_TYPE(bool)
  unsigned EmitSymbolGraphSymbolLabelsForTesting : 1;

  /// Whether to emit symbol labels for testing in generated symbol graphs
  LLVM_PREFERRED_TYPE(bool)
  unsigned EmitPrettySymbolGraphs : 1;

  /// Whether to generate reduced BMI for C++20 named modules.
  LLVM_PREFERRED_TYPE(bool)
  unsigned GenReducedBMI : 1;

  /// Use Clang IR pipeline to emit code
  LLVM_PREFERRED_TYPE(bool)
  unsigned UseClangIRPipeline : 1;

  /// Disable Clang IR specific (CIR) passes
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRDisablePasses : 1;

  /// Disable Clang IR (CIR) verifier
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRDisableCIRVerifier : 1;

  /// Emit the ClangIR for this TU into a .cir section of the object, in
  /// addition to generating native code. The analogue of
  /// -ffat-lto-objects: one object that an ordinary link and a CIR
  /// link-time pipeline can both consume.
  unsigned ClangIRFatObjects : 1;

  /// With ClangIRFatObjects, generate no native code: the object carries the
  /// ClangIR, and in .llvm.lto the unoptimized LLVM IR it lowers to, which a
  /// link reads only to resolve symbols.
  unsigned ClangIROnlyObjects : 1;

  /// With ClangIROnlyObjects, the bitcode carries only the symbols: function
  /// bodies are unreachable, variables are zero, and a module flag
  /// (`clangir.symbols-only`) makes LTO refuse to generate code from it.
  unsigned ClangIRSymtabObjects : 1;

  /// With ClangIRFatObjects and debug information, record on the object's
  /// ClangIR each function's finished debug information.
  unsigned ClangIRFatObjectsDebugInfo : 1;

  /// Replace the record and enumeration types in the debug info that ClangIR
  /// builds with the types classic CodeGen builds.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRClassicDebugTypes : 1;

  /// With ClangIRFatObjects and debug information, describe the debug
  /// information while CIRGen runs and record it on the object's ClangIR.
  unsigned ClangIRDebugInfoAtCIRGen : 1;

  /// Enable Clang IR calling convention lowering pass
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRCallConvLowering : 1;

  /// Lower directly from CIR to LLVM (vs through MLIR core dialects)
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRDirectLowering : 1;

  /// Enable ClangIR analysis only mode
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRAnalysisOnly : 1;

  /// Enable CIR idiom recognizer pass
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRIdiomRecognizer : 1;

  /// Enable CIR library optimization pass
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRLibOpt : 1;

  /// Enable diagnostic verification for CIR
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRVerifyDiags : 1;

  /// With ClangIRVerifyDiags, verify only that the expected-* diagnostics were
  /// produced and ignore every other diagnostic, instead of also failing on
  /// unexpected ones. For tests that pin a handful of specific remarks in a TU
  /// where a pass legitimately emits many more (e.g. a per-reject-site missed
  /// remark firing inside a test's own hand-rolled std:: mimic).
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRVerifyDiagsOnlyExpected : 1;

  // Enable Clang IR based lifetime check
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIRLifetimeCheck : 1;

  // Enable Clang IR mem2reg pass on the flat CIR.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIREnableMem2Reg : 1;

  /// Enable Clang IR std::function devirtualization.
  unsigned ClangIREnableFunctionDevirt : 1;

  /// Enable Clang IR interprocedural std::function devirtualization.
  unsigned ClangIREnableFunctionDevirtIPA : 1;

  // Enable the Clang IR inliner on the flat CIR.
  LLVM_PREFERRED_TYPE(bool)
  unsigned ClangIREnableInline : 1;

  // -fclangir-inline-threshold=, or ~0u when not given (the inliner's own).
  unsigned ClangIRInlineThreshold = ~0u;

  // Enable Clang IR std::move optimizations.
  /// Emit extra implicit/template instantiations that ClangIR optimizations
  /// need. Generic on purpose: several passes are limited by the same thing
  /// (copy-to-move needs the move constructor emitted; vector-reserve needs
  /// vector<T>::reserve). Each consumer also checks its own enable flag.
  unsigned ClangIRForceInstantiation : 1;

  unsigned ClangIREnableMoveOpt : 1;

  // Enable Clang IR shared_ptr refcount pair elimination.
  unsigned ClangIREnableRefcountOpt : 1;

  // Enable multi-caller function cloning for cross-function refcount
  // elimination.
  unsigned ClangIREnableRefcountOptXfuncClone : 1;

  /// Run cir-refcount-opt with its aggregate phase (borrowing shared_ptr
  /// members of local aggregates) on ClangIR. Implies refcount-opt.
  unsigned ClangIREnableRefcountOptAgg : 1;

  // Enable Clang IR vector reserve capacity check elimination.
  unsigned ClangIREnableVectorReserveOpt : 1;

  // Enable Clang IR make_shared stack promotion.
  unsigned ClangIREnableMakeSharedStackPromo : 1;

  // Enable dead moved-from destructor elimination.
  unsigned ClangIREnableDeadMovedFromDtor : 1;

  // Enable interprocedural dead moved-from destructor elimination
  // (callee-always-moves-param analysis).
  unsigned ClangIREnableDeadMovedFromDtorIPA : 1;

  /// Turn on applied/missed-optimization remarks for all CIR optimization
  /// passes and select their output transport (a ClangIREmitPassRemarksKind).
  /// Off by default. `=stream` (and the bare flag, for back-compat) routes the
  /// records through clang's -Rpass / -Rpass-missed infrastructure for the
  /// cir-* pass family; `=embed` serializes the same records into the
  /// `.cir_opportunity` object-file section instead (these remarks can be very
  /// large on real builds, so the section is the OOM-safe transport).
  ClangIREmitPassRemarksKind ClangIREmitPassRemarks : 2;

  /// Run the CIR optimization passes in evaluate-only (analysis-only /
  /// dry-run) mode: each pass performs its real detection/classification —
  /// still emitting applied/missed remarks and bumping its
  /// ALWAYS_ENABLED_STATISTIC counters — but skips the IR-mutating transform.
  /// The "would-fire" count therefore equals what the pass would transform,
  /// with zero IR mutation. One global switch for all passes
  /// (-fclangir-opt-evaluate-only). Off by default.
  unsigned ClangIROptEvaluateOnly : 1;

  /// Enable gather statistics about std library usage.
  unsigned StdLibStats : 1;

  /// How the std library statistics report is delivered: "json" (the default,
  /// write it to stderr) or "embed" (park it in the .stdlib_stats section of
  /// the output object). Only meaningful when StdLibStats is set.
  std::string StdLibStatsMode;

  /// Comma-separated list of additional top-level namespaces to census
  /// alongside the std library, e.g. "folly,absl,unifex". Empty by default;
  /// the std library and the C standard library are always censused.
  std::string StdLibStatsLibs;

  /// Per-function clone budget for the CIR function-devirt IPA pass.
  unsigned ClangIRFunctionDevirtIPAClonesPerFunction = 4;

  /// Per-module clone budget for the CIR function-devirt IPA pass.
  unsigned ClangIRFunctionDevirtIPAClonesPerModule = 100;

  CodeCompleteOptions CodeCompleteOpts;

  /// Specifies the output format of the AST.
  ASTDumpOutputFormat ASTDumpFormat = ADOF_Default;

  /// The input kind, either specified via -x argument or deduced from the input
  /// file name.
  InputKind DashX;

  /// The input files and their types.
  SmallVector<FrontendInputFile, 0> Inputs;

  /// When the input is a module map, the original module map file from which
  /// that map was inferred, if any (for umbrella modules).
  std::string OriginalModuleMap;

  /// The output file, if any.
  std::string OutputFile;

  /// If given, save CIR output to this file.
  std::string ClangIROutputFile;

  /// If given, configure CIR idiom recognizer pass options.
  std::string ClangIRIdiomRecognizerOpts;

  /// If given, configure CIR lifetime check pass options.
  std::string ClangIRLifetimeCheckOpts;

  /// If given, configure CIR lib opt pass options.
  std::string ClangIRLibOptOpts;

  /// If given, path to a JSON file of per-pass tuning knobs for the CIR
  /// optimization passes, shaped { "<pass>": { "<knob>": <int> } }. Knobs left
  /// out keep their compiled-in defaults, so an absent file (the usual case)
  /// changes nothing. See
  /// clang/include/clang/CIR/Dialect/Transforms/OptKnobs.h.
  std::string ClangIROptKnobsFile;

  /// If given, the kind of MLIR to emit (llvm, core, cir, cir-flat).
  std::string ClangIREmitMLIR;

  /// If given, the new suffix for fix-it rewritten files.
  std::string FixItSuffix;

  /// If given, filter dumped AST Decl nodes by this substring.
  std::string ASTDumpFilter;

  /// If given, enable code completion at the provided location.
  ParsedSourceLocation CodeCompletionAt;

  /// The frontend action to perform.
  frontend::ActionKind ProgramAction = frontend::ParseSyntaxOnly;

  /// The name of the action to run when using a plugin action.
  std::string ActionName;

  // Currently this is only used as part of the `-extract-api` action.
  /// The name of the product the input files belong too.
  std::string ProductName;

  // Currently this is only used as part of the `-extract-api` action.
  // A comma separated list of files providing a list of APIs to
  // ignore when extracting documentation.
  std::vector<std::string> ExtractAPIIgnoresFileList;

  // Location of output directory where symbol graph information would
  // be dumped. This overrides regular -o output file specification
  std::string SymbolGraphOutputDir;

  /// Args to pass to the plugins
  std::map<std::string, std::vector<std::string>> PluginArgs;

  /// The list of plugin actions to run in addition to the normal action.
  std::vector<std::string> AddPluginActions;

  /// The list of plugins to load.
  std::vector<std::string> Plugins;

  /// The list of module file extensions.
  std::vector<std::shared_ptr<ModuleFileExtension>> ModuleFileExtensions;

  /// The list of module map files to load before processing the input.
  std::vector<std::string> ModuleMapFiles;

  /// The list of additional prebuilt module files to load before
  /// processing the input.
  std::vector<std::string> ModuleFiles;

  /// The list of files to embed into the compiled module file.
  std::vector<std::string> ModulesEmbedFiles;

  /// The list of AST files to merge.
  std::vector<std::string> ASTMergeFiles;

  /// A list of arguments to forward to LLVM's option processing; this
  /// should only be used for debugging and experimental features.
  std::vector<std::string> LLVMArgs;

  /// A list of arguments to forward to MLIR's option processing; this
  /// should only be used for debugging and experimental features.
  std::vector<std::string> MLIRArgs;

  /// File name of the file that will provide record layouts
  /// (in the format produced by -fdump-record-layouts).
  std::string OverrideRecordLayoutsFile;

  /// Auxiliary triple for CUDA/HIP compilation.
  std::string AuxTriple;

  /// Auxiliary target CPU for CUDA/HIP compilation.
  std::optional<std::string> AuxTargetCPU;

  /// Auxiliary target features for CUDA/HIP compilation.
  std::optional<std::vector<std::string>> AuxTargetFeatures;

  /// Filename to write statistics to.
  std::string StatsFile;

  /// Minimum time granularity (in microseconds) traced by time profiler.
  unsigned TimeTraceGranularity;

  /// Make time trace capture verbose event details (e.g. source filenames).
  /// This can increase the size of the output by 2-3 times.
  LLVM_PREFERRED_TYPE(bool)
  unsigned TimeTraceVerbose : 1;

  /// Path which stores the output files for -ftime-trace
  std::string TimeTracePath;

  /// Output Path for module output file.
  std::string ModuleOutputPath;

  /// Output path to dump ranges of deserialized declarations to use as
  /// minimization hints.
  std::string DumpMinimizationHintsPath;

public:
  FrontendOptions()
      : DisableFree(false), RelocatablePCH(false), ShowHelp(false),
        ShowStats(false), AppendStats(false), ShowVersion(false),
        FixWhatYouCan(false), FixOnlyWarnings(false), FixAndRecompile(false),
        FixToTemporaries(false), SkipFunctionBodies(false),
        UseGlobalModuleIndex(true), GenerateGlobalModuleIndex(true),
        ASTDumpDecls(false), ASTDumpLookups(false),
        BuildingImplicitModule(false), BuildingImplicitModuleUsesLock(true),
        ModulesEmbedAllFiles(false), IncludeTimestamps(true),
        UseTemporary(true), AllowPCMWithCompilerErrors(false),
        ModulesShareFileManager(true), EmitSymbolGraph(false),
        EmitExtensionSymbolGraphs(false),
        EmitSymbolGraphSymbolLabelsForTesting(false),
        EmitPrettySymbolGraphs(false), GenReducedBMI(false),
        UseClangIRPipeline(false), ClangIRDisablePasses(false),
        ClangIRDisableCIRVerifier(false), ClangIRFatObjects(false),
        ClangIROnlyObjects(false), ClangIRSymtabObjects(false),
        ClangIRFatObjectsDebugInfo(false), ClangIRClassicDebugTypes(false),
        ClangIRDebugInfoAtCIRGen(false), ClangIRCallConvLowering(true),
        ClangIRDirectLowering(true), ClangIRAnalysisOnly(false),
        ClangIRIdiomRecognizer(false), ClangIRLibOpt(false),
        ClangIRVerifyDiags(false), ClangIRVerifyDiagsOnlyExpected(false),
        ClangIRLifetimeCheck(false), ClangIREnableMem2Reg(false),
        ClangIREnableFunctionDevirt(false),
        ClangIREnableFunctionDevirtIPA(false), ClangIREnableInline(false),
        ClangIRForceInstantiation(false), ClangIREnableMoveOpt(false),
        ClangIREnableRefcountOpt(false),
        ClangIREnableRefcountOptXfuncClone(false),
        ClangIREnableRefcountOptAgg(false),
        ClangIREnableVectorReserveOpt(false),
        ClangIREnableMakeSharedStackPromo(false),
        ClangIREnableDeadMovedFromDtor(false),
        ClangIREnableDeadMovedFromDtorIPA(false),
        ClangIREmitPassRemarks(CIR_EmitPassRemarks_Off),
        ClangIROptEvaluateOnly(false), StdLibStats(false),
        TimeTraceGranularity(500), TimeTraceVerbose(false) {}

  /// getInputKindForExtension - Return the appropriate input kind for a file
  /// extension. For example, "c" would return Language::C.
  ///
  /// \return The input kind for the extension, or Language::Unknown if the
  /// extension is not recognized.
  static InputKind getInputKindForExtension(StringRef Extension);
};

} // namespace clang

#endif // LLVM_CLANG_FRONTEND_FRONTENDOPTIONS_H
