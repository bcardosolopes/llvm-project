//====- LowerToLLVM.h- Lowering from CIR to LLVM --------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares an interface for converting CIR modules to LLVM IR.
//
//===----------------------------------------------------------------------===//
#ifndef CLANG_CIR_LOWERTOLLVM_H
#define CLANG_CIR_LOWERTOLLVM_H

#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/LogicalResult.h"
#include "llvm/Target/TargetOptions.h"
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace llvm {
class LLVMContext;
class CallInst;
class DILocation;
class Module;
class raw_ostream;
} // namespace llvm

namespace mlir {
class Location;
class ModuleOp;
class Operation;
namespace LLVM {
class LLVMFuncOp;
} // namespace LLVM
} // namespace mlir

namespace mlir {
class DialectRegistry;
class Pass;
} // namespace mlir

namespace cir {

/// The CIR inliner, as a lowering pipeline runs it: off unless enabled, and
/// with the inliner's own threshold unless one is given.
struct InlinerOptions {
  bool enabled = false;
  std::optional<unsigned> threshold;
  /// The module was inlined before this lowering, as each piece of a
  /// partitioned lowering is: do not inline again, but scope the inlined
  /// frames.
  bool inlinedEarlier = false;
};

/// Register everything a context needs in order to lower CIR to LLVM IR.
void registerCIRToLLVMIRTranslations(mlir::DialectRegistry &registry);

/// Give the module a target triple and a data layout if it has not got them.
///
/// `requestedTriple` is the caller's --target, or nullopt if it was not given.
/// It is a parameter and not an option read from here on purpose: an
/// llvm::cl::opt in a library is registered by every binary that links it.
llvm::LogicalResult
prepareCIRModuleForTranslation(mlir::ModuleOp mod,
                               std::optional<llvm::StringRef> requestedTriple);

/// Take a CIR module all the way to an llvm::Module: prepare it, lower it, and
/// run the post-lowering passes that belong to this path.
///
/// This exists so that there is exactly one answer to "what does lowering a
/// merged CIR module mean". cir-translate is the inspectable form of this
/// pipeline and cir-link runs it in-process; if the two were assembled
/// separately from the same parts, they could be given different parts, and
/// the thing you inspected would stop being the thing that shipped.
///
/// \p inliner adds the CIR inliner to the pipeline, as clang's
/// -fclangir-inline[-threshold=] does; the caller decides, like the triple.
///
/// Returns null on failure, having emitted diagnostics.
std::unique_ptr<llvm::Module>
lowerCIRModuleToLLVMIR(mlir::ModuleOp mod, llvm::LLVMContext &llvmCtx,
                       std::optional<llvm::StringRef> requestedTriple,
                       InlinerOptions inliner = {});

/// lowerCIRModuleToLLVMIR in `partitions` pieces lowered in parallel. The
/// CIR-to-CIR part of the pipeline -- through mem2reg and the inliner -- runs
/// on the whole module; the module is then split so that an internal symbol
/// stays with everything that refers to it, and each piece is converted and
/// translated on its own, into an LLVMContext of its own. `emit` is called
/// once per piece, with its index, from the thread that lowered it. Linked
/// together, as a regular LTO link does, the pieces are the module the
/// unpartitioned lowering produces.
///
/// The module is consumed: it holds the first piece afterwards.
llvm::LogicalResult lowerCIRModuleToLLVMIRInPartitions(
    mlir::ModuleOp mod, std::optional<llvm::StringRef> requestedTriple,
    InlinerOptions inliner, unsigned partitions,
    llvm::function_ref<llvm::LogicalResult(unsigned, llvm::Module &)> emit);

/// How the build configured the link this module is joining.
///
/// These are facts about the build, not about the module, and nothing here can
/// work them out -- the same reason the triple has to be passed in. They
/// mirror what clang does when it writes bitcode for each kind of link
/// (BackendUtil.cpp), so a module lowered from CIR at link time describes
/// itself the way every object it was merged from does.
struct LTOBitcodeOptions {
  enum class Kind {
    /// Not joining an LTO link: a plain bitcode write.
    None,
    /// Regular (full) LTO: a summary, ThinLTO=0 and EnableSplitLTOUnit=1.
    /// clang sets the split flag to 1 here unconditionally, so splitLTOUnit
    /// does not apply -- the same as -fsplit-lto-unit not affecting
    /// -flto=full.
    Full,
    /// ThinLTO: the ThinLTO bitcode writer, and EnableSplitLTOUnit taken from
    /// splitLTOUnit, which is where it is a real choice.
    Thin,
  };
  Kind kind = Kind::None;
  /// clang's -fsplit-lto-unit, including when the driver defaults it on
  /// (-fwhole-program-vtables, CFI). Only consulted for Kind::Thin.
  bool splitLTOUnit = false;
};

/// Write a module as bitcode, configured for the link it is joining.
void writeLLVMModuleBitcode(llvm::Module &module, llvm::raw_ostream &os,
                            const LTOBitcodeOptions &ltoOpts);

namespace direct {
/// Writes, in the LLVM dialect, the module flags and module metadata that
/// the LLVM IR translation makes from a ClangIR module's attributes
/// (`attributes`, the module's `cir.*` attributes before the conversion):
/// entries of a new `llvm.module_flags` op in the order the translation adds
/// them, then the debug info version, the DWARF version and DWARF64, and
/// value profiling's flag, which lowerCIRModuleToLLVMIR adds after the
/// translation; and the module's `llvm.ident` and `llvm.dependent_libraries`.
/// For a program that converts ClangIR and never translates it (a
/// cross-library optimizer's in-run conversion). Fails, naming it in
/// `unsupported`, on an attribute whose fact the LLVM dialect cannot hold (an
/// MDNode-valued requirement flag, KCFI, the OpenCL version).
llvm::LogicalResult
writeModuleAttributesInLLVMDialect(mlir::ModuleOp module,
                                   mlir::DictionaryAttr attributes,
                                   std::string &unsupported);

std::unique_ptr<llvm::Module> lowerDirectlyFromCIRToLLVMIR(
    mlir::ModuleOp mlirModule, llvm::LLVMContext &llvmCtx,
    bool disableDebugInfo = false, bool enableVerifier = true,
    bool runCallConvLowering = false, bool runMem2RegAfterDebugInfo = false,
    bool runMem2RegInLowering = false,
    const std::function<void(llvm::StringRef, llvm::StringRef)>
        &reportProfileReadError = {},
    InlinerOptions inliner = {}, bool startAtConversion = false,
    bool keepSourceSlots = false);

void noteNestedSourceDebugAlloca(mlir::ModuleOp module,
                                 mlir::Operation *allocaOp);

/// Gives each `#cir.inlined_function` frame in the locations of `module`, an
/// LLVM-dialect module, its callee's DISubprogram, so that inlined code is
/// described as inlined. A defined callee's subprogram is made in
/// `unitOf(callee)` and shared with its out-of-line body; a callee that is
/// gone gets one in the unit of the function that holds the frame
/// (`unitOf(nullptr)` for code outside functions). A frame whose unit is null
/// is left alone. `keyInstructions` turns key instructions on in each
/// subprogram this makes; a frame's own flag does too. Lowering calls it with
/// the module's one compile unit; a module whose functions each have their
/// own unit calls it before DIScopeForLLVMFuncOp.
void scopeInlinedFrames(
    mlir::ModuleOp module,
    llvm::function_ref<mlir::LLVM::DICompileUnitAttr(mlir::LLVM::LLVMFuncOp)>
        unitOf,
    bool keyInstructions);

/// The allocas noteNestedSourceDebugAlloca recorded for a module on this
/// thread, with the location each had then.
using NestedSourceDebugAllocas =
    llvm::DenseMap<mlir::Operation *, std::optional<mlir::Location>>;

/// Take what was recorded for `module` on this thread. A partitioned lowering
/// records on the whole module and lowers its pieces on other threads.
NestedSourceDebugAllocas takeNestedSourceDebugAllocas(mlir::ModuleOp module);

/// Record, for `module` on this thread, the entries of `taken` for the allocas
/// `module` now holds.
void restoreNestedSourceDebugAllocas(mlir::ModuleOp module,
                                     const NestedSourceDebugAllocas &taken);

/// Clear what the CIR translation interface remembers on this thread while it
/// translates a module; call before and after translating one.
void resetTranslationCaches();

/// Wraps each CFI indirect call (`cir.cfi.icall.typeid`), then each CFI
/// virtual or non-virtual call (`cir.virtual.cfi_vcall_kind`), in its check:
/// a type test of the callee or the vtable, or `llvm.type.checked.load` in
/// place of the slot load, and a branch to a block that traps or reports the
/// failure; then makes each UBSan vptr check (`__cir_ubsan_vptr_check`) the
/// probe of `__ubsan_vptr_type_cache` and a block that traps or calls the
/// handler on a miss. LLVM IR did these after the module's translation; runs
/// on the LLVM dialect after rewriteEndCatchCleanups.
void rewriteCFIAndVptrChecks(mlir::ModuleOp module);

/// Moves the alloca of each coroutine's promise, which the first
/// `llvm.coro.id` of a block names, to the start of the entry block. LLVM IR
/// did this after the module's translation; runs after elideReturnSlots.
void placeCoroutinePromises(mlir::ModuleOp module);

/// Replaces ClangIR's `__cir_reg_read:`, `__cir_reg_read_volatile:` and
/// `__cir_reg_write:` inline asm placeholders with the named register ops.
/// LLVM IR did this after the module's translation, and named each
/// register's metadata (`llvm.named.register.<name>`) then; runs after
/// placeCoroutinePromises.
void rewriteNamedRegisters(mlir::ModuleOp module);

/// What a module's `cir.debug_*` attributes say about its debug compile unit,
/// besides the unit itself.
struct DebugCompileUnitInfo {
  bool isOptimized = false;
  mlir::LLVM::DIEmissionKind emissionKind =
      mlir::LLVM::DIEmissionKind::LineTablesOnly;
  unsigned dwarfVersion = 0;
  bool dwarf64 = false;
  llvm::DebuggerKind debuggerTuning = llvm::DebuggerKind::Default;
  bool callSiteInfo = false;
  bool keyInstructions = false;
  bool emitCodeView = false;
  bool keepLinkageNameInLineTablesOnly = false;
};

/// The debug compile unit of a ClangIR module, made from its `cir.debug_*`,
/// `cir.main_file_name` and location as lowerDirectlyFromCIRToLLVMIR makes it
/// before DIScopeForLLVMFuncOp gives each function a subprogram. A module
/// with no `cir.debug_lang` was compiled without debug information; the unit
/// made for it has the defaults. Creates a distinct node each call.
mlir::LLVM::DICompileUnitAttr buildDebugCompileUnit(mlir::ModuleOp module,
                                                    DebugCompileUnitInfo &info);

/// Folds the cleanup calls of a function's early exits that ClangIR marked
/// (`cir.cleanup_attr_early_exit`, then `_Defer`'s
/// `cir.defer_cleanup_dispatch_candidate`) and that call the same function
/// with the same argument into one call in a shared `cleanup.dispatch` block,
/// which a `cleanup.dest.slot` switch sends on to each exit's destination.
/// LLVM IR did this after the module's translation; runs after
/// rewriteNamedRegisters.
void foldCleanupDispatches(mlir::ModuleOp module);

/// For each named register op rewriteNamedRegisters made, in the module's
/// order, its call. Call before the translation caches are reset.
llvm::SmallVector<llvm::CallInst *> takeNamedRegisterCalls();

/// Puts what the rewrites that LLVM IR did after the module's translation
/// made (rewriteCFIAndVptrChecks) where LLVM IR put it: their uses latest in
/// the use lists, their globals and declarations at the end of the module's
/// lists. Call on the translated module, before its translation caches are
/// reset.
void finishLateRewrites(llvm::Module &module);

/// For each CFI trap that traps merged into (rewriteCFIAndVptrChecks), the
/// locations those traps had, in order, from the translation of the module
/// just translated. Call before its translation caches are reset.
llvm::SmallVector<
    std::pair<llvm::CallInst *, llvm::SmallVector<llvm::DILocation *, 2>>>
takeMergedTrapLocations();

/// Replaces each call of a ClangIR `__cir_ubsan_*` stub with the call of the
/// UBSan runtime handler and the static data it takes. The vptr check's cache
/// probe stays for the translation. Runs on the LLVM dialect, after
/// rewriteTypeTestStubs.
void rewriteUBSanHandlers(mlir::ModuleOp module);

/// Makes each call of ClangIR's `__cir_type_test` stub, the type test of a CFI
/// cast check, an `llvm.type.test` of the type identifier it names
/// (`cir.type_test_id`). Runs on the LLVM dialect, after rewriteVirtualCalls.
void rewriteTypeTestStubs(mlir::ModuleOp module);

/// Makes each call of ClangIR's `__cir_instrprof_increment[_step]` stub a call
/// of `llvm.instrprof.increment[.step]`. The translation still makes the
/// function's name variable and `!PGOFuncName`, and points the call at the
/// variable (`cir.instrprof_func_name`). Runs on the LLVM dialect, after
/// rewriteVirtualCalls.
void rewriteInstrProfIncrements(mlir::ModuleOp module);

/// Carries the call-site attributes the lowering leaves on calls as
/// `cir.call_*` into the call ops' slots and passthrough entries. Runs on the
/// LLVM dialect, after rewriteInstrProfIncrements, before
/// rewriteEndCatchCleanups.
void carryCallSiteAttributes(mlir::ModuleOp module);

/// Replaces each plain `llvm.call_intrinsic` of an intrinsic the LLVM dialect
/// has an op for (trap, debugtrap, assume, invariant.start, the arithmetic
/// with overflow) with that op, which the translation turns into the same
/// call. Runs on the LLVM dialect, last.
void nameIntrinsicCalls(mlir::ModuleOp module);

/// Does what LLVM's LowerExpectIntrinsic does, for ClangIR that does not go
/// through LLVM's pre-link pipeline: gives the branches, switches and selects
/// that use an `llvm.expect` or `llvm.expect.with.probability` call its
/// `!prof` weights, and removes the call. A switch is weighted too when the
/// call is in a block that falls into the switch's block, where ClangIR's
/// flattening puts it. Runs on the LLVM dialect, after nameIntrinsicCalls.
void lowerExpectToBranchWeights(mlir::ModuleOp module);

/// Emits, for each virtual call the lowering marked with `cir.virtual.typeid`
/// (other than a CFI one, which the translation checks), the devirtualization
/// sequence classic codegen emits: a type test and an assume, or
/// `llvm.type.checked.load`. Runs on the LLVM dialect, after the conversion,
/// first.
void rewriteVirtualCalls(mlir::ModuleOp module);

/// Rewrites, in each function the lowering marked with
/// `cir.func_has_end_catch_normal_cleanup`, a call of __cxa_end_catch that may
/// throw on a catch handler's normal exit into an invoke whose landing pad
/// runs the cleanups that exit runs and resumes, as classic codegen emits it.
/// Runs on the LLVM dialect, after the conversion.
void rewriteEndCatchCleanups(mlir::ModuleOp module);

/// Gives the translation to LLVM IR the target's own data layout
/// (`cir.llvm_datalayout`) as `llvm.data_layout`. Without it the translation
/// builds the LLVM module's layout from the dl_spec, which has no vector
/// alignments, and folds constant addresses with it: armv7 then aligned a
/// 128-bit vector to 16 where codegen aligns it to 8. Runs just before the
/// translation.
void setTranslationDataLayout(mlir::ModuleOp module);

/// Drops unused entry allocas of functions that return a value, and returns
/// the value stored to a return slot that is stored once and loaded once for
/// the return, as classic codegen's epilog does. Runs on the LLVM dialect,
/// after rewriteEndCatchCleanups.
void elideReturnSlots(mlir::ModuleOp module);

/// Renames each LLVM struct type that a record named by its mangled name
/// (-cir-record-names-mangled) lowered to after the record's demangled name,
/// as cir::getRecordDisplayName gives it, so that what LLVM builds from type
/// names for people (the debug info of coroutine frames) reads as C++. Runs
/// on the translated module: the lowering itself reads records back from
/// these names.
void nameMangledRecordTypesForPeople(llvm::Module &module,
                                     mlir::MLIRContext &context);

/// `cir-release-debug-only-values`: a value that only `cir.debug.value` ops
/// use, and that would be deleted unused, is replaced in them by poison, and
/// what mem2reg made for debug values alone goes, so that the passes after
/// see the code as without debug information. The lowering runs it after
/// each mem2reg; a pipeline of ClangIR passes runs it after each pass that
/// can leave such values (mem2reg, SROA, the inliner, folding).
std::unique_ptr<mlir::Pass> createReleaseDebugOnlyValuesPass();
} // namespace direct

/// Registers the lowering's passes that a textual ClangIR pass pipeline may
/// name, today `cir-release-debug-only-values`. cir-opt calls it beside the
/// CIR dialect's passes.
void registerCIRLoweringPipelinePasses();
} // namespace cir

#endif // CLANG_CIR_LOWERTOLLVM_H
