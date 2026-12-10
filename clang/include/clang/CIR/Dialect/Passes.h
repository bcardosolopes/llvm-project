//===- Passes.h - CIR pass entry points -------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This header file defines prototypes that expose pass constructors.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_PASSES_H
#define CLANG_CIR_DIALECT_PASSES_H

#include "mlir/IR/Types.h"
#include "mlir/Pass/Pass.h"
#include "mlir/Transforms/SROA.h"
#include "clang/CIR/Dialect/Transforms/DeadSlots.h"
#include "clang/CIR/Dialect/Transforms/DeleteDeadLoops.h"
#include "clang/CIR/Dialect/Transforms/FlatCFGCleanup.h"
#include "clang/CIR/Dialect/Transforms/GVN.h"
#include "clang/CIR/Dialect/Transforms/GenericCanonicalize.h"
#include "clang/CIR/Dialect/Transforms/OverwrittenVPtrStores.h"
#include "clang/CIR/Dialect/Transforms/Peephole.h"
#include "clang/CIR/Dialect/Transforms/RecordCopies.h"
#include "clang/CIR/Dialect/Transforms/StructuredIPSCCP.h"
#include "clang/CIR/Dialect/Transforms/StructuredSCCP.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringRef.h"
#include <string>

namespace clang {
class ASTContext;
}
namespace mlir {

/// Set by cir-link, while it runs passes on a merged module, on every symbol
/// that had local linkage in its input: the index of that input. Two local
/// symbols with different values come from different translation units, and a
/// pass matching functions by record type must not pair them -- a TU-local
/// record from one input can be unified with an unrelated one from another.
/// Absent everywhere else, where the module is one translation unit.
inline constexpr llvm::StringLiteral CIRLinkUnitAttrName = "cir.link_unit";

std::unique_ptr<Pass> createCIRCanonicalizePass();
std::unique_ptr<Pass> createCIRFlattenCFGPass();
std::unique_ptr<Pass> createCIRSimplifyPass();
std::unique_ptr<Pass> createSregRangeSimplifyPass();
std::unique_ptr<Pass> createFunctionAttrsPass();
std::unique_ptr<Pass> createInferAddressSpacesPass();
std::unique_ptr<Pass> createCXXABILoweringPass();
std::unique_ptr<Pass> createHoistAllocasPass();
std::unique_ptr<Pass> createHierarchyDevirtPass();
std::unique_ptr<Pass> createHierarchyDevirtPass(bool devirt, bool vfe,
                                                llvm::StringRef statsFile = "");
std::unique_ptr<Pass> createLoweringPreparePass();
std::unique_ptr<Pass> createLoweringPreparePass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createGotoSolverPass();
std::unique_ptr<Pass> createCIRTailMergePass();
std::unique_ptr<Pass> createCIRSCCPPass();
std::unique_ptr<Pass> createCIRInlinerPass();
std::unique_ptr<Pass> createCIRInlinerPass(std::optional<unsigned> threshold);
std::unique_ptr<Pass> createABILoweringPass();
std::unique_ptr<Pass> createCallConvLoweringPass();
/// CallConvLowering that coerces records member by member if
/// `memberCoercion`.
std::unique_ptr<Pass> createCallConvLoweringPass(bool memberCoercion);
std::unique_ptr<Pass> createSCFPreparePass();
std::unique_ptr<Pass> createLifetimeCheckPass();
std::unique_ptr<Pass> createLifetimeCheckPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createLifetimeCheckPass(llvm::ArrayRef<StringRef> remark,
                                              llvm::ArrayRef<StringRef> hist,
                                              unsigned hist_limit,
                                              clang::ASTContext *astCtx);

std::unique_ptr<Pass> createIdiomRecognizerPass();
std::unique_ptr<Pass> createIdiomRecognizerPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createPointsToDiagnosticPass();
std::unique_ptr<Pass> createLiveObjectDiagnosticPass();
std::unique_ptr<Pass> createLibOptPass();
std::unique_ptr<Pass> createLibOptPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createLibcxxRedundantChecksPass();
std::unique_ptr<Pass>
createLibcxxRedundantChecksPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createRangePrefetchPass();
std::unique_ptr<Pass> createBranchlessBisectPass();
std::unique_ptr<Pass> createMapLookupOptPass();
std::unique_ptr<Pass> createMapLookupOptPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createFunctionDevirtPass();
std::unique_ptr<Pass> createFunctionDevirtPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createFunctionDevirtPass(clang::ASTContext *astCtx,
                                               bool enableIPA);
std::unique_ptr<Pass> createFunctionDevirtPass(clang::ASTContext *astCtx,
                                               bool enableIPA,
                                               unsigned maxClonesPerFunction,
                                               unsigned maxClonesPerModule);
std::unique_ptr<Pass> createFunctionDevirtPass(clang::ASTContext *astCtx,
                                               bool enableIPA,
                                               unsigned maxClonesPerFunction,
                                               unsigned maxClonesPerModule,
                                               bool emitMissedRemarks);
std::unique_ptr<Pass> createFunctionDevirtPass(
    clang::ASTContext *astCtx, bool enableIPA, unsigned maxClonesPerFunction,
    unsigned maxClonesPerModule, bool emitMissedRemarks, bool evaluateOnly);
std::unique_ptr<Pass> createMakeSharedStackPromoPass();
std::unique_ptr<Pass> createMakeSharedStackPromoPass(bool evaluateOnly);
std::unique_ptr<Pass> createMoveOptPass();
std::unique_ptr<Pass> createMoveOptPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createMoveOptPass(clang::ASTContext *astCtx,
                                        bool evaluateOnly);
std::unique_ptr<Pass> createKnownBitsSimplifyPass();
std::unique_ptr<Pass> createNvvmLibdeviceSimplifyPass();
std::unique_ptr<Pass> createNvvmSyncSimplifyPass();
std::unique_ptr<Pass> createDeadArgElimPass();
std::unique_ptr<Pass> createMemOpSimplifyPass();
std::unique_ptr<Pass> createCIRSymbolDCEPass();
std::unique_ptr<Pass> createCIRGlobalOptPass();
std::unique_ptr<Pass> createCIRLowerObjSizePass();
std::unique_ptr<Pass> createCIRJumpTableToSwitchPass();
std::unique_ptr<Pass> createStructuredMem2RegPass();
std::unique_ptr<Pass> createCIRSROAPass();
/// `cir-sroa` that leaves whole each local larger than `maxSlotBytes` bytes,
/// with its rules off, as the lowering runs it after member-wise coercion.
std::unique_ptr<Pass> createCIRSROAPass(uint64_t maxSlotBytes);
std::unique_ptr<Pass> createCIRAddressCSEPass();

/// What cir::eraseDeadSymbols erased, by kind.
struct SymbolDCEResult {
  unsigned functions = 0;
  unsigned variables = 0;
  unsigned aliases = 0;
  unsigned declarations = 0;
  bool changed() const {
    return functions || variables || aliases || declarations;
  }
};
std::unique_ptr<Pass> createDeadMovedFromDtorPass();
std::unique_ptr<Pass> createDeadMovedFromDtorPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createDeadMovedFromDtorPass(clang::ASTContext *astCtx,
                                                  bool enableIntra,
                                                  bool enableIPA,
                                                  bool evaluateOnly);
std::unique_ptr<Pass> createRefcountOptPass();
std::unique_ptr<Pass> createRefcountOptPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createRefcountOptPass(clang::ASTContext *astCtx,
                                            bool enableXfuncClone);
std::unique_ptr<Pass> createRefcountOptPass(clang::ASTContext *astCtx,
                                            bool enableXfuncClone,
                                            bool emitMissedRemarks);
std::unique_ptr<Pass> createRefcountOptPass(clang::ASTContext *astCtx,
                                            bool enableXfuncClone,
                                            bool emitMissedRemarks,
                                            bool evaluateOnly);
std::unique_ptr<Pass> createRefcountOptPass(clang::ASTContext *astCtx,
                                            bool enableXfuncClone,
                                            bool emitMissedRemarks,
                                            bool evaluateOnly, bool aggregates);
std::unique_ptr<Pass> createVectorReserveOptPass();
std::unique_ptr<Pass> createVectorReserveOptPass(clang::ASTContext *astCtx);
std::unique_ptr<Pass> createVectorReserveOptPass(clang::ASTContext *astCtx,
                                                 bool evaluateOnly);

std::unique_ptr<Pass> createLoopOptPass();
/// The loop pass configured by `-mllvm -clangir-loop-opt=<list>`, or null when
/// the option is not given.
std::unique_ptr<Pass> createLoopOptPassFromCommandLine();
std::unique_ptr<Pass> createStructuredInlinerPass();
/// The structured inliner when `-mllvm -clangir-structured-inline` is given,
/// or null.
std::unique_ptr<Pass> createStructuredInlinerPassFromCommandLine();
std::unique_ptr<Pass> createExpandObjectOpsPass();
std::unique_ptr<Pass> createVerifyObjectLifetimesPass();
std::unique_ptr<Pass> createStdRaisePass();
std::unique_ptr<Pass> createStdContainerOptPass();
std::unique_ptr<Pass> createTestContainerStatePass();
std::unique_ptr<Pass> createTestRegionSuccessorsPass();
std::unique_ptr<Pass> createTestSpecializePass();
std::unique_ptr<Pass> createTestSpecializeContextPass();
std::unique_ptr<Pass> createStdStripPass();
std::unique_ptr<Pass> createTestStdClassifyPass();
/// The std-library layer's passes when `-mllvm -cir-std-containers` (or, for
/// cir-std-raise alone, `-mllvm -cir-std-raise`) is given, else null.
std::unique_ptr<Pass> createStdRaisePassIfEnabled();
std::unique_ptr<Pass> createStdContainerOptPassIfEnabled();
std::unique_ptr<Pass> createTestContainerStatePassIfEnabled();
std::unique_ptr<Pass> createStdStripPassIfEnabled();
/// `-mllvm -cir-std-tags-fat`: whether a fat object's ClangIR carries the
/// std-library layer's stamps (cir.std, cir.std_records) for the whole-app
/// stage. Off by default.
bool stdTagsInFatObjects();
class ModuleOp;
/// Stamp a fat object's module, which still has its AST attributes, with the
/// stage's identities and records. Returns the number of functions stamped.
unsigned stampStdTagsForFatObject(ModuleOp module);

//===----------------------------------------------------------------------===//
// Registration
//===----------------------------------------------------------------------===//

void registerCIRDialectTranslation(mlir::MLIRContext &context);

/// Generate the code for registering passes.
#define GEN_PASS_REGISTRATION
#include "clang/CIR/Dialect/Passes.h.inc"

} // namespace mlir

namespace mlir {
class ModuleOp;
class PassManager;
} // namespace mlir

namespace cir {

/// How the CIR pipeline checks object lifetimes
/// (`-mllvm -cir-object-lifetime-check`).
enum class ObjectLifetimeCheck { Default, Off, Report, Error };

/// The check mode in effect. Without the option it is off, except in an
/// assertions build that emits object operations, where it is `Error`.
ObjectLifetimeCheck objectLifetimeCheckMode(bool objectOpsEnabled);

/// Whether the check runs after every pass of the CIR pipeline rather than
/// only on CIRGen's output.
bool objectLifetimeCheckAfterEachPass(bool objectOpsEnabled);

/// The slots whose objects CIRGen destroyed, recorded by the first check of a
/// pipeline; later checks keep checking them even if a pass removed every
/// destroy.
struct ObjectLifetimeBaseline {
  struct Slot {
    mlir::Type type;
    // A constructor call or a store initialized the object; when one no
    // longer does (a pass inlined or removed it), the slot is not checked.
    bool visibleInit = false;
    // Destructor calls and destroy operations naming the object.
    unsigned destroySites = 0;
    // The ownership class the destroy operations named, if any.
    std::string ownership;
    // An argument slot whose object the callee destroys.
    bool calleeDestroyed = false;
  };
  llvm::DenseMap<mlir::Operation *, Slot> slots;
  bool recorded = false;
  // An inlining pass ran: a constructor or destructor call that disappeared
  // may have been inlined, so such slots are not checked from then on.
  bool inlined = false;
};

/// Checks object lifetimes in `module`, recording the results under `point`.
/// Fails in `Error` mode when a violation is found. `baseline` may be null.
mlir::LogicalResult verifyObjectLifetimes(mlir::ModuleOp module,
                                          llvm::StringRef point,
                                          ObjectLifetimeCheck mode,
                                          ObjectLifetimeBaseline *baseline);

/// Adds a check after every pass that `pm` runs. `baseline` must outlive the
/// pass manager's run.
void addObjectLifetimeInstrumentation(mlir::PassManager &pm,
                                      ObjectLifetimeCheck mode,
                                      ObjectLifetimeBaseline *baseline);

/// Replaces every `cir.obj.destroy` under `root` with its body.
mlir::LogicalResult expandObjectOps(mlir::Operation *root);

/// Erases the functions, variables, aliases and declarations of `module`
/// that nothing live references, by ClangIR linkage with LLVM GlobalDCE's
/// roots (the `cir-symbol-dce` pass). Without `linkonce`, linkonce
/// definitions stay: an object whose symbol table was written from another
/// module may offer them to the linker.
mlir::SymbolDCEResult eraseDeadSymbols(mlir::ModuleOp module,
                                       bool linkonce = true);

class FuncOp;

/// What promoteStructuredLocals promotes.
struct PromoteStructuredLocalsOptions {
  /// Only the types every Android ABI passes as they are (bool, pointer,
  /// float, double, 8- to 64-bit integers), and not the slots
  /// CallConvLowering coerces values through: for a function that
  /// CallConvLowering has not lowered yet.
  bool abiSafeTypesOnly = true;
  /// A remark on each slot left in memory, with why.
  bool remarks = false;
  /// Whether a value that leaves a `cir.if`, `cir.scope` or `cir.ternary`
  /// becomes a new result of the op.
  bool opResults = true;
  /// Forward the one whole store into a record local to the loads, member
  /// loads and copies out of it that run after the store, then drop the
  /// local (`forward-records`).
  bool forwardRecords = false;
  /// With forwardRecords, read a zero fill of -ftrivial-auto-var-init as the
  /// record local's initial value, not as another write
  /// (`forward-records-auto-var-init`).
  bool forwardRecordsAutoVarInit = false;
  /// Forward a member store into a record local whose address does not
  /// escape to the later loads of that member (`forward-members`).
  bool forwardMembers = false;
  /// Also forward a `cir.copy` into such a local: a member load the copy
  /// reaches reads the same member of the copy's source, right after the
  /// copy; a local left with no reads is erased (`forward-copies`).
  bool forwardCopies = false;
  /// With forward-copies, also give a whole read of such a local, a record
  /// load or a copy out, the value of the copy's source where it runs, and
  /// repeat the forwarding until nothing changes (`forward-copies-whole`).
  bool forwardCopiesWhole = false;
  /// Split a `cir.copy` of a small struct from an argument into a local
  /// whose address goes to a call into member loads and stores
  /// (`split-copies`).
  bool splitCopies = false;
};

/// How many slots promoteStructuredLocals promoted, and why it left the
/// others.
struct PromoteStructuredLocalsCounts {
  enum class Refusal : unsigned {
    /// Promoted.
    None,
    /// The type, or the rule before CallConvLowering.
    Type,
    /// A dynamic alloca, or one that is not at the start of a region that
    /// makes a fresh slot each time it is entered.
    Placement,
    /// A use other than plain loads, stores, whole copies and markers.
    Use,
    /// A use under an op whose control flow the pass does not model.
    RegionOp,
    /// The value is needed after a structured op whose regions change it.
    ExitValue,
    /// The value is carried from one iteration of a loop to the next.
    LoopCarried,
    /// The value falls through from one case of a switch into the next.
    CaseEntry,
    /// The value leaves through a break or continue that leaves several ops.
    MultiLevelExit,
    /// A handler or cleanup reads a value its protected region changes.
    Exception,
    /// The value is too many joins away.
    Depth,
    /// The function has control flow the pass does not model.
    Function,
    NumRefusals
  };
  static const char *getRefusalName(Refusal why);

  uint64_t slots[static_cast<unsigned>(Refusal::NumRefusals)] = {};
  uint64_t newBlockArguments = 0;
  uint64_t newOpResults = 0;
  /// Record locals forward-records forwarded and dropped.
  uint64_t forwardedRecords = 0;
  /// Of those, the ones whose auto-init fill went with them
  /// (forward-records-auto-var-init).
  uint64_t forwardedRecordsWithFill = 0;
  /// Member loads forward-members replaced with the stored value.
  uint64_t forwardedMembers = 0;
  /// Zero fills of -ftrivial-auto-var-init read as stores
  /// (-cir-structured-mem2reg-auto-var-init).
  uint64_t autoVarInitFills = 0;
  /// Member loads forward-copies replaced with a load of the copy's source.
  uint64_t forwardedCopies = 0;
  /// Whole reads forward-copies-whole gave the value of a copy's source.
  uint64_t forwardedWhole = 0;
  /// Copies split-copies split into member loads and stores.
  uint64_t splitCopies = 0;
  /// Record locals forward-copies erased once nothing read them.
  uint64_t erasedLocals = 0;
  /// Union locals given an integer type of their size
  /// (-cir-structured-mem2reg-union-puns).
  uint64_t retypedUnionPuns = 0;
};

/// Promotes the locals of `func`, which is structured ClangIR, to SSA values
/// where their loads and stores sit in nested regions of the structured ops.
/// Thread-safe across functions. `counts` may be null.
void promoteStructuredLocals(FuncOp func,
                             const PromoteStructuredLocalsOptions &options,
                             PromoteStructuredLocalsCounts *counts);

/// Records on `module` what LoweringPrepare reads from `astCtx` and the other
/// module attributes do not give, so that LoweringPrepare built without an
/// ASTContext gives the same output. The pass removes the record when it is
/// done. Fails, with an error on the module, when the attributes would not
/// give the same answers.
mlir::LogicalResult writeLoweringPrepareFacts(mlir::ModuleOp module,
                                              clang::ASTContext &astCtx);

struct SROARules;
/// Splits the record and array locals of `func` into one local per member,
/// as `cir-sroa` does, under `rules` (all off when null). Thread-safe across
/// functions. Returns whether it split any local. A nonzero `maxSlotBytes`
/// leaves larger locals whole. `refusedCopies`, when given, counts the locals
/// `refuseUnsplitCopies` left whole.
bool destructureLocals(FuncOp func, mlir::SROAStatistics statistics = {},
                       uint64_t maxSlotBytes = 0,
                       const SROARules *rules = nullptr,
                       llvm::Statistic *refusedCopies = nullptr);

} // namespace cir

#endif // CLANG_CIR_DIALECT_PASSES_H
