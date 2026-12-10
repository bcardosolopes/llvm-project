//===- ModuleImport.cpp - LLVM to MLIR conversion ---------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the import of an LLVM IR module into an LLVM dialect
// module.
//
//===----------------------------------------------------------------------===//

#include "mlir/Target/LLVMIR/ModuleImport.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/Target/LLVMIR/Import.h"

#include "AttrKindDetail.h"
#include "DebugImporter.h"
#include "LoopAnnotationImporter.h"

#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/Matchers.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "mlir/Target/LLVMIR/DataLayoutImporter.h"
#include "mlir/Tools/mlir-translate/Translation.h"

#include "llvm/ADT/DepthFirstIterator.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/IR/Comdat.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DebugProgramInstruction.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Metadata.h"
#include "llvm/IR/Operator.h"
#include "llvm/Support/LogicalResult.h"
#include "llvm/Support/ModRef.h"
#include <atomic>
#include <optional>

using namespace mlir;
using namespace mlir::LLVM;
using namespace mlir::LLVM::detail;

#include "mlir/Dialect/LLVMIR/LLVMConversionEnumsFromLLVM.inc"

/// Upper bound on the characters a diagnostic renders for an LLVM entity, or 0
/// for no bound. Rendering one is unbounded by nature: a GlobalVariable prints
/// its entire initializer, a large constant aggregate prints every element, and
/// MDNode::print walks the node's whole operand tree. On a merged Android
/// library that reaches tens of megabytes for a single diagnostic.
///
/// The kind and the source location are emitted ahead of the rendering, so a
/// bound never costs the two facts a reader needs first; it only shortens the
/// operand tail. Raise it, or set it to 0, when investigating one specific
/// kind.
/// setImportCalleeAddressesAsConstants.
static std::atomic<bool> importCalleeAddressesAsConstants{false};

void mlir::setImportCalleeAddressesAsConstants(bool enable) {
  importCalleeAddressesAsConstants = enable;
}

[[clang::no_destroy]] static llvm::cl::opt<unsigned> maxDiagLength(
    "mlir-diag-max-length", llvm::cl::init(1024), llvm::cl::Hidden,
    llvm::cl::desc("Maximum number of characters an MLIR import diagnostic "
                   "renders for an LLVM value or metadata node (0 = no "
                   "limit)"));

/// Off by default, and on with the pass import: otherwise the import drops
/// the context-sensitive profile summary module flag, as upstream's does.
[[clang::no_destroy]] static llvm::cl::opt<bool> importCSProfileSummary(
    "mlir-import-cs-profile-summary", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("Import the CSProfileSummary module flag (the "
                   "context-sensitive profile's summary) as a profile "
                   "summary"));

/// Off by default, and on with the pass import: otherwise a zero aggregate
/// without elements imports as upstream's import makes it (an
/// `llvm.mlir.undef` root with nothing inserted).
[[clang::no_destroy]] static llvm::cl::opt<bool> importEmptyZeroAsZero(
    "mlir-import-empty-zero-aggregate", llvm::cl::init(false), llvm::cl::Hidden,
    llvm::cl::desc("Import a zero aggregate without elements (an empty "
                   "landingpad filter) as llvm.mlir.zero"));

namespace {
/// A raw_ostream that stops appending once `limit` characters have been
/// written, so a rendering costs at most `limit` bytes of string rather than
/// however large the entity happens to be. Truncating a finished std::string
/// bounds the message but not the allocation: the printer has already grown and
/// recopied the whole thing by then, which on the motivating path -- a
/// per-instruction diagnostic over a merged library -- is the cost that
/// mattered.
///
/// The traversal inside the printer is not bounded by this; LLVM's AsmWriter
/// has no way to be told to stop early. What this removes is the unbounded
/// buffer and its reallocation, which is where the megabytes went.
class BoundedStream : public llvm::raw_ostream {
public:
  BoundedStream(std::string &out, size_t limit) : out(out), limit(limit) {
    SetUnbuffered();
  }
  bool truncated() const { return didTruncate; }

private:
  void write_impl(const char *ptr, size_t size) override {
    pos += size;
    if (limit == 0) {
      out.append(ptr, size);
      return;
    }
    if (out.size() >= limit) {
      didTruncate = true;
      return;
    }
    size_t room = limit - out.size();
    if (size > room) {
      out.append(ptr, room);
      didTruncate = true;
      return;
    }
    out.append(ptr, size);
  }
  uint64_t current_pos() const override { return pos; }

  std::string &out;
  size_t limit;
  uint64_t pos = 0;
  bool didTruncate = false;
};
} // namespace

/// Renders through `print` into a string of at most `maxDiagLength` characters.
template <typename PrintFn>
static std::string renderBounded(PrintFn print) {
  std::string str;
  BoundedStream os(str, maxDiagLength);
  print(os);
  os.flush();
  if (os.truncated())
    str += "... <truncated>";
  return str;
}

// Utility to print an LLVM metadata node as a string for passing to
// emitError(), for callers that have no ModuleImport to borrow a slot tracker
// from. Constructing a tracker per call is only acceptable because the callers
// are the module-flag converters, which run a handful of times per module;
// anything reached per instruction must use ModuleImport::renderMetadata.
static std::string diagMDUntracked(const llvm::Metadata *node,
                                   const llvm::Module *module) {
  return renderBounded([&](llvm::raw_ostream &os) {
    node->print(os, module, /*IsForDebug=*/true);
  });
}

llvm::ModuleSlotTracker &ModuleImport::getDiagSlotTracker() {
  // ShouldInitializeAllMetadata must stay true: without the pre-pass a node
  // reached only from an instruction has no slot, and AsmWriter falls back to
  // printing its address, so the diagnostic reads `<0x7f..> = distinct
  // !{<0x7f..>, i32 42}`. That is nondeterministic and ungroupable. The cost of
  // the pre-pass is why this tracker is hoisted rather than skipped -- it is
  // paid once per import instead of once per rendering.
  if (!diagSlotTracker)
    diagSlotTracker = std::make_unique<llvm::ModuleSlotTracker>(
        llvmModule.get(), /*ShouldInitializeAllMetadata=*/true);
  return *diagSlotTracker;
}

std::string ModuleImport::renderValue(const llvm::Value &value) {
  return renderBounded([&](llvm::raw_ostream &os) {
    // A GlobalValue renders its full definition -- for a merged vtable or
    // string table that is megabytes -- so print globals by name and type only.
    if (const auto *global = llvm::dyn_cast<llvm::GlobalValue>(&value)) {
      global->printAsOperand(os, /*PrintType=*/true, getDiagSlotTracker());
      return;
    }
    value.print(os, getDiagSlotTracker());
  });
}

std::string ModuleImport::renderMetadata(const llvm::Metadata *node) {
  return renderBounded([&](llvm::raw_ostream &os) {
    node->print(os, getDiagSlotTracker(), llvmModule.get(),
                /*IsForDebug=*/true);
  });
}

/// Returns the name of the global_ctors global variables.
static constexpr StringRef getGlobalCtorsVarName() {
  return "llvm.global_ctors";
}

/// Prefix used for symbols of nameless llvm globals.
static constexpr StringRef getNamelessGlobalPrefix() {
  return "mlir.llvm.nameless_global";
}

/// Returns the name of the global_dtors global variables.
static constexpr StringRef getGlobalDtorsVarName() {
  return "llvm.global_dtors";
}

/// Returns the symbol name for the module-level comdat operation. It must not
/// conflict with the user namespace.
static constexpr StringRef getGlobalComdatOpName() {
  return "__llvm_global_comdat";
}

/// Converts the sync scope identifier of `inst` to the string representation
/// necessary to build an atomic LLVM dialect operation. Returns the empty
/// string if the operation has either no sync scope or the default system-level
/// sync scope attached. The atomic operations only set their sync scope
/// attribute if they have a non-default sync scope attached.
static StringRef getLLVMSyncScope(llvm::Instruction *inst) {
  std::optional<llvm::SyncScope::ID> syncScopeID =
      llvm::getAtomicSyncScopeID(inst);
  if (!syncScopeID)
    return "";

  // Search the sync scope name for the given identifier. The default
  // system-level sync scope thereby maps to the empty string.
  SmallVector<StringRef> syncScopeName;
  llvm::LLVMContext &llvmContext = inst->getContext();
  llvmContext.getSyncScopeNames(syncScopeName);
  auto *it = llvm::find_if(syncScopeName, [&](StringRef name) {
    return *syncScopeID == llvmContext.getOrInsertSyncScopeID(name);
  });
  if (it != syncScopeName.end())
    return *it;
  llvm_unreachable("incorrect sync scope identifier");
}

/// Converts an array of unsigned indices to a signed integer position array.
static SmallVector<int64_t> getPositionFromIndices(ArrayRef<unsigned> indices) {
  SmallVector<int64_t> position;
  llvm::append_range(position, indices);
  return position;
}

/// Converts the LLVM instructions that have a generated MLIR builder. Using a
/// static implementation method called from the module import ensures the
/// builders have to use the `moduleImport` argument and cannot directly call
/// import methods. As a result, both the intrinsic and the instruction MLIR
/// builders have to use the `moduleImport` argument and none of them has direct
/// access to the private module import methods.
static LogicalResult convertInstructionImpl(OpBuilder &odsBuilder,
                                            llvm::Instruction *inst,
                                            ModuleImport &moduleImport,
                                            LLVMImportInterface &iface) {
  // Copy the operands to an LLVM operands array reference for conversion.
  SmallVector<llvm::Value *> operands(inst->operands());
  ArrayRef<llvm::Value *> llvmOperands(operands);

  // Convert all instructions that provide an MLIR builder.
  if (iface.isConvertibleInstruction(inst->getOpcode()))
    return iface.convertInstruction(odsBuilder, inst, llvmOperands,
                                    moduleImport);
  // TODO: Implement the `convertInstruction` hooks in the
  // `LLVMDialectLLVMIRImportInterface` and move the following include there.
#include "mlir/Dialect/LLVMIR/LLVMOpFromLLVMIRConversions.inc"

  return failure();
}

/// Get a topologically sorted list of blocks for the given basic blocks.
static SetVector<llvm::BasicBlock *>
getTopologicallySortedBlocks(ArrayRef<llvm::BasicBlock *> basicBlocks) {
  SetVector<llvm::BasicBlock *> blocks;
  for (llvm::BasicBlock *basicBlock : basicBlocks) {
    if (!blocks.contains(basicBlock)) {
      llvm::ReversePostOrderTraversal<llvm::BasicBlock *> traversal(basicBlock);
      blocks.insert_range(traversal);
    }
  }
  assert(blocks.size() == basicBlocks.size() && "some blocks are not sorted");
  return blocks;
}

ModuleImport::ModuleImport(ModuleOp mlirModule,
                           std::unique_ptr<llvm::Module> llvmModule,
                           bool emitExpensiveWarnings,
                           bool importEmptyDICompositeTypes,
                           bool preferUnregisteredIntrinsics,
                           bool importStructsAsLiterals,
                           bool flatCompositeTypes, bool compactLocations,
                           bool passImport, bool keepCallTypes)
    : builder(mlirModule->getContext()), context(mlirModule->getContext()),
      mlirModule(mlirModule), llvmModule(std::move(llvmModule)),
      iface(mlirModule->getContext()),
      typeTranslator(*mlirModule->getContext(), importStructsAsLiterals),
      debugImporter(std::make_unique<DebugImporter>(
          mlirModule,
          [this](llvm::GlobalValue *global) -> StringRef {
            auto *variable = dyn_cast<llvm::GlobalVariable>(global);
            if (variable && !variable->hasName())
              return getOrCreateNamelessSymbolName(variable).getValue();
            return global->getName();
          },
          importEmptyDICompositeTypes, flatCompositeTypes, compactLocations,
          passImport)),
      loopAnnotationImporter(
          std::make_unique<LoopAnnotationImporter>(*this, builder)),
      emitExpensiveWarnings(emitExpensiveWarnings),
      preferUnregisteredIntrinsics(preferUnregisteredIntrinsics),
      passImport(passImport), keepCallTypes(keepCallTypes) {
  builder.setInsertionPointToStart(mlirModule.getBody());
}

FailureOr<ModuleImport::OperandBundles>
ModuleImport::convertOperandBundles(llvm::CallBase *call) {
  SmallVector<Value> operands;
  SmallVector<int32_t> sizes;
  SmallVector<Attribute> tags;
  for (unsigned i = 0, e = call->getNumOperandBundles(); i != e; ++i) {
    llvm::OperandBundleUse bundle = call->getOperandBundleAt(i);
    for (const llvm::Use &input : bundle.Inputs) {
      if (isa<llvm::MetadataAsValue>(input.get()))
        return emitError(translateLoc(call->getDebugLoc()))
               << "unhandled operand bundle \"" << bundle.getTagName()
               << "\": a metadata input has no dialect representation: "
               << renderValue(*call);
      FailureOr<Value> converted = convertValue(input.get());
      if (failed(converted))
        return failure();
      operands.push_back(*converted);
    }
    sizes.push_back(bundle.Inputs.size());
    tags.push_back(builder.getStringAttr(bundle.getTagName()));
  }
  return OperandBundles{std::move(operands),
                        builder.getDenseI32ArrayAttr(sizes),
                        builder.getArrayAttr(tags)};
}

ComdatOp ModuleImport::getGlobalComdatOp() {
  if (globalComdatOp)
    return globalComdatOp;

  OpBuilder::InsertionGuard guard(builder);
  builder.setInsertionPointToEnd(mlirModule.getBody());
  globalComdatOp =
      ComdatOp::create(builder, mlirModule.getLoc(), getGlobalComdatOpName());
  globalInsertionOp = globalComdatOp;
  return globalComdatOp;
}

LogicalResult ModuleImport::processTBAAMetadata(const llvm::MDNode *node) {
  Location loc = mlirModule.getLoc();

  // If `node` is a valid TBAA root node, then return its optional identity
  // string, otherwise return failure.
  auto getIdentityIfRootNode =
      [&](const llvm::MDNode *node) -> FailureOr<std::optional<StringRef>> {
    // Root node, e.g.:
    //   !0 = !{!"Simple C/C++ TBAA"}
    //   !1 = !{}
    if (node->getNumOperands() > 1)
      return failure();
    // If the operand is MDString, then assume that this is a root node.
    if (node->getNumOperands() == 1)
      if (const auto *op0 = dyn_cast<const llvm::MDString>(node->getOperand(0)))
        return std::optional<StringRef>{op0->getString()};
    return std::optional<StringRef>{};
  };

  // If `node` looks like a TBAA type descriptor metadata,
  // then return true, if it is a valid node, and false otherwise.
  // If it does not look like a TBAA type descriptor metadata, then
  // return std::nullopt.
  // If `identity` and `memberTypes/Offsets` are non-null, then they will
  // contain the converted metadata operands for a valid TBAA node (i.e. when
  // true is returned).
  auto isTypeDescriptorNode = [&](const llvm::MDNode *node,
                                  StringRef *identity = nullptr,
                                  SmallVectorImpl<TBAAMemberAttr> *members =
                                      nullptr) -> std::optional<bool> {
    unsigned numOperands = node->getNumOperands();
    // Type descriptor, e.g.:
    //   !1 = !{!"int", !0, /*optional*/i64 0} /* scalar int type */
    //   !2 = !{!"agg_t", !1, i64 0} /* struct agg_t { int x; } */
    if (numOperands < 2)
      return std::nullopt;

    // TODO: support "new" format (D41501) for type descriptors,
    //       where the first operand is an MDNode.
    const auto *identityNode =
        dyn_cast<const llvm::MDString>(node->getOperand(0));
    if (!identityNode)
      return std::nullopt;

    // This should be a type descriptor node.
    if (identity)
      *identity = identityNode->getString();

    for (unsigned pairNum = 0, e = numOperands / 2; pairNum < e; ++pairNum) {
      const auto *memberNode =
          dyn_cast<const llvm::MDNode>(node->getOperand(2 * pairNum + 1));
      if (!memberNode) {
        emitError(loc) << "operand '" << 2 * pairNum + 1
                       << "' must be MDNode: " << renderMetadata(node);
        return false;
      }
      int64_t offset = 0;
      if (2 * pairNum + 2 >= numOperands) {
        // Allow for optional 0 offset in 2-operand nodes.
        if (numOperands != 2) {
          emitError(loc) << "missing member offset: " << renderMetadata(node);
          return false;
        }
      } else {
        auto *offsetCI = llvm::mdconst::dyn_extract<llvm::ConstantInt>(
            node->getOperand(2 * pairNum + 2));
        if (!offsetCI) {
          emitError(loc) << "operand '" << 2 * pairNum + 2
                         << "' must be ConstantInt: " << renderMetadata(node);
          return false;
        }
        offset = offsetCI->getZExtValue();
      }

      if (members)
        members->push_back(TBAAMemberAttr::get(
            cast<TBAANodeAttr>(tbaaMapping.lookup(memberNode)), offset));
    }

    return true;
  };

  // If `node` looks like a TBAA access tag metadata,
  // then return true, if it is a valid node, and false otherwise.
  // If it does not look like a TBAA access tag metadata, then
  // return std::nullopt.
  // If the other arguments are non-null, then they will contain
  // the converted metadata operands for a valid TBAA node (i.e. when true is
  // returned).
  auto isTagNode = [&](const llvm::MDNode *node,
                       TBAATypeDescriptorAttr *baseAttr = nullptr,
                       TBAATypeDescriptorAttr *accessAttr = nullptr,
                       int64_t *offset = nullptr,
                       bool *isConstant = nullptr) -> std::optional<bool> {
    // Access tag, e.g.:
    //   !3 = !{!1, !1, i64 0} /* scalar int access */
    //   !4 = !{!2, !1, i64 0} /* agg_t::x access */
    //
    // Optional 4th argument is ConstantInt 0/1 identifying whether
    // the location being accessed is "constant" (see for details:
    // https://llvm.org/docs/LangRef.html#representation).
    unsigned numOperands = node->getNumOperands();
    if (numOperands != 3 && numOperands != 4)
      return std::nullopt;
    const auto *baseMD = dyn_cast<const llvm::MDNode>(node->getOperand(0));
    const auto *accessMD = dyn_cast<const llvm::MDNode>(node->getOperand(1));
    auto *offsetCI =
        llvm::mdconst::dyn_extract<llvm::ConstantInt>(node->getOperand(2));
    if (!baseMD || !accessMD || !offsetCI)
      return std::nullopt;
    // TODO: support "new" TBAA format, if needed (see D41501).
    // In the "old" format the first operand of the access type
    // metadata is MDString. We have to distinguish the formats,
    // because access tags have the same structure, but different
    // meaning for the operands.
    if (accessMD->getNumOperands() < 1 ||
        !isa<llvm::MDString>(accessMD->getOperand(0)))
      return std::nullopt;
    bool isConst = false;
    if (numOperands == 4) {
      auto *isConstantCI =
          llvm::mdconst::dyn_extract<llvm::ConstantInt>(node->getOperand(3));
      if (!isConstantCI) {
        emitError(loc) << "operand '3' must be ConstantInt: "
                       << renderMetadata(node);
        return false;
      }
      isConst = isConstantCI->getValue()[0];
    }
    if (baseAttr)
      *baseAttr = cast<TBAATypeDescriptorAttr>(tbaaMapping.lookup(baseMD));
    if (accessAttr)
      *accessAttr = cast<TBAATypeDescriptorAttr>(tbaaMapping.lookup(accessMD));
    if (offset)
      *offset = offsetCI->getZExtValue();
    if (isConstant)
      *isConstant = isConst;
    return true;
  };

  // Do a post-order walk over the TBAA Graph. Since a correct TBAA Graph is a
  // DAG, a post-order walk guarantees that we convert any metadata node we
  // depend on, prior to converting the current node.
  DenseSet<const llvm::MDNode *> seen;
  SmallVector<const llvm::MDNode *> workList;
  workList.push_back(node);
  while (!workList.empty()) {
    const llvm::MDNode *current = workList.back();
    if (tbaaMapping.contains(current)) {
      // Already converted. Just pop from the worklist.
      workList.pop_back();
      continue;
    }

    // If any child of this node is not yet converted, don't pop the current
    // node from the worklist but push the not-yet-converted children in the
    // front of the worklist.
    bool anyChildNotConverted = false;
    for (const llvm::MDOperand &operand : current->operands())
      if (auto *childNode = dyn_cast_or_null<const llvm::MDNode>(operand.get()))
        if (!tbaaMapping.contains(childNode)) {
          workList.push_back(childNode);
          anyChildNotConverted = true;
        }

    if (anyChildNotConverted) {
      // If this is the second time we failed to convert an element in the
      // worklist it must be because a child is dependent on it being converted
      // and we have a cycle in the graph. Cycles are not allowed in TBAA
      // graphs.
      if (!seen.insert(current).second)
        return emitError(loc)
               << "has cycle in TBAA graph: " << renderMetadata(current);

      continue;
    }

    // Otherwise simply import the current node.
    workList.pop_back();

    FailureOr<std::optional<StringRef>> rootNodeIdentity =
        getIdentityIfRootNode(current);
    if (succeeded(rootNodeIdentity)) {
      StringAttr stringAttr = *rootNodeIdentity
                                  ? builder.getStringAttr(**rootNodeIdentity)
                                  : nullptr;
      // The root nodes do not have operands, so we can create
      // the TBAARootAttr on the first walk.
      tbaaMapping.insert({current, builder.getAttr<TBAARootAttr>(stringAttr)});
      continue;
    }

    StringRef identity;
    SmallVector<TBAAMemberAttr> members;
    if (std::optional<bool> isValid =
            isTypeDescriptorNode(current, &identity, &members)) {
      assert(isValid.value() && "type descriptor node must be valid");

      tbaaMapping.insert(
          {current, builder.getAttr<TBAATypeDescriptorAttr>(
                        identity, members, /*parent=*/TBAANodeAttr{},
                        /*size=*/int64_t{0})});
      continue;
    }

    TBAATypeDescriptorAttr baseAttr, accessAttr;
    int64_t offset;
    bool isConstant;
    if (std::optional<bool> isValid =
            isTagNode(current, &baseAttr, &accessAttr, &offset, &isConstant)) {
      assert(isValid.value() && "access tag node must be valid");
      tbaaMapping.insert(
          {current, builder.getAttr<TBAATagAttr>(baseAttr, accessAttr, offset,
                                                 isConstant, /*size=*/0)});
      continue;
    }

    return emitError(loc) << "unsupported TBAA node format: "
                          << renderMetadata(current);
  }
  return success();
}

LogicalResult
ModuleImport::processAccessGroupMetadata(const llvm::MDNode *node) {
  Location loc = mlirModule.getLoc();
  if (failed(loopAnnotationImporter->translateAccessGroup(node, loc)))
    return emitError(loc) << "unsupported access group node: "
                          << renderMetadata(node);
  return success();
}

LogicalResult
ModuleImport::processAliasScopeMetadata(const llvm::MDNode *node) {
  Location loc = mlirModule.getLoc();
  // Helper that verifies the node has a self reference operand.
  auto verifySelfRef = [](const llvm::MDNode *node) {
    return node->getNumOperands() != 0 &&
           node == dyn_cast<llvm::MDNode>(node->getOperand(0));
  };
  auto verifySelfRefOrString = [](const llvm::MDNode *node) {
    return node->getNumOperands() != 0 &&
           (node == dyn_cast<llvm::MDNode>(node->getOperand(0)) ||
            isa<llvm::MDString>(node->getOperand(0)));
  };
  // Helper that verifies the given operand is a string or does not exist.
  auto verifyDescription = [](const llvm::MDNode *node, unsigned idx) {
    return idx >= node->getNumOperands() ||
           isa<llvm::MDString>(node->getOperand(idx));
  };

  auto getIdAttr = [&](const llvm::MDNode *node) -> Attribute {
    if (verifySelfRef(node))
      return DistinctAttr::create(builder.getUnitAttr());

    auto *name = cast<llvm::MDString>(node->getOperand(0));
    return builder.getStringAttr(name->getString());
  };

  // Helper that creates an alias scope domain attribute.
  auto createAliasScopeDomainOp = [&](const llvm::MDNode *aliasDomain) {
    StringAttr description = nullptr;
    if (aliasDomain->getNumOperands() >= 2)
      if (auto *operand = dyn_cast<llvm::MDString>(aliasDomain->getOperand(1)))
        description = builder.getStringAttr(operand->getString());
    Attribute idAttr = getIdAttr(aliasDomain);
    return builder.getAttr<AliasScopeDomainAttr>(idAttr, description);
  };

  // Collect the alias scopes and domains to translate them.
  for (const llvm::MDOperand &operand : node->operands()) {
    if (const auto *scope = dyn_cast<llvm::MDNode>(operand)) {
      llvm::AliasScopeNode aliasScope(scope);
      const llvm::MDNode *domain = aliasScope.getDomain();

      // Verify the scope node points to valid scope metadata which includes
      // verifying its domain. Perform the verification before looking it up in
      // the alias scope mapping since it could have been inserted as a domain
      // node before.
      if (!verifySelfRefOrString(scope) || !domain ||
          !verifyDescription(scope, 2))
        return emitError(loc)
               << "unsupported alias scope node: " << renderMetadata(scope);
      if (!verifySelfRefOrString(domain) || !verifyDescription(domain, 1))
        return emitError(loc)
               << "unsupported alias domain node: " << renderMetadata(domain);

      if (aliasScopeMapping.contains(scope))
        continue;

      // Convert the domain metadata node if it has not been translated before.
      auto it = aliasScopeMapping.find(aliasScope.getDomain());
      if (it == aliasScopeMapping.end()) {
        auto aliasScopeDomainOp = createAliasScopeDomainOp(domain);
        it = aliasScopeMapping.try_emplace(domain, aliasScopeDomainOp).first;
      }

      // Convert the scope metadata node if it has not been converted before.
      StringAttr description = nullptr;
      if (!aliasScope.getName().empty())
        description = builder.getStringAttr(aliasScope.getName());
      Attribute idAttr = getIdAttr(scope);
      auto aliasScopeOp = builder.getAttr<AliasScopeAttr>(
          idAttr, cast<AliasScopeDomainAttr>(it->second), description);

      aliasScopeMapping.try_emplace(aliasScope.getNode(), aliasScopeOp);
    }
  }
  return success();
}

FailureOr<SmallVector<AliasScopeAttr>>
ModuleImport::lookupAliasScopeAttrs(const llvm::MDNode *node) const {
  SmallVector<AliasScopeAttr> aliasScopes;
  aliasScopes.reserve(node->getNumOperands());
  for (const llvm::MDOperand &operand : node->operands()) {
    auto *node = cast<llvm::MDNode>(operand.get());
    aliasScopes.push_back(
        dyn_cast_or_null<AliasScopeAttr>(aliasScopeMapping.lookup(node)));
  }
  // Return failure if one of the alias scope lookups failed.
  if (llvm::is_contained(aliasScopes, nullptr))
    return failure();
  return aliasScopes;
}

void ModuleImport::addDebugIntrinsic(llvm::CallInst *intrinsic) {
  debugIntrinsics.insert(intrinsic);
}

void ModuleImport::addDebugRecord(llvm::DbgVariableRecord *dbgRecord) {
  if (!dbgRecords.contains(dbgRecord))
    dbgRecords.insert(dbgRecord);
}

static Attribute convertCGProfileModuleFlagValue(ModuleOp mlirModule,
                                                 llvm::MDTuple *mdTuple) {
  auto getLLVMFunction =
      [&](const llvm::MDOperand &funcMDO) -> llvm::Function * {
    auto *f = cast_or_null<llvm::ValueAsMetadata>(funcMDO);
    // nullptr is a valid value for the function pointer.
    if (!f)
      return nullptr;
    auto *llvmFn = cast<llvm::Function>(f->getValue()->stripPointerCasts());
    return llvmFn;
  };

  // Each tuple element becomes one ModuleFlagCGProfileEntryAttr.
  SmallVector<Attribute> cgProfile;
  for (unsigned i = 0; i < mdTuple->getNumOperands(); i++) {
    const llvm::MDOperand &mdo = mdTuple->getOperand(i);
    auto *cgEntry = cast<llvm::MDNode>(mdo);
    llvm::Constant *llvmConstant =
        cast<llvm::ConstantAsMetadata>(cgEntry->getOperand(2))->getValue();
    uint64_t count = cast<llvm::ConstantInt>(llvmConstant)->getZExtValue();
    auto *fromFn = getLLVMFunction(cgEntry->getOperand(0));
    auto *toFn = getLLVMFunction(cgEntry->getOperand(1));
    // FlatSymbolRefAttr::get(mlirModule->getContext(), llvmFn->getName());
    cgProfile.push_back(ModuleFlagCGProfileEntryAttr::get(
        mlirModule->getContext(),
        fromFn ? FlatSymbolRefAttr::get(mlirModule->getContext(),
                                        fromFn->getName())
               : nullptr,
        toFn ? FlatSymbolRefAttr::get(mlirModule->getContext(), toFn->getName())
             : nullptr,
        count));
  }
  return ArrayAttr::get(mlirModule->getContext(), cgProfile);
}

/// Extract a two element `MDTuple` from a `MDOperand`. Emit a warning in case
/// something else is found.
static llvm::MDTuple *getTwoElementMDTuple(ModuleOp mlirModule,
                                           const llvm::Module *llvmModule,
                                           const llvm::MDOperand &md) {
  auto *tupleEntry = dyn_cast_or_null<llvm::MDTuple>(md);
  if (!tupleEntry || tupleEntry->getNumOperands() != 2)
    emitWarning(mlirModule.getLoc()) << "expected 2-element tuple metadata: "
                                     << diagMDUntracked(md, llvmModule);
  return tupleEntry;
}

/// Extract a constant metadata value from a two element tuple (<key, value>).
/// Return nullptr if requirements are not met. A warning is emitted if the
/// `matchKey` is different from the tuple's key.
static llvm::ConstantAsMetadata *getConstantMDFromKeyValueTuple(
    ModuleOp mlirModule, const llvm::Module *llvmModule,
    const llvm::MDOperand &md, StringRef matchKey, bool optional = false) {
  llvm::MDTuple *tupleEntry = getTwoElementMDTuple(mlirModule, llvmModule, md);
  if (!tupleEntry)
    return nullptr;
  auto *keyMD = dyn_cast<llvm::MDString>(tupleEntry->getOperand(0));
  if (!keyMD || keyMD->getString() != matchKey) {
    if (!optional)
      emitWarning(mlirModule.getLoc())
          << "expected '" << matchKey << "' key, but found: "
          << diagMDUntracked(tupleEntry->getOperand(0), llvmModule);
    return nullptr;
  }

  return dyn_cast<llvm::ConstantAsMetadata>(tupleEntry->getOperand(1));
}

/// Extract an integer value from a two element tuple (<key, value>).
/// Fail if requirements are not met. A warning is emitted if the
/// found value isn't a LLVM constant integer.
static FailureOr<uint64_t>
convertInt64FromKeyValueTuple(ModuleOp mlirModule,
                              const llvm::Module *llvmModule,
                              const llvm::MDOperand &md, StringRef matchKey) {
  llvm::ConstantAsMetadata *valMD =
      getConstantMDFromKeyValueTuple(mlirModule, llvmModule, md, matchKey);
  if (!valMD)
    return failure();

  if (auto *cstInt = dyn_cast<llvm::ConstantInt>(valMD->getValue()))
    return cstInt->getZExtValue();

  emitWarning(mlirModule.getLoc())
      << "expected integer metadata value for key '" << matchKey
      << "': " << diagMDUntracked(md, llvmModule);
  return failure();
}

static std::optional<ProfileSummaryFormatKind>
convertProfileSummaryFormat(ModuleOp mlirModule, const llvm::Module *llvmModule,
                            const llvm::MDOperand &formatMD) {
  auto *tupleEntry = getTwoElementMDTuple(mlirModule, llvmModule, formatMD);
  if (!tupleEntry)
    return std::nullopt;

  llvm::MDString *keyMD = dyn_cast<llvm::MDString>(tupleEntry->getOperand(0));
  if (!keyMD || keyMD->getString() != "ProfileFormat") {
    emitWarning(mlirModule.getLoc())
        << "expected 'ProfileFormat' key: "
        << diagMDUntracked(tupleEntry->getOperand(0), llvmModule);
    return std::nullopt;
  }

  llvm::MDString *valMD = dyn_cast<llvm::MDString>(tupleEntry->getOperand(1));
  std::optional<ProfileSummaryFormatKind> fmtKind =
      symbolizeProfileSummaryFormatKind(valMD->getString());
  if (!fmtKind) {
    emitWarning(mlirModule.getLoc())
        << "expected 'SampleProfile', 'InstrProf' or 'CSInstrProf' values, "
           "but found: "
        << diagMDUntracked(valMD, llvmModule);
    return std::nullopt;
  }

  return fmtKind;
}

static FailureOr<SmallVector<ModuleFlagProfileSummaryDetailedAttr>>
convertProfileSummaryDetailed(ModuleOp mlirModule,
                              const llvm::Module *llvmModule,
                              const llvm::MDOperand &summaryMD) {
  auto *tupleEntry = getTwoElementMDTuple(mlirModule, llvmModule, summaryMD);
  if (!tupleEntry)
    return failure();

  llvm::MDString *keyMD = dyn_cast<llvm::MDString>(tupleEntry->getOperand(0));
  if (!keyMD || keyMD->getString() != "DetailedSummary") {
    emitWarning(mlirModule.getLoc())
        << "expected 'DetailedSummary' key: "
        << diagMDUntracked(tupleEntry->getOperand(0), llvmModule);
    return failure();
  }

  llvm::MDTuple *entriesMD = dyn_cast<llvm::MDTuple>(tupleEntry->getOperand(1));
  if (!entriesMD) {
    emitWarning(mlirModule.getLoc())
        << "expected tuple value for 'DetailedSummary' key: "
        << diagMDUntracked(tupleEntry->getOperand(1), llvmModule);
    return failure();
  }

  SmallVector<ModuleFlagProfileSummaryDetailedAttr> detailedSummary;
  for (auto &&entry : entriesMD->operands()) {
    llvm::MDTuple *entryMD = dyn_cast<llvm::MDTuple>(entry);
    if (!entryMD || entryMD->getNumOperands() != 3) {
      emitWarning(mlirModule.getLoc())
          << "'DetailedSummary' entry expects 3 operands: "
          << diagMDUntracked(entry, llvmModule);
      return failure();
    }

    auto *op0 = dyn_cast<llvm::ConstantAsMetadata>(entryMD->getOperand(0));
    auto *op1 = dyn_cast<llvm::ConstantAsMetadata>(entryMD->getOperand(1));
    auto *op2 = dyn_cast<llvm::ConstantAsMetadata>(entryMD->getOperand(2));
    if (!op0 || !op1 || !op2) {
      emitWarning(mlirModule.getLoc())
          << "expected only integer entries in 'DetailedSummary': "
          << diagMDUntracked(entry, llvmModule);
      return failure();
    }

    auto detaildSummaryEntry = ModuleFlagProfileSummaryDetailedAttr::get(
        mlirModule->getContext(),
        cast<llvm::ConstantInt>(op0->getValue())->getZExtValue(),
        cast<llvm::ConstantInt>(op1->getValue())->getZExtValue(),
        cast<llvm::ConstantInt>(op2->getValue())->getZExtValue());
    detailedSummary.push_back(detaildSummaryEntry);
  }
  return detailedSummary;
}

static Attribute
convertProfileSummaryModuleFlagValue(ModuleOp mlirModule,
                                     const llvm::Module *llvmModule,
                                     llvm::MDTuple *mdTuple) {
  unsigned profileNumEntries = mdTuple->getNumOperands();
  if (profileNumEntries < 8) {
    emitWarning(mlirModule.getLoc())
        << "expected at 8 entries in 'ProfileSummary': "
        << diagMDUntracked(mdTuple, llvmModule);
    return nullptr;
  }

  unsigned summayIdx = 0;
  auto checkOptionalPosition = [&](const llvm::MDOperand &md,
                                   StringRef matchKey) -> LogicalResult {
    // Make sure we won't step over the bound of the array of summary entries.
    // Since (non-optional) DetailedSummary always comes last, the next entry in
    // the tuple operand array must exist.
    if (summayIdx + 1 >= profileNumEntries) {
      emitWarning(mlirModule.getLoc())
          << "the last summary entry is '" << matchKey
          << "', expected 'DetailedSummary': "
          << diagMDUntracked(md, llvmModule);
      return failure();
    }

    return success();
  };

  auto getOptIntValue =
      [&](const llvm::MDOperand &md,
          StringRef matchKey) -> FailureOr<std::optional<uint64_t>> {
    if (!getConstantMDFromKeyValueTuple(mlirModule, llvmModule, md, matchKey,
                                        /*optional=*/true))
      return FailureOr<std::optional<uint64_t>>(std::nullopt);
    if (checkOptionalPosition(md, matchKey).failed())
      return failure();
    FailureOr<uint64_t> val =
        convertInt64FromKeyValueTuple(mlirModule, llvmModule, md, matchKey);
    if (failed(val))
      return failure();
    return val;
  };

  auto getOptDoubleValue = [&](const llvm::MDOperand &md,
                               StringRef matchKey) -> FailureOr<FloatAttr> {
    auto *valMD = getConstantMDFromKeyValueTuple(mlirModule, llvmModule, md,
                                                 matchKey, /*optional=*/true);
    if (!valMD)
      return FloatAttr{};
    if (auto *cstFP = dyn_cast<llvm::ConstantFP>(valMD->getValue())) {
      if (checkOptionalPosition(md, matchKey).failed())
        return failure();
      return FloatAttr::get(Float64Type::get(mlirModule.getContext()),
                            cstFP->getValueAPF());
    }
    emitWarning(mlirModule.getLoc())
        << "expected double metadata value for key '" << matchKey
        << "': " << diagMDUntracked(md, llvmModule);
    return failure();
  };

  // Build ModuleFlagProfileSummaryAttr by sequentially fetching elements in
  // a fixed order: format, total count, etc.
  std::optional<ProfileSummaryFormatKind> format = convertProfileSummaryFormat(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++));
  if (!format.has_value())
    return nullptr;

  FailureOr<uint64_t> totalCount = convertInt64FromKeyValueTuple(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++), "TotalCount");
  if (failed(totalCount))
    return nullptr;

  FailureOr<uint64_t> maxCount = convertInt64FromKeyValueTuple(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++), "MaxCount");
  if (failed(maxCount))
    return nullptr;

  FailureOr<uint64_t> maxInternalCount = convertInt64FromKeyValueTuple(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++),
      "MaxInternalCount");
  if (failed(maxInternalCount))
    return nullptr;

  FailureOr<uint64_t> maxFunctionCount = convertInt64FromKeyValueTuple(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++),
      "MaxFunctionCount");
  if (failed(maxFunctionCount))
    return nullptr;

  FailureOr<uint64_t> numCounts = convertInt64FromKeyValueTuple(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++), "NumCounts");
  if (failed(numCounts))
    return nullptr;

  FailureOr<uint64_t> numFunctions = convertInt64FromKeyValueTuple(
      mlirModule, llvmModule, mdTuple->getOperand(summayIdx++), "NumFunctions");
  if (failed(numFunctions))
    return nullptr;

  // Handle optional keys.
  FailureOr<std::optional<uint64_t>> isPartialProfile =
      getOptIntValue(mdTuple->getOperand(summayIdx), "IsPartialProfile");
  if (failed(isPartialProfile))
    return nullptr;
  if (isPartialProfile->has_value())
    summayIdx++;

  FailureOr<FloatAttr> partialProfileRatio =
      getOptDoubleValue(mdTuple->getOperand(summayIdx), "PartialProfileRatio");
  if (failed(partialProfileRatio))
    return nullptr;
  if (*partialProfileRatio)
    summayIdx++;

  // Handle detailed summary.
  FailureOr<SmallVector<ModuleFlagProfileSummaryDetailedAttr>> detailed =
      convertProfileSummaryDetailed(mlirModule, llvmModule,
                                    mdTuple->getOperand(summayIdx));
  if (failed(detailed))
    return nullptr;

  // Build the final profile summary attribute.
  return ModuleFlagProfileSummaryAttr::get(
      mlirModule->getContext(), *format, *totalCount, *maxCount,
      *maxInternalCount, *maxFunctionCount, *numCounts, *numFunctions,
      *isPartialProfile, *partialProfileRatio, *detailed);
}

/// Invoke specific handlers for each known module flag value, returns nullptr
/// if the key is unknown or unimplemented.
static Attribute convertModuleFlagValueFromMDTuple(
    ModuleOp mlirModule, const llvm::Module *llvmModule, StringRef key,
    llvm::MDTuple *mdTuple, bool keepCSProfileSummary) {
  if (key == LLVMDialect::getModuleFlagKeyCGProfileName())
    return convertCGProfileModuleFlagValue(mlirModule, mdTuple);
  // The context-sensitive profile's summary (CS IRPGO) has the same form.
  if (key == LLVMDialect::getModuleFlagKeyProfileSummaryName() ||
      (keepCSProfileSummary && key == "CSProfileSummary"))
    return convertProfileSummaryModuleFlagValue(mlirModule, llvmModule,
                                                mdTuple);
  return nullptr;
}

LogicalResult ModuleImport::convertModuleFlagsMetadata() {
  SmallVector<llvm::Module::ModuleFlagEntry> llvmModuleFlags;
  llvmModule->getModuleFlagsMetadata(llvmModuleFlags);

  SmallVector<Attribute> moduleFlags;
  for (const auto [behavior, key, val] : llvmModuleFlags) {
    Attribute valAttr = nullptr;
    if (auto *constInt = llvm::mdconst::dyn_extract<llvm::ConstantInt>(val)) {
      valAttr = builder.getI32IntegerAttr(constInt->getZExtValue());
    } else if (auto *mdString = dyn_cast<llvm::MDString>(val)) {
      valAttr = builder.getStringAttr(mdString->getString());
    } else if (auto *mdTuple = dyn_cast<llvm::MDTuple>(val)) {
      valAttr = convertModuleFlagValueFromMDTuple(
          mlirModule, llvmModule.get(), key->getString(), mdTuple,
          importCSProfileSummary || passImport);
    }

    if (!valAttr) {
      emitWarning(mlirModule.getLoc())
          << "unsupported module flag value for key '" << key->getString()
          << "' : " << renderMetadata(val);
      continue;
    }

    moduleFlags.push_back(builder.getAttr<ModuleFlagAttr>(
        convertModFlagBehaviorFromLLVM(behavior),
        builder.getStringAttr(key->getString()), valAttr));
  }

  if (!moduleFlags.empty())
    LLVM::ModuleFlagsOp::create(builder, mlirModule.getLoc(),
                                builder.getArrayAttr(moduleFlags));

  return success();
}

LogicalResult ModuleImport::convertLinkerOptionsMetadata() {
  for (const llvm::NamedMDNode &named : llvmModule->named_metadata()) {
    if (named.getName() != "llvm.linker.options")
      continue;
    // llvm.linker.options operands are lists of strings.
    for (const llvm::MDNode *node : named.operands()) {
      SmallVector<StringRef> options;
      options.reserve(node->getNumOperands());
      for (const llvm::MDOperand &option : node->operands())
        options.push_back(cast<llvm::MDString>(option)->getString());
      LLVM::LinkerOptionsOp::create(builder, mlirModule.getLoc(),
                                    builder.getStrArrayAttr(options));
    }
  }
  return success();
}

LogicalResult ModuleImport::convertDependentLibrariesMetadata() {
  for (const llvm::NamedMDNode &named : llvmModule->named_metadata()) {
    if (named.getName() != "llvm.dependent-libraries")
      continue;
    SmallVector<StringRef> libraries;
    for (const llvm::MDNode *node : named.operands()) {
      if (node->getNumOperands() == 1)
        if (auto *mdString = dyn_cast<llvm::MDString>(node->getOperand(0)))
          libraries.push_back(mdString->getString());
    }
    if (!libraries.empty())
      mlirModule->setAttr(LLVM::LLVMDialect::getDependentLibrariesAttrName(),
                          builder.getStrArrayAttr(libraries));
  }
  return success();
}

LogicalResult ModuleImport::convertCfiExportsMetadata() {
  for (const llvm::NamedMDNode &named : llvmModule->named_metadata()) {
    if (named.getName() != "llvm.cfi_exports")
      continue;
    SmallVector<Attribute> exports;
    for (const llvm::MDNode *node : named.operands()) {
      if (node->getNumOperands() != 2)
        continue;
      auto *funcMD = dyn_cast<llvm::ValueAsMetadata>(node->getOperand(0));
      auto *thunkMD = dyn_cast<llvm::ValueAsMetadata>(node->getOperand(1));
      if (!funcMD || !thunkMD)
        continue;
      auto *funcGV = dyn_cast<llvm::GlobalValue>(funcMD->getValue());
      auto *thunkGV = dyn_cast<llvm::GlobalValue>(thunkMD->getValue());
      if (!funcGV || !thunkGV)
        continue;
      SmallVector<Attribute, 2> pair;
      pair.push_back(FlatSymbolRefAttr::get(context, funcGV->getName()));
      pair.push_back(FlatSymbolRefAttr::get(context, thunkGV->getName()));
      exports.push_back(builder.getArrayAttr(pair));
    }
    if (!exports.empty())
      mlirModule->setAttr(LLVM::LLVMDialect::getCfiExportsAttrName(),
                          builder.getArrayAttr(exports));
  }
  return success();
}

LogicalResult ModuleImport::convertIdentMetadata() {
  for (const llvm::NamedMDNode &named : llvmModule->named_metadata()) {
    if (named.getName() != LLVMDialect::getIdentAttrName())
      continue;

    // `!llvm.ident` is a *list*: one entry per translation unit, so anything
    // linked from more than one source carries more than one. Reading only the
    // single-entry case dropped every one of them on a merged library -- 15 of
    // 15 on one real library. Each entry is an
    // MDNode holding one string.
    SmallVector<Attribute> idents;
    for (const llvm::MDNode *operand : named.operands()) {
      if (!operand || operand->getNumOperands() != 1)
        continue;
      if (auto *ident = dyn_cast<llvm::MDString>(operand->getOperand(0)))
        idents.push_back(builder.getStringAttr(ident->getString()));
    }
    if (!idents.empty())
      mlirModule->setAttr(LLVMDialect::getIdentAttrName(),
                          builder.getArrayAttr(idents));
  }
  return success();
}

void ModuleImport::convertDebugTemplateValueGlobals() {
  SmallVector<Attribute> globals;
  for (StringAttr name : debugImporter->getTemplateValueGlobals())
    globals.push_back(FlatSymbolRefAttr::get(name));
  mlirModule->setAttr(LLVMDialect::getDbgTemplateValueGlobalsAttrName(),
                      ArrayAttr::get(context, globals));
}

void ModuleImport::convertDebugCompositeTypes() {
  SmallVector<Attribute> types = debugImporter->translateCompositeTypes();
  if (!types.empty())
    mlirModule->setAttr(LLVMDialect::getDebugCompositeTypesAttrName(),
                        ArrayAttr::get(context, types));
}

void ModuleImport::convertDebugCompileUnitsMetadata() {
  const llvm::NamedMDNode *named =
      llvmModule->getNamedMetadata(LLVMDialect::getDebugCompileUnitsAttrName());
  if (!named)
    return;

  // A unit with lists is recorded with them, whether or not anything else
  // reaches it. A unit without lists is recorded only if the orphan walk below
  // does not reach it; the walk is only worth doing if there are any such
  // candidates. `units` keeps `!llvm.dbg.cu`'s order and folds a unit listed
  // twice, which is sound because each unit gets an id minted per LLVM node.
  SetVector<Attribute> units;
  DenseSet<Attribute> orphans;
  for (auto [index, operand] : llvm::enumerate(named->operands())) {
    auto *compileUnit = dyn_cast_if_present<llvm::DICompileUnit>(
        const_cast<llvm::MDNode *>(operand));
    if (!compileUnit) {
      // `renderMetadata` dereferences what it is given, and the operand is
      // whatever the module holds.
      emitWarning(mlirModule.getLoc())
          << "dropped operand " << index << " of " << named->getName()
          << ", which is not a compile unit: "
          << (operand ? renderMetadata(operand) : "null");
      continue;
    }
    DICompileUnitAttr attr = debugImporter->translate(compileUnit);
    if (!attr) {
      emitWarning(mlirModule.getLoc())
          << "dropped operand " << index << " of " << named->getName()
          << ", a compile unit that could not be translated: "
          << renderMetadata(operand);
      continue;
    }
    SmallVector<DIGlobalVariableExpressionAttr> globals;
    for (llvm::DIGlobalVariableExpression *expr :
         compileUnit->getGlobalVariables())
      if (DIGlobalVariableExpressionAttr global =
              debugImporter->translateGlobalVariableExpression(expr))
        globals.push_back(global);
    debugImporter->setImportScope(compileUnit->getFile());
    SmallVector<DINodeAttr> importedEntities =
        debugImporter->translateNodes(compileUnit->getImportedEntities().get());
    debugImporter->setImportScope(nullptr);
    SmallVector<DINodeAttr> enums =
        debugImporter->translateNodes(compileUnit->getEnumTypes().get());
    SmallVector<DINodeAttr> retainedTypes =
        debugImporter->translateNodes(compileUnit->getRetainedTypes().get());
    if (!globals.empty() || !importedEntities.empty() || !enums.empty() ||
        !retainedTypes.empty()) {
      units.insert(DICompileUnitListsAttr::get(context, attr, importedEntities,
                                               enums, retainedTypes, globals));
      continue;
    }
    units.insert(attr);
    orphans.insert(attr);
  }
  auto record = [&] {
    SmallVector<Attribute> recorded;
    for (Attribute unit : units)
      if (isa<DICompileUnitListsAttr>(unit) || orphans.contains(unit))
        recorded.push_back(unit);
    if (!recorded.empty())
      mlirModule->setAttr(LLVMDialect::getDebugCompileUnitsAttrName(),
                          builder.getArrayAttr(recorded));
  };
  if (orphans.empty())
    return record();

  // Discard each unit as the walk reaches it; whatever is left is unreachable.
  // Three invariants: pre-order with a `visited` set, so a shared attribute is
  // descended once and `AttrTypeWalker`'s lack of memoisation does not make
  // this superlinear; every carrier is covered, because a unit reached by any
  // path is not an orphan; and the walk stops once the set empties.
  DenseSet<Attribute> visited;
  AttrTypeWalker collector;
  collector.addWalk([&](Attribute attr) {
    if (!visited.insert(attr).second)
      return WalkResult::skip();
    if (auto compileUnit = dyn_cast<DICompileUnitAttr>(attr))
      orphans.erase(compileUnit);
    return WalkResult::advance();
  });
  auto walkOnce = [&](Attribute attr) {
    if (attr)
      collector.walk<WalkOrder::PreOrder>(attr);
  };
  mlirModule->walk([&](Operation *op) {
    walkOnce(op->getLoc());
    for (NamedAttribute attr : op->getAttrs())
      walkOnce(attr.getValue());
    // Properties hold inherent attributes `getAttrs()` does not -- a global's
    // `dbg_exprs`, for one. Behind the size check because
    // `getPropertiesAsAttribute` builds and uniques a dictionary.
    if (op->getPropertiesStorageSize())
      walkOnce(op->getPropertiesAsAttribute());
    // Block arguments carry their own locations, which nothing above reaches.
    for (Region &region : op->getRegions())
      for (Block &block : region)
        for (BlockArgument arg : block.getArguments())
          walkOnce(arg.getLoc());
    return orphans.empty() ? WalkResult::interrupt() : WalkResult::advance();
  });

  record();
}

/// Records `!ro_after_init`, the marker a read-only-after-init pass writes so
/// it does not run twice on the same module. Losing it across the round trip
/// means a module that has already been processed looks unprocessed, so the
/// pass runs again -- it is a correctness marker, not a hint. The node carries
/// nothing; its presence is the content.
LogicalResult ModuleImport::convertRoAfterInitMetadata() {
  if (llvmModule->getNamedMetadata(
          StringRef(LLVMDialect::getRoAfterInitAttrName()).drop_front(5)))
    mlirModule->setAttr(LLVMDialect::getRoAfterInitAttrName(),
                        builder.getUnitAttr());
  return success();
}

LogicalResult ModuleImport::convertPseudoProbeDescMetadata() {
  const llvm::NamedMDNode *nmd =
      llvmModule->getNamedMetadata(LLVMDialect::getPseudoProbeDescAttrName());
  if (!nmd)
    return success();
  SmallVector<Attribute> descs;
  descs.reserve(nmd->getNumOperands());
  for (const llvm::MDNode *node : nmd->operands()) {
    if (!node || node->getNumOperands() != 3)
      continue;
    auto *guidCI =
        llvm::mdconst::dyn_extract<llvm::ConstantInt>(node->getOperand(0));
    auto *hashCI =
        llvm::mdconst::dyn_extract<llvm::ConstantInt>(node->getOperand(1));
    auto *nameMD = dyn_cast<llvm::MDString>(node->getOperand(2));
    if (!guidCI || !hashCI || !nameMD)
      continue;
    SmallVector<Attribute, 3> entry = {
        builder.getI64IntegerAttr(static_cast<int64_t>(guidCI->getZExtValue())),
        builder.getI64IntegerAttr(static_cast<int64_t>(hashCI->getZExtValue())),
        builder.getStringAttr(nameMD->getString()),
    };
    descs.push_back(builder.getArrayAttr(entry));
  }
  mlirModule->setAttr(LLVMDialect::getPseudoProbeDescAttrName(),
                      builder.getArrayAttr(descs));
  return success();
}

LogicalResult ModuleImport::convertCommandlineMetadata() {
  for (const llvm::NamedMDNode &nmd : llvmModule->named_metadata()) {
    // llvm.commandline should have a single operand. That operand is itself an
    // MDNode with a single string operand.
    if (nmd.getName() != LLVMDialect::getCommandlineAttrName())
      continue;

    if (nmd.getNumOperands() == 1)
      if (auto *md = dyn_cast<llvm::MDNode>(nmd.getOperand(0)))
        if (md->getNumOperands() == 1)
          if (auto *mdStr = dyn_cast<llvm::MDString>(md->getOperand(0)))
            mlirModule->setAttr(LLVMDialect::getCommandlineAttrName(),
                                builder.getStringAttr(mdStr->getString()));
  }
  return success();
}

LogicalResult ModuleImport::convertMetadata() {
  OpBuilder::InsertionGuard guard(builder);
  builder.setInsertionPointToEnd(mlirModule.getBody());
  for (const llvm::Function &func : llvmModule->functions()) {
    for (const llvm::Instruction &inst : llvm::instructions(func)) {
      // Convert access group metadata nodes.
      if (llvm::MDNode *node =
              inst.getMetadata(llvm::LLVMContext::MD_access_group))
        if (failed(processAccessGroupMetadata(node)))
          return failure();

      // Convert alias analysis metadata nodes.
      llvm::AAMDNodes aliasAnalysisNodes = inst.getAAMetadata();
      if (!aliasAnalysisNodes)
        continue;
      if (aliasAnalysisNodes.TBAA)
        if (failed(processTBAAMetadata(aliasAnalysisNodes.TBAA)))
          return failure();
      // A `!tbaa.struct` node reaches its own tags, and those tags may appear
      // nowhere else in the module. Without walking them here the lookup in
      // setTBAAStructAttr finds nothing and the node is declined.
      if (aliasAnalysisNodes.TBAAStruct) {
        const llvm::MDNode *structNode = aliasAnalysisNodes.TBAAStruct;
        for (unsigned i = 2, e = structNode->getNumOperands(); i < e; i += 3)
          if (auto *tag =
                  dyn_cast_if_present<llvm::MDNode>(structNode->getOperand(i)))
            if (failed(processTBAAMetadata(tag)))
              return failure();
      }
      if (aliasAnalysisNodes.Scope)
        if (failed(processAliasScopeMetadata(aliasAnalysisNodes.Scope)))
          return failure();
      if (aliasAnalysisNodes.NoAlias)
        if (failed(processAliasScopeMetadata(aliasAnalysisNodes.NoAlias)))
          return failure();
    }
  }
  if (failed(convertLinkerOptionsMetadata()))
    return failure();
  if (failed(convertDependentLibrariesMetadata()))
    return failure();
  if (failed(convertModuleFlagsMetadata()))
    return failure();
  if (failed(convertIdentMetadata()))
    return failure();
  if (failed(convertCommandlineMetadata()))
    return failure();
  if (failed(convertRoAfterInitMetadata()))
    return failure();
  if (failed(convertPseudoProbeDescMetadata()))
    return failure();
  if (failed(convertCfiExportsMetadata()))
    return failure();
  return success();
}

void ModuleImport::processComdat(const llvm::Comdat *comdat) {
  if (comdatMapping.contains(comdat))
    return;

  ComdatOp comdatOp = getGlobalComdatOp();
  OpBuilder::InsertionGuard guard(builder);
  builder.setInsertionPointToEnd(&comdatOp.getBody().back());
  auto selectorOp = ComdatSelectorOp::create(
      builder, mlirModule.getLoc(), comdat->getName(),
      convertComdatFromLLVM(comdat->getSelectionKind()));
  auto symbolRef =
      SymbolRefAttr::get(builder.getContext(), getGlobalComdatOpName(),
                         FlatSymbolRefAttr::get(selectorOp.getSymNameAttr()));
  comdatMapping.try_emplace(comdat, symbolRef);
}

LogicalResult ModuleImport::convertComdats() {
  for (llvm::GlobalVariable &globalVar : llvmModule->globals())
    if (globalVar.hasComdat())
      processComdat(globalVar.getComdat());
  for (llvm::Function &func : llvmModule->functions())
    if (func.hasComdat())
      processComdat(func.getComdat());
  return success();
}

LogicalResult ModuleImport::convertGlobals() {
  for (llvm::GlobalVariable &globalVar : llvmModule->globals()) {
    if (globalVar.getName() == getGlobalCtorsVarName() ||
        globalVar.getName() == getGlobalDtorsVarName()) {
      if (succeeded(convertGlobalCtorsAndDtors(&globalVar)))
        continue;
      // Fall through to import as a regular GlobalOp when the specialized
      // import fails (e.g. when a ctor/dtor entry is a constant expression
      // such as a GEP into a CFI jump table rather than a plain function).
    }
    if (failed(convertGlobal(&globalVar))) {
      return emitError(UnknownLoc::get(context))
             << "unhandled global variable: " << renderValue(globalVar);
    }
  }
  return success();
}

LogicalResult ModuleImport::convertAliases() {
  for (llvm::GlobalAlias &alias : llvmModule->aliases()) {
    if (failed(convertAlias(&alias))) {
      return emitError(UnknownLoc::get(context))
             << "unhandled global alias: " << renderValue(alias);
    }
  }
  return success();
}

LogicalResult ModuleImport::convertIFuncs() {
  for (llvm::GlobalIFunc &ifunc : llvmModule->ifuncs()) {
    if (failed(convertIFunc(&ifunc))) {
      return emitError(UnknownLoc::get(context))
             << "unhandled global ifunc: " << renderValue(ifunc);
    }
  }
  return success();
}

LogicalResult ModuleImport::convertDataLayout() {
  Location loc = mlirModule.getLoc();
  DataLayoutImporter dataLayoutImporter(
      context, llvmModule->getDataLayout().getStringRepresentation());
  if (!dataLayoutImporter.getDataLayoutSpec())
    return emitError(loc, "cannot translate data layout: ")
           << dataLayoutImporter.getLastToken();

  for (StringRef token : dataLayoutImporter.getUnhandledTokens())
    emitWarning(loc, "unhandled data layout token: ") << token;

  mlirModule->setAttr(DLTIDialect::kDataLayoutAttrName,
                      dataLayoutImporter.getDataLayoutSpec());
  return success();
}

FailureOr<std::pair<Attribute, bool>>
ModuleImport::translateTypeId(llvm::Metadata *typeId) {
  if (auto *string = dyn_cast_or_null<llvm::MDString>(typeId))
    return std::make_pair(Attribute(builder.getStringAttr(string->getString())),
                          false);
  // An integer, e.g. coarse-grained CFI's !{i64 0, i64 0xcf115c001} from
  // Clang's _ZTSF collapse and LowerTypeTests' enrollment of address-taken
  // declarations. The integer keeps its type: `i8 -1` and `i64 -1` are
  // different type identifiers.
  if (auto *integer =
          llvm::mdconst::dyn_extract_or_null<llvm::ConstantInt>(typeId))
    return std::make_pair(Attribute(builder.getIntegerAttr(
                              builder.getIntegerType(integer->getBitWidth()),
                              integer->getValue())),
                          true);
  // A distinct node, e.g. for a type with internal linkage: every use of the
  // node gets one `DistinctAttr`, which another module's node never shares,
  // also once the modules are linked.
  if (auto *node = dyn_cast_or_null<llvm::MDNode>(typeId)) {
    DistinctAttr &id = typeIdNodes[node];
    if (!id)
      id = DistinctAttr::create(builder.getUnitAttr());
    return std::make_pair(Attribute(id), false);
  }
  return failure();
}

/// Parse a single !type metadata MDNode into a DictionaryAttr entry.
/// !type has the format !{i64 offset, <typeId>} where <typeId> is one of
/// !"type_id" (mangled string), i64 N (constant integer, e.g. coarse-grained
/// CFI), or distinct !{} (canonical jump tables). Returns nullptr on failure.
static Attribute parseTypeMetadataEntry(OpBuilder &builder, llvm::MDNode *node,
                                        ModuleImport &moduleImport) {
  if (node->getNumOperands() != 2)
    return {};

  auto *offsetMD =
      llvm::mdconst::dyn_extract<llvm::ConstantInt>(node->getOperand(0));
  if (!offsetMD)
    return {};
  // The offset keeps its integer type: Clang writes i64, GlobalSplit i32.
  SmallVector<NamedAttribute> entryAttrs;
  entryAttrs.push_back(builder.getNamedAttr(
      "offset",
      builder.getIntegerAttr(builder.getIntegerType(offsetMD->getBitWidth()),
                             offsetMD->getValue())));

  FailureOr<std::pair<Attribute, bool>> typeId =
      moduleImport.translateTypeId(node->getOperand(1));
  if (failed(typeId))
    return {};
  entryAttrs.push_back(builder.getNamedAttr("typeId", typeId->first));
  if (typeId->second)
    entryAttrs.push_back(
        builder.getNamedAttr("kind", builder.getStringAttr("constant")));
  return builder.getDictionaryAttr(entryAttrs);
}

/// Batch-set !type metadata entries on an operation, avoiding O(N^2)
/// copy-on-append accumulation.
static void batchSetTypeMetadata(OpBuilder &builder,
                                 ArrayRef<llvm::MDNode *> typeNodes,
                                 Operation *op, ModuleImport &moduleImport) {
  if (typeNodes.empty())
    return;
  SmallVector<Attribute> entries;
  for (auto *node : typeNodes) {
    if (Attribute entry = parseTypeMetadataEntry(builder, node, moduleImport))
      entries.push_back(entry);
  }
  if (!entries.empty())
    op->setAttr("llvm.type_metadata", builder.getArrayAttr(entries));
}

void ModuleImport::convertTargetTriple() {
  mlirModule->setAttr(
      LLVM::LLVMDialect::getTargetTripleAttrName(),
      builder.getStringAttr(llvmModule->getTargetTriple().str()));
}

void ModuleImport::convertModuleLevelAsm() {
  llvm::StringRef asmStr = llvmModule->getModuleInlineAsm();
  llvm::SmallVector<mlir::Attribute> asmArrayAttr;

  for (llvm::StringRef line : llvm::split(asmStr, '\n'))
    if (!line.empty())
      asmArrayAttr.push_back(builder.getStringAttr(line));

  mlirModule->setAttr(LLVM::LLVMDialect::getModuleLevelAsmAttrName(),
                      builder.getArrayAttr(asmArrayAttr));
}

LogicalResult ModuleImport::convertFunctions() {
  for (llvm::Function &func : llvmModule->functions())
    if (failed(processFunction(&func)))
      return failure();
  return success();
}

/// Returns the name LLVM registered for metadata kind `kind`, falling back to
/// the numeric id for a kind that has no registered name.
static std::string getMetadataKindName(llvm::LLVMContext &context,
                                       unsigned kind) {
  SmallVector<StringRef> kindNames;
  context.getMDKindNames(kindNames);
  if (kind < kindNames.size() && !kindNames[kind].empty())
    return kindNames[kind].str();
  return std::to_string(kind);
}

/// Returns true if `kind` is imported by an operation builder rather than
/// through the dialect import interface, and so is preserved even though
/// `isConvertibleMetadata` reports it as unsupported. These are the load/store
/// flags built directly from the LLVM instruction (see the `llvm.load` and
/// `llvm.store` builders in LLVMOps.td).
static bool isMetadataImportedByOpBuilder(unsigned kind) {
  return kind == llvm::LLVMContext::MD_nontemporal ||
         kind == llvm::LLVMContext::MD_invariant_load ||
         kind == llvm::LLVMContext::MD_invariant_group;
}

void ModuleImport::setNonDebugMetadataAttrs(llvm::Instruction *inst,
                                            Operation *op) {
  SmallVector<std::pair<unsigned, llvm::MDNode *>> allMetadata;
  inst->getAllMetadataOtherThanDebugLoc(allMetadata);
  for (auto &[kind, node] : allMetadata) {
    if (!iface.isConvertibleMetadata(kind)) {
      // A kind the dialect cannot model is skipped, which is a silent loss
      // unless it is said out loud.
      if (emitExpensiveWarnings && !isMetadataImportedByOpBuilder(kind)) {
        Location loc = debugImporter->translateLoc(inst->getDebugLoc());
        emitWarning(loc) << "dropped metadata: !"
                         << getMetadataKindName(inst->getContext(), kind)
                         << " on " << renderValue(*inst);
      }
      continue;
    }
    if (failed(iface.setMetadataAttrs(builder, kind, node, op, *this))) {
      if (emitExpensiveWarnings) {
        Location loc = debugImporter->translateLoc(inst->getDebugLoc());
        emitWarning(loc) << "unhandled metadata: " << renderMetadata(node)
                         << " on " << renderValue(*inst);
      }
    }
  }
}

void ModuleImport::setIntegerOverflowFlags(llvm::Instruction *inst,
                                           Operation *op) const {
  auto iface = cast<IntegerOverflowFlagsInterface>(op);

  IntegerOverflowFlags value = {};
  value = bitEnumSet(value, IntegerOverflowFlags::nsw, inst->hasNoSignedWrap());
  value =
      bitEnumSet(value, IntegerOverflowFlags::nuw, inst->hasNoUnsignedWrap());

  iface.setOverflowFlags(value);
}

void ModuleImport::setExactFlag(llvm::Instruction *inst, Operation *op) const {
  auto iface = cast<ExactFlagInterface>(op);

  iface.setIsExact(inst->isExact());
}

void ModuleImport::setDisjointFlag(llvm::Instruction *inst,
                                   Operation *op) const {
  auto iface = cast<DisjointFlagInterface>(op);
  auto *instDisjoint = cast<llvm::PossiblyDisjointInst>(inst);

  iface.setIsDisjoint(instDisjoint->isDisjoint());
}

void ModuleImport::setNonNegFlag(llvm::Instruction *inst, Operation *op) const {
  auto iface = cast<NonNegFlagInterface>(op);

  iface.setNonNeg(inst->hasNonNeg());
}

void ModuleImport::setFastmathFlagsAttr(llvm::Instruction *inst,
                                        Operation *op) const {
  auto iface = cast<FastmathFlagsInterface>(op);

  // Even if the imported operation implements the fastmath interface, the
  // original instruction may not have fastmath flags set. Exit if an
  // instruction, such as a non floating-point function call, does not have
  // fastmath flags.
  if (!isa<llvm::FPMathOperator>(inst))
    return;
  llvm::FastMathFlags flags = inst->getFastMathFlags();

  // Set the fastmath bits flag-by-flag.
  FastmathFlags value = {};
  value = bitEnumSet(value, FastmathFlags::nnan, flags.noNaNs());
  value = bitEnumSet(value, FastmathFlags::ninf, flags.noInfs());
  value = bitEnumSet(value, FastmathFlags::nsz, flags.noSignedZeros());
  value = bitEnumSet(value, FastmathFlags::arcp, flags.allowReciprocal());
  value = bitEnumSet(value, FastmathFlags::contract, flags.allowContract());
  value = bitEnumSet(value, FastmathFlags::afn, flags.approxFunc());
  value = bitEnumSet(value, FastmathFlags::reassoc, flags.allowReassoc());
  FastmathFlagsAttr attr = FastmathFlagsAttr::get(builder.getContext(), value);
  iface->setAttr(iface.getFastmathAttrName(), attr);
}

/// Returns `type` if it is a builtin integer or floating-point vector type that
/// can be used to create an attribute or nullptr otherwise. If provided,
/// `arrayShape` is added to the shape of the vector to create an attribute that
/// matches an array of vectors.
static Type getVectorTypeForAttr(Type type, ArrayRef<int64_t> arrayShape = {}) {
  if (!LLVM::isCompatibleVectorType(type))
    return {};

  llvm::ElementCount numElements = LLVM::getVectorNumElements(type);
  if (numElements.isScalable()) {
    emitError(UnknownLoc::get(type.getContext()))
        << "scalable vectors not supported";
    return {};
  }

  // An LLVM dialect vector can only contain scalars.
  Type elementType = cast<VectorType>(type).getElementType();
  if (!elementType.isIntOrFloat())
    return {};

  SmallVector<int64_t> shape(arrayShape);
  shape.push_back(numElements.getKnownMinValue());
  return VectorType::get(shape, elementType);
}

Type ModuleImport::getBuiltinTypeForAttr(Type type) {
  if (!type)
    return {};

  // Return builtin integer and floating-point types as is.
  if (type.isIntOrFloat())
    return type;

  // Return builtin vectors of integer and floating-point types as is.
  if (Type vectorType = getVectorTypeForAttr(type))
    return vectorType;

  // Multi-dimensional array types are converted to tensors or vectors,
  // depending on the innermost type being a scalar or a vector.
  SmallVector<int64_t> arrayShape;
  while (auto arrayType = dyn_cast<LLVMArrayType>(type)) {
    arrayShape.push_back(arrayType.getNumElements());
    type = arrayType.getElementType();
  }
  if (type.isIntOrFloat())
    return RankedTensorType::get(arrayShape, type);
  return getVectorTypeForAttr(type, arrayShape);
}

/// Returns an integer or float attribute for the provided scalar constant
/// `constScalar` or nullptr if the conversion fails.
static TypedAttr getScalarConstantAsAttr(OpBuilder &builder,
                                         llvm::Constant *constScalar) {
  MLIRContext *context = builder.getContext();

  // Convert scalar integers.
  if (auto *constInt = dyn_cast<llvm::ConstantInt>(constScalar)) {
    return builder.getIntegerAttr(
        IntegerType::get(context, constInt->getBitWidth()),
        constInt->getValue());
  }

  // Convert scalar floats.
  if (auto *constFloat = dyn_cast<llvm::ConstantFP>(constScalar)) {
    llvm::Type *type = constFloat->getType();
    FloatType floatType =
        type->isBFloatTy()
            ? BFloat16Type::get(context)
            : LLVM::detail::getFloatType(context, type->getScalarSizeInBits());
    if (!floatType) {
      emitError(UnknownLoc::get(builder.getContext()))
          << "unexpected floating-point type";
      return {};
    }
    return builder.getFloatAttr(floatType, constFloat->getValueAPF());
  }
  return {};
}

/// Returns an integer or float attribute array for the provided constant
/// sequence `constSequence` or nullptr if the conversion fails.
static SmallVector<Attribute>
getSequenceConstantAsAttrs(OpBuilder &builder,
                           llvm::ConstantDataSequential *constSequence) {
  SmallVector<Attribute> elementAttrs;
  elementAttrs.reserve(constSequence->getNumElements());
  for (auto idx : llvm::seq<int64_t>(0, constSequence->getNumElements())) {
    llvm::Constant *constElement = constSequence->getElementAsConstant(idx);
    elementAttrs.push_back(getScalarConstantAsAttr(builder, constElement));
  }
  return elementAttrs;
}

Attribute ModuleImport::getConstantAsAttr(llvm::Constant *constant) {
  // Convert scalar constants.
  if (Attribute scalarAttr = getScalarConstantAsAttr(builder, constant))
    return scalarAttr;

  // Returns the static shape of the provided type if possible.
  auto getConstantShape = [&](llvm::Type *type) {
    return llvm::dyn_cast_if_present<ShapedType>(
        getBuiltinTypeForAttr(convertType(type)));
  };

  // Convert one-dimensional constant arrays or vectors that store 1/2/4/8-byte
  // integer or half/bfloat/float/double values.
  if (auto *constArray = dyn_cast<llvm::ConstantDataSequential>(constant)) {
    if (constArray->isString())
      return builder.getStringAttr(constArray->getAsString());
    auto shape = getConstantShape(constArray->getType());
    if (!shape)
      return {};
    // Convert splat constants to splat elements attributes.
    auto *constVector = dyn_cast<llvm::ConstantDataVector>(constant);
    if (constVector && constVector->isSplat()) {
      // A vector is guaranteed to have at least size one.
      Attribute splatAttr = getScalarConstantAsAttr(
          builder, constVector->getElementAsConstant(0));
      return SplatElementsAttr::get(shape, splatAttr);
    }
    // Convert non-splat constants to dense elements attributes.
    SmallVector<Attribute> elementAttrs =
        getSequenceConstantAsAttrs(builder, constArray);
    return DenseElementsAttr::get(shape, elementAttrs);
  }

  // Convert multi-dimensional constant aggregates that store all kinds of
  // integer and floating-point types.
  if (auto *constAggregate = dyn_cast<llvm::ConstantAggregate>(constant)) {
    auto shape = getConstantShape(constAggregate->getType());
    if (!shape)
      return {};
    // Collect the aggregate elements in depths first order.
    SmallVector<Attribute> elementAttrs;
    SmallVector<llvm::Constant *> workList = {constAggregate};
    while (!workList.empty()) {
      llvm::Constant *current = workList.pop_back_val();
      // Append any nested aggregates in reverse order to ensure the head
      // element of the nested aggregates is at the back of the work list.
      if (auto *constAggregate = dyn_cast<llvm::ConstantAggregate>(current)) {
        for (auto idx :
             reverse(llvm::seq<int64_t>(0, constAggregate->getNumOperands())))
          workList.push_back(constAggregate->getAggregateElement(idx));
        continue;
      }
      // Append the elements of nested constant arrays or vectors that store
      // 1/2/4/8-byte integer or half/bfloat/float/double values.
      if (auto *constArray = dyn_cast<llvm::ConstantDataSequential>(current)) {
        SmallVector<Attribute> attrs =
            getSequenceConstantAsAttrs(builder, constArray);
        elementAttrs.append(attrs.begin(), attrs.end());
        continue;
      }
      // Append nested scalar constants that store all kinds of integer and
      // floating-point types.
      if (Attribute scalarAttr = getScalarConstantAsAttr(builder, current)) {
        elementAttrs.push_back(scalarAttr);
        continue;
      }
      // Bail if the aggregate contains a unsupported constant type such as a
      // constant expression.
      return {};
    }
    return DenseElementsAttr::get(shape, elementAttrs);
  }

  // Convert zero aggregates.
  if (auto *constZero = dyn_cast<llvm::ConstantAggregateZero>(constant)) {
    // A scalable vector has no static shape (convertConstant makes a ZeroOp).
    if (isa<llvm::ScalableVectorType>(constZero->getType()))
      return {};
    auto shape = llvm::dyn_cast_if_present<ShapedType>(
        getBuiltinTypeForAttr(convertType(constZero->getType())));
    if (!shape)
      return {};
    // Convert zero aggregates with a static shape to splat elements attributes.
    Attribute splatAttr = builder.getZeroAttr(shape.getElementType());
    assert(splatAttr && "expected non-null zero attribute for scalar types");
    return SplatElementsAttr::get(shape, splatAttr);
  }
  return {};
}

FlatSymbolRefAttr
ModuleImport::getOrCreateNamelessSymbolName(llvm::GlobalVariable *globalVar) {
  assert(globalVar->getName().empty() &&
         "expected to work with a nameless global");
  auto [it, success] = namelessGlobals.try_emplace(globalVar);
  if (!success)
    return it->second;

  // Make sure the symbol name does not clash with an existing symbol.
  SmallString<128> globalName = SymbolTable::generateSymbolName<128>(
      getNamelessGlobalPrefix(),
      [this](StringRef newName) { return llvmModule->getNamedValue(newName); },
      namelessGlobalId);
  auto symbolRef = FlatSymbolRefAttr::get(context, globalName);
  it->getSecond() = symbolRef;
  return symbolRef;
}

OpBuilder::InsertionGuard ModuleImport::setGlobalInsertionPoint() {
  OpBuilder::InsertionGuard guard(builder);
  if (globalInsertionOp)
    builder.setInsertionPointAfter(globalInsertionOp);
  else
    builder.setInsertionPointToStart(mlirModule.getBody());
  return guard;
}

LogicalResult ModuleImport::convertAlias(llvm::GlobalAlias *alias) {
  // Insert the alias after the last one or at the start of the module.
  OpBuilder::InsertionGuard guard = setGlobalInsertionPoint();

  Type type = convertType(alias->getValueType());
  AliasOp aliasOp = AliasOp::create(builder, mlirModule.getLoc(), type,
                                    convertLinkageFromLLVM(alias->getLinkage()),
                                    alias->getName(),
                                    /*dsoLocal=*/alias->isDSOLocal(),
                                    /*thread_local=*/alias->isThreadLocal(),
                                    /*attrs=*/ArrayRef<NamedAttribute>());
  globalInsertionOp = aliasOp;

  clearRegionState();
  Block *block = builder.createBlock(&aliasOp.getInitializerRegion());
  setConstantInsertionPointToStart(block);
  FailureOr<Value> initializer = convertConstantExpr(alias->getAliasee());
  if (failed(initializer))
    return failure();
  ReturnOp::create(builder, aliasOp.getLoc(), *initializer);

  if (alias->hasAtLeastLocalUnnamedAddr())
    aliasOp.setUnnamedAddr(convertUnnamedAddrFromLLVM(alias->getUnnamedAddr()));
  aliasOp.setVisibility_(convertVisibilityFromLLVM(alias->getVisibility()));

  return success();
}

LogicalResult ModuleImport::convertIFunc(llvm::GlobalIFunc *ifunc) {
  OpBuilder::InsertionGuard guard = setGlobalInsertionPoint();

  Type type = convertType(ifunc->getValueType());
  llvm::Constant *resolver = ifunc->getResolver();
  Type resolverType = convertType(resolver->getType());
  IFuncOp::create(builder, mlirModule.getLoc(), ifunc->getName(), type,
                  resolver->getName(), resolverType,
                  convertLinkageFromLLVM(ifunc->getLinkage()),
                  ifunc->isDSOLocal(), ifunc->getAddressSpace(),
                  convertUnnamedAddrFromLLVM(ifunc->getUnnamedAddr()),
                  convertVisibilityFromLLVM(ifunc->getVisibility()));
  return success();
}

/// Converts LLVM string, integer, and enum attributes into MLIR attributes,
/// skipping those in `attributesToSkip` and emitting a warning at `loc` for
/// any other unsupported attributes.
static ArrayAttr
convertLLVMAttributesToMLIR(Location loc, MLIRContext *context,
                            llvm::AttributeSet attributes,
                            ArrayRef<StringLiteral> attributesToSkip = {}) {
  SmallVector<Attribute> mlirAttributes;
  for (llvm::Attribute attr : attributes) {
    StringRef attrName;
    if (attr.isStringAttribute())
      attrName = attr.getKindAsString();
    else
      attrName = llvm::Attribute::getNameFromAttrKind(attr.getKindAsEnum());
    if (llvm::is_contained(attributesToSkip, attrName))
      continue;

    auto keyAttr = StringAttr::get(context, attrName);
    if (attr.isStringAttribute()) {
      StringRef val = attr.getValueAsString();
      if (val.empty()) {
        // For string attributes without values, add only the attribute name.
        mlirAttributes.push_back(keyAttr);
        continue;
      }
      // For string attributes with a value, create a [name, value] pair.
      mlirAttributes.push_back(
          ArrayAttr::get(context, {keyAttr, StringAttr::get(context, val)}));
      continue;
    }
    if (attr.isIntAttribute()) {
      // For integer attributes, convert the value to a string and create a
      // [name, value] pair.
      auto val = std::to_string(attr.getValueAsInt());
      mlirAttributes.push_back(
          ArrayAttr::get(context, {keyAttr, StringAttr::get(context, val)}));
      continue;
    }
    if (attr.isEnumAttribute()) {
      // For enum attributes, add only the attribute name.
      mlirAttributes.push_back(keyAttr);
      continue;
    }

    emitWarning(loc)
        << "'" << attrName
        << "' attribute is invalid on current operation, skipping it";
  }
  return ArrayAttr::get(context, mlirAttributes);
}

/// Converts LLVM attributes from `globalVar` into MLIR attributes and adds them
/// to `globalOp` as target-specific attributes.
static void processTargetSpecificAttrs(llvm::GlobalVariable *globalVar,
                                       GlobalOp globalOp) {
  ArrayAttr targetSpecificAttrs = convertLLVMAttributesToMLIR(
      globalOp.getLoc(), globalOp.getContext(), globalVar->getAttributes());
  if (!targetSpecificAttrs.empty())
    globalOp.setTargetSpecificAttrsAttr(targetSpecificAttrs);
}

LogicalResult ModuleImport::convertGlobal(llvm::GlobalVariable *globalVar) {
  // Insert the global after the last one or at the start of the module.
  OpBuilder::InsertionGuard guard = setGlobalInsertionPoint();

  Attribute valueAttr;
  if (globalVar->hasInitializer())
    valueAttr = getConstantAsAttr(globalVar->getInitializer());
  Type type = convertType(globalVar->getValueType());

  uint64_t alignment = 0;
  llvm::MaybeAlign maybeAlign = globalVar->getAlign();
  if (maybeAlign.has_value()) {
    llvm::Align align = *maybeAlign;
    alignment = align.value();
  }

  // Get the global expression associated with this global variable and convert
  // it.
  SmallVector<Attribute> globalExpressionAttrs;
  SmallVector<llvm::DIGlobalVariableExpression *> globalExpressions;
  globalVar->getDebugInfo(globalExpressions);

  for (llvm::DIGlobalVariableExpression *expr : globalExpressions) {
    DIGlobalVariableExpressionAttr globalExpressionAttr =
        debugImporter->translateGlobalVariableExpression(expr);
    globalExpressionAttrs.push_back(globalExpressionAttr);
  }

  // Workaround to support LLVM's nameless globals. MLIR, in contrast to LLVM,
  // always requires a symbol name.
  StringRef globalName = globalVar->getName();
  if (globalName.empty())
    globalName = getOrCreateNamelessSymbolName(globalVar).getValue();

  GlobalOp globalOp = GlobalOp::create(
      builder, mlirModule.getLoc(), type, globalVar->isConstant(),
      convertLinkageFromLLVM(globalVar->getLinkage()), StringRef(globalName),
      valueAttr, alignment, /*addrSpace=*/globalVar->getAddressSpace(),
      /*dsoLocal=*/globalVar->isDSOLocal(),
      /*thread_local=*/globalVar->isThreadLocal(), /*comdat=*/SymbolRefAttr(),
      /*attrs=*/ArrayRef<NamedAttribute>(), /*dbgExprs=*/globalExpressionAttrs);
  globalInsertionOp = globalOp;
  // The export writes `externally_initialized`, so the import keeps it: the
  // initializer of such a global is not its value at run time.
  if (globalVar->isExternallyInitialized())
    globalOp.setExternallyInitialized(true);

  if (globalVar->hasInitializer() && !valueAttr) {
    clearRegionState();
    Block *block = builder.createBlock(&globalOp.getInitializerRegion());
    setConstantInsertionPointToStart(block);
    FailureOr<Value> initializer =
        convertConstantExpr(globalVar->getInitializer());
    if (failed(initializer))
      return failure();
    ReturnOp::create(builder, globalOp.getLoc(), *initializer);
  }
  if (globalVar->hasAtLeastLocalUnnamedAddr()) {
    globalOp.setUnnamedAddr(
        convertUnnamedAddrFromLLVM(globalVar->getUnnamedAddr()));
  }
  // A variable whose expressions no compile unit of `!llvm.dbg.cu` lists (a
  // pass made the variable and its debug info after the units were written).
  const llvm::NamedMDNode *units =
      llvmModule->getNamedMetadata(LLVMDialect::getDebugCompileUnitsAttrName());
  if (passImport && !globalExpressions.empty() && units) {
    if (!listedGlobalExpressions) {
      listedGlobalExpressions.emplace();
      for (const llvm::MDNode *operand : units->operands())
        if (auto *unit = dyn_cast_if_present<llvm::DICompileUnit>(operand))
          for (llvm::DIGlobalVariableExpression *expr :
               unit->getGlobalVariables())
            listedGlobalExpressions->insert(expr);
    }
    if (llvm::none_of(globalExpressions,
                      [&](llvm::DIGlobalVariableExpression *expr) {
                        return listedGlobalExpressions->contains(expr);
                      }))
      globalOp->setAttr(LLVMDialect::getDbgUnlistedAttrName(),
                        UnitAttr::get(context));
  }
  if (globalVar->hasSection())
    globalOp.setSection(globalVar->getSection());
  globalOp.setVisibility_(
      convertVisibilityFromLLVM(globalVar->getVisibility()));

  if (globalVar->hasComdat())
    globalOp.setComdatAttr(comdatMapping.lookup(globalVar->getComdat()));

  processTargetSpecificAttrs(globalVar, globalOp);

  // Convert non-debug metadata on the global variable.
  SmallVector<std::pair<unsigned, llvm::MDNode *>> allMetadata;
  globalVar->getAllMetadata(allMetadata);
  SmallVector<llvm::MDNode *> typeNodes;
  for (auto &[kind, node] : allMetadata) {
    // `!dbg` is the global's DIGlobalVariableExpression list, already converted
    // into `dbg_exprs` above. It is not routed through the dialect interface,
    // so reporting it here would be a false alarm.
    if (kind == llvm::LLVMContext::MD_dbg)
      continue;
    if (!iface.isConvertibleMetadata(kind)) {
      // Only instruction metadata used to warn here, which is why the
      // global-level losses went unnoticed for so long.
      if (emitExpensiveWarnings)
        emitWarning(globalOp.getLoc())
            << "dropped global metadata: !"
            << getMetadataKindName(globalVar->getContext(), kind) << " on "
            << renderValue(*globalVar);
      continue;
    }
    if (kind == llvm::LLVMContext::MD_type) {
      typeNodes.push_back(node);
      continue;
    }
    if (failed(iface.setMetadataAttrs(builder, kind, node, globalOp, *this))) {
      emitWarning(globalOp.getLoc())
          << "unhandled global metadata: " << renderMetadata(node) << " on "
          << renderValue(*globalVar);
    }
  }
  batchSetTypeMetadata(builder, typeNodes, globalOp, *this);

  return success();
}

LogicalResult
ModuleImport::convertGlobalCtorsAndDtors(llvm::GlobalVariable *globalVar) {
  if (!globalVar->hasInitializer() || !globalVar->hasAppendingLinkage())
    return failure();
  llvm::Constant *initializer = globalVar->getInitializer();

  bool knownInit = isa<llvm::ConstantArray>(initializer) ||
                   isa<llvm::ConstantAggregateZero>(initializer);
  if (!knownInit)
    return failure();

  // ConstantAggregateZero does not engage with the operand initialization
  // in the loop that follows - there should be no operands. This implies
  // empty ctor/dtor lists.
  if (auto *caz = dyn_cast<llvm::ConstantAggregateZero>(initializer)) {
    if (caz->getElementCount().getFixedValue() != 0)
      return failure();
  }

  SmallVector<Attribute> funcs;
  SmallVector<int32_t> priorities;
  SmallVector<Attribute> dataList;
  for (llvm::Value *operand : initializer->operands()) {
    auto *aggregate = dyn_cast<llvm::ConstantAggregate>(operand);
    if (!aggregate || aggregate->getNumOperands() != 3)
      return failure();

    auto *priority = dyn_cast<llvm::ConstantInt>(aggregate->getOperand(0));
    auto *func = dyn_cast<llvm::Function>(aggregate->getOperand(1));
    auto *data = dyn_cast<llvm::Constant>(aggregate->getOperand(2));
    if (!priority || !func || !data)
      return failure();

    auto *gv = dyn_cast_or_null<llvm::GlobalValue>(data);
    Attribute dataAttr;
    if (gv)
      dataAttr = FlatSymbolRefAttr::get(context, gv->getName());
    else if (data->isNullValue())
      dataAttr = ZeroAttr::get(context);
    else
      return failure();

    funcs.push_back(FlatSymbolRefAttr::get(context, func->getName()));
    priorities.push_back(priority->getValue().getZExtValue());
    dataList.push_back(dataAttr);
  }

  // Insert the global after the last one or at the start of the module.
  OpBuilder::InsertionGuard guard = setGlobalInsertionPoint();

  if (globalVar->getName() == getGlobalCtorsVarName()) {
    globalInsertionOp = LLVM::GlobalCtorsOp::create(
        builder, mlirModule.getLoc(), builder.getArrayAttr(funcs),
        builder.getI32ArrayAttr(priorities), builder.getArrayAttr(dataList));
    return success();
  }
  globalInsertionOp = LLVM::GlobalDtorsOp::create(
      builder, mlirModule.getLoc(), builder.getArrayAttr(funcs),
      builder.getI32ArrayAttr(priorities), builder.getArrayAttr(dataList));
  return success();
}

SetVector<llvm::Constant *>
ModuleImport::getConstantsToConvert(llvm::Constant *constant) {
  // Return the empty set if the constant has been translated before.
  if (valueMapping.contains(constant))
    return {};

  // Traverse the constants in post-order and stop the traversal if a constant
  // already has a `valueMapping` from an earlier constant translation or if the
  // constant is traversed a second time.
  SetVector<llvm::Constant *> orderedSet;
  SetVector<llvm::Constant *> workList;
  DenseMap<llvm::Constant *, SmallVector<llvm::Constant *>> adjacencyLists;
  workList.insert(constant);
  while (!workList.empty()) {
    llvm::Constant *current = workList.back();
    // References of global objects are just pointers to the object. Avoid
    // walking the elements of these here.
    if (isa<llvm::GlobalObject>(current) || isa<llvm::GlobalAlias>(current)) {
      orderedSet.insert(current);
      workList.pop_back();
      continue;
    }

    // Collect all dependencies of the current constant and add them to the
    // adjacency list if none has been computed before.
    auto [adjacencyIt, inserted] = adjacencyLists.try_emplace(current);
    if (inserted) {
      // Add all constant operands to the adjacency list and skip any other
      // values such as basic block addresses.
      for (llvm::Value *operand : current->operands())
        if (auto *constDependency = dyn_cast<llvm::Constant>(operand))
          adjacencyIt->getSecond().push_back(constDependency);
      // Use the getElementValue method to add the dependencies of zero
      // initialized aggregate constants since they do not take any operands.
      // A scalable vector has no fixed element count; its zero converts to a
      // ZeroOp, which needs none of its elements.
      if (auto *constAgg = dyn_cast<llvm::ConstantAggregateZero>(current);
          constAgg && !isa<llvm::ScalableVectorType>(constAgg->getType())) {
        unsigned numElements = constAgg->getElementCount().getFixedValue();
        for (unsigned i = 0, e = numElements; i != e; ++i)
          adjacencyIt->getSecond().push_back(constAgg->getElementValue(i));
      }
    }
    // Add the current constant to the `orderedSet` of the traversed nodes if
    // all its dependencies have been traversed before. Additionally, remove the
    // constant from the `workList` and continue the traversal.
    if (adjacencyIt->getSecond().empty()) {
      orderedSet.insert(current);
      workList.pop_back();
      continue;
    }
    // Add the next dependency from the adjacency list to the `workList` and
    // continue the traversal. Remove the dependency from the adjacency list to
    // mark that it has been processed. Only enqueue the dependency if it has no
    // `valueMapping` from an earlier translation and if it has not been
    // enqueued before.
    llvm::Constant *dependency = adjacencyIt->getSecond().pop_back_val();
    if (valueMapping.contains(dependency) || workList.contains(dependency) ||
        orderedSet.contains(dependency))
      continue;
    workList.insert(dependency);
  }

  return orderedSet;
}

FailureOr<Value> ModuleImport::convertConstant(llvm::Constant *constant) {
  Location loc = UnknownLoc::get(context);

  // Convert constants that can be represented as attributes.
  if (Attribute attr = getConstantAsAttr(constant)) {
    Type type = convertType(constant->getType());
    if (auto symbolRef = dyn_cast<FlatSymbolRefAttr>(attr)) {
      return AddressOfOp::create(builder, loc, type, symbolRef.getValue())
          .getResult();
    }
    return ConstantOp::create(builder, loc, type, attr).getResult();
  }

  // Convert null pointer constants.
  if (auto *nullPtr = dyn_cast<llvm::ConstantPointerNull>(constant)) {
    Type type = convertType(nullPtr->getType());
    return ZeroOp::create(builder, loc, type).getResult();
  }

  // Convert none token constants.
  if (isa<llvm::ConstantTokenNone>(constant)) {
    return NoneTokenOp::create(builder, loc).getResult();
  }

  // Convert poison.
  if (auto *poisonVal = dyn_cast<llvm::PoisonValue>(constant)) {
    Type type = convertType(poisonVal->getType());
    return PoisonOp::create(builder, loc, type).getResult();
  }

  // Convert undef.
  if (auto *undefVal = dyn_cast<llvm::UndefValue>(constant)) {
    Type type = convertType(undefVal->getType());
    return UndefOp::create(builder, loc, type).getResult();
  }

  // Convert dso_local_equivalent.
  if (auto *dsoLocalEquivalent = dyn_cast<llvm::DSOLocalEquivalent>(constant)) {
    Type type = convertType(dsoLocalEquivalent->getType());
    return DSOLocalEquivalentOp::create(
               builder, loc, type,
               FlatSymbolRefAttr::get(
                   builder.getContext(),
                   dsoLocalEquivalent->getGlobalValue()->getName()))
        .getResult();
  }

  // Convert global variable accesses.
  if (auto *globalObj = dyn_cast<llvm::GlobalObject>(constant)) {
    Type type = convertType(globalObj->getType());
    StringRef globalName = globalObj->getName();
    FlatSymbolRefAttr symbolRef;
    // Empty names are only allowed for global variables.
    if (globalName.empty())
      symbolRef =
          getOrCreateNamelessSymbolName(cast<llvm::GlobalVariable>(globalObj));
    else
      symbolRef = FlatSymbolRefAttr::get(context, globalName);
    return AddressOfOp::create(builder, loc, type, symbolRef).getResult();
  }

  // Convert global alias accesses.
  if (auto *globalAliasObj = dyn_cast<llvm::GlobalAlias>(constant)) {
    Type type = convertType(globalAliasObj->getType());
    StringRef aliaseeName = globalAliasObj->getName();
    FlatSymbolRefAttr symbolRef = FlatSymbolRefAttr::get(context, aliaseeName);
    return AddressOfOp::create(builder, loc, type, symbolRef).getResult();
  }

  // Convert constant expressions.
  if (auto *constExpr = dyn_cast<llvm::ConstantExpr>(constant)) {
    // Extract inrange from GEP constant expressions before converting to
    // instruction form, since getAsInstruction() loses this information.
    std::optional<llvm::ConstantRange> gepInRange;
    if (constExpr->getOpcode() == llvm::Instruction::GetElementPtr) {
      auto *gepOp = cast<llvm::GEPOperator>(constExpr);
      gepInRange = gepOp->getInRange();
    }

    // Convert the constant expression to a temporary LLVM instruction and
    // translate it using the `processInstruction` method. Delete the
    // instruction after the translation and remove it from `valueMapping`,
    // since later calls to `getAsInstruction` may return the same address
    // resulting in a conflicting `valueMapping` entry.
    llvm::Instruction *inst = constExpr->getAsInstruction();
    llvm::scope_exit guard([&]() {
      assert(!noResultOpMapping.contains(inst) &&
             "expected constant expression to return a result");
      valueMapping.erase(inst);
      inst->deleteValue();
    });
    // Note: `processInstruction` does not call `convertConstant` recursively
    // since all constant dependencies have been converted before.
    assert(llvm::all_of(inst->operands(), [&](llvm::Value *value) {
      return valueMapping.contains(value);
    }));
    if (failed(processInstruction(inst)))
      return failure();

    // Attach inrange to the GEPOp if the original constant expression had it.
    if (gepInRange) {
      Value result = lookupValue(inst);
      if (auto gepOp = result.getDefiningOp<GEPOp>()) {
        int32_t start = gepInRange->getLower().getSExtValue();
        int32_t end = gepInRange->getUpper().getSExtValue();
        gepOp.setInRange(
            DenseI32ArrayAttr::get(builder.getContext(), {start, end}));
      }
    }

    return lookupValue(inst);
  }

  // Convert zero-initialized aggregates to ZeroOp.
  if (auto *aggregateZero = dyn_cast<llvm::ConstantAggregateZero>(constant)) {
    Type type = convertType(aggregateZero->getType());
    return ZeroOp::create(builder, loc, type).getResult();
  }

  // A zero aggregate without elements: no insertion would make it differ
  // from the undef root below.
  if (auto *caz = dyn_cast<llvm::ConstantAggregateZero>(constant);
      (importEmptyZeroAsZero || passImport) && caz &&
      caz->getElementCount().getFixedValue() == 0) {
    Type type = convertType(constant->getType());
    return builder.create<ZeroOp>(loc, type).getResult();
  }

  // Convert aggregate constants.
  if (auto *constAgg = dyn_cast<llvm::ConstantAggregate>(constant)) {
    // Lookup the aggregate elements that have been converted before.
    SmallVector<Value> elementValues;

    elementValues.reserve(constAgg->getNumOperands());
    for (llvm::Value *operand : constAgg->operands())
      elementValues.push_back(lookupValue(operand));

    assert(llvm::count(elementValues, nullptr) == 0 &&
           "expected all elements have been converted before");

    // Generate an UndefOp as root value and insert the aggregate elements.
    Type rootType = convertType(constant->getType());
    bool isArrayOrStruct = isa<LLVMArrayType, LLVMStructType>(rootType);
    assert((isArrayOrStruct || LLVM::isCompatibleVectorType(rootType)) &&
           "unrecognized aggregate type");
    Value root = UndefOp::create(builder, loc, rootType);
    for (const auto &it : llvm::enumerate(elementValues)) {
      if (isArrayOrStruct) {
        root =
            InsertValueOp::create(builder, loc, root, it.value(), it.index());
      } else {
        Attribute indexAttr = builder.getI32IntegerAttr(it.index());
        Value indexValue =
            ConstantOp::create(builder, loc, builder.getI32Type(), indexAttr);
        root = InsertElementOp::create(builder, loc, rootType, root, it.value(),
                                       indexValue);
      }
    }
    return root;
  }

  if (auto *constTargetNone = dyn_cast<llvm::ConstantTargetNone>(constant)) {
    LLVMTargetExtType targetExtType =
        cast<LLVMTargetExtType>(convertType(constTargetNone->getType()));
    assert(targetExtType.hasProperty(LLVMTargetExtType::HasZeroInit) &&
           "target extension type does not support zero-initialization");
    // Create llvm.mlir.zero operation to represent zero-initialization of
    // target extension type.
    return LLVM::ZeroOp::create(builder, loc, targetExtType).getRes();
  }

  if (auto *blockAddr = dyn_cast<llvm::BlockAddress>(constant)) {
    auto fnSym =
        FlatSymbolRefAttr::get(context, blockAddr->getFunction()->getName());
    auto blockTag =
        BlockTagAttr::get(context, blockAddr->getBasicBlock()->getNumber());
    return BlockAddressOp::create(
               builder, loc, convertType(blockAddr->getType()),
               BlockAddressAttr::get(context, fnSym, blockTag))
        .getRes();
  }

  // Handle NoCFIValue: unwrap to the underlying global value's address and
  // mark the result with a "no_cfi" attribute so the export can reconstruct it.
  if (auto *noCFI = dyn_cast<llvm::NoCFIValue>(constant)) {
    llvm::GlobalValue *gv = noCFI->getGlobalValue();
    Type type = convertType(noCFI->getType());
    FlatSymbolRefAttr symbolRef =
        FlatSymbolRefAttr::get(context, gv->getName());
    auto addressOf = AddressOfOp::create(builder, loc, type, symbolRef);
    addressOf->setAttr("llvm.no_cfi", builder.getUnitAttr());
    return addressOf.getResult();
  }

  StringRef error = "";

  if (isa<llvm::ConstantPtrAuth>(constant))
    error = " since ptrauth(...) is unsupported";

  if (isa<llvm::GlobalValue>(constant))
    error = " since global value is unsupported";

  return emitError(loc) << "unhandled constant: " << renderValue(*constant)
                        << error;
}

FailureOr<Value> ModuleImport::convertConstantExpr(llvm::Constant *constant) {
  // Only call the function for constants that have not been translated before
  // since it updates the constant insertion point assuming the converted
  // constant has been introduced at the end of the constant section.
  assert(!valueMapping.contains(constant) &&
         "expected constant has not been converted before");
  assert(constantInsertionBlock &&
         "expected the constant insertion block to be non-null");

  // Insert the constant after the last one or at the start of the entry block.
  OpBuilder::InsertionGuard guard(builder);
  if (!constantInsertionOp)
    builder.setInsertionPointToStart(constantInsertionBlock);
  else
    builder.setInsertionPointAfter(constantInsertionOp);

  // Convert all constants of the expression and add them to `valueMapping`.
  SetVector<llvm::Constant *> constantsToConvert =
      getConstantsToConvert(constant);
  for (llvm::Constant *constantToConvert : constantsToConvert) {
    FailureOr<Value> converted = convertConstant(constantToConvert);
    if (failed(converted))
      return failure();
    mapValue(constantToConvert, *converted);
  }

  // Update the constant insertion point and return the converted constant.
  Value result = lookupValue(constant);
  constantInsertionOp = result.getDefiningOp();
  return result;
}

FailureOr<Value> ModuleImport::convertValue(llvm::Value *value) {
  assert(!isa<llvm::MetadataAsValue>(value) &&
         "expected value to not be metadata");

  // Return the mapped value if it has been converted before.
  auto it = valueMapping.find(value);
  if (it != valueMapping.end())
    return it->getSecond();

  // Convert constants such as immediate values that have no mapping yet.
  if (auto *constant = dyn_cast<llvm::Constant>(value))
    return convertConstantExpr(constant);

  Location loc = UnknownLoc::get(context);
  if (auto *inst = dyn_cast<llvm::Instruction>(value))
    loc = translateLoc(inst->getDebugLoc());
  return emitError(loc) << "unhandled value: " << renderValue(*value);
}

FailureOr<Value> ModuleImport::convertMetadataValue(llvm::Value *value) {
  // A value may be wrapped as metadata, for example, when passed to a debug
  // intrinsic. Unwrap these values before the conversion.
  auto *nodeAsVal = dyn_cast<llvm::MetadataAsValue>(value);
  if (!nodeAsVal)
    return failure();
  auto *node = dyn_cast<llvm::ValueAsMetadata>(nodeAsVal->getMetadata());
  if (!node)
    return failure();
  value = node->getValue();

  // Return the mapped value if it has been converted before.
  auto it = valueMapping.find(value);
  if (it != valueMapping.end())
    return it->getSecond();

  // Convert constants such as immediate values that have no mapping yet.
  if (auto *constant = dyn_cast<llvm::Constant>(value))
    return convertConstantExpr(constant);
  return failure();
}

FailureOr<SmallVector<Value>>
ModuleImport::convertValues(ArrayRef<llvm::Value *> values) {
  SmallVector<Value> remapped;
  remapped.reserve(values.size());
  for (llvm::Value *value : values) {
    FailureOr<Value> converted = convertValue(value);
    if (failed(converted))
      return failure();
    remapped.push_back(*converted);
  }
  return remapped;
}

LogicalResult ModuleImport::convertIntrinsicArguments(
    ArrayRef<llvm::Value *> values, ArrayRef<llvm::OperandBundleUse> opBundles,
    bool requiresOpBundles, ArrayRef<unsigned> immArgPositions,
    ArrayRef<StringLiteral> immArgAttrNames, SmallVectorImpl<Value> &valuesOut,
    SmallVectorImpl<NamedAttribute> &attrsOut) {
  assert(immArgPositions.size() == immArgAttrNames.size() &&
         "LLVM `immArgPositions` and MLIR `immArgAttrNames` should have equal "
         "length");

  SmallVector<llvm::Value *> operands(values);
  for (auto [immArgPos, immArgName] :
       llvm::zip(immArgPositions, immArgAttrNames)) {
    auto &value = operands[immArgPos];
    auto *constant = llvm::cast<llvm::Constant>(value);
    auto attr = getScalarConstantAsAttr(builder, constant);
    assert(attr && attr.getType().isIntOrFloat() &&
           "expected immarg to be float or integer constant");
    auto nameAttr = StringAttr::get(attr.getContext(), immArgName);
    attrsOut.push_back({nameAttr, attr});
    // Mark matched attribute values as null (so they can be removed below).
    value = nullptr;
  }

  for (llvm::Value *value : operands) {
    if (!value)
      continue;
    // An intrinsic operand can be metadata rather than a value --
    // `llvm.dbg.assign` takes several, and `llvm.allow.runtime.check` takes an
    // `MDString`. `convertValue` *asserts* on those rather than declining, so
    // the import aborted on IR that is perfectly valid. Decline instead: the
    // caller then reports the intrinsic as unhandled, which is the outcome for
    // every other operand shape the dialect cannot express.
    if (isa<llvm::MetadataAsValue>(value))
      return failure();
    auto mlirValue = convertValue(value);
    if (failed(mlirValue))
      return failure();
    valuesOut.push_back(*mlirValue);
  }

  SmallVector<int> opBundleSizes;
  SmallVector<Attribute> opBundleTagAttrs;
  if (requiresOpBundles) {
    opBundleSizes.reserve(opBundles.size());
    opBundleTagAttrs.reserve(opBundles.size());

    for (const llvm::OperandBundleUse &bundle : opBundles) {
      opBundleSizes.push_back(bundle.Inputs.size());
      opBundleTagAttrs.push_back(StringAttr::get(context, bundle.getTagName()));

      for (const llvm::Use &opBundleOperand : bundle.Inputs) {
        // Declined like a metadata argument above: convertValue asserts on
        // metadata, and a bundle operand reaches it through this loop.
        if (isa<llvm::MetadataAsValue>(opBundleOperand.get()))
          return failure();
        auto operandMlirValue = convertValue(opBundleOperand.get());
        if (failed(operandMlirValue))
          return failure();
        valuesOut.push_back(*operandMlirValue);
      }
    }

    auto opBundleSizesAttr = DenseI32ArrayAttr::get(context, opBundleSizes);
    auto opBundleSizesAttrNameAttr =
        StringAttr::get(context, LLVMDialect::getOpBundleSizesAttrName());
    attrsOut.push_back({opBundleSizesAttrNameAttr, opBundleSizesAttr});

    auto opBundleTagsAttr = ArrayAttr::get(context, opBundleTagAttrs);
    auto opBundleTagsAttrNameAttr =
        StringAttr::get(context, LLVMDialect::getOpBundleTagsAttrName());
    attrsOut.push_back({opBundleTagsAttrNameAttr, opBundleTagsAttr});
  }

  return success();
}

IntegerAttr ModuleImport::matchIntegerAttr(llvm::Value *value) {
  IntegerAttr integerAttr;
  FailureOr<Value> converted = convertValue(value);
  bool success = succeeded(converted) &&
                 matchPattern(*converted, m_Constant(&integerAttr));
  assert(success && "expected a constant integer value");
  (void)success;
  return integerAttr;
}

FloatAttr ModuleImport::matchFloatAttr(llvm::Value *value) {
  FloatAttr floatAttr;
  FailureOr<Value> converted = convertValue(value);
  bool success =
      succeeded(converted) && matchPattern(*converted, m_Constant(&floatAttr));
  assert(success && "expected a constant float value");
  (void)success;
  return floatAttr;
}

DILocalVariableAttr ModuleImport::matchLocalVariableAttr(
    llvm::PointerUnion<llvm::Value *, llvm::DILocalVariable *> valOrVariable) {
  llvm::DILocalVariable *node = nullptr;
  if (auto *value = dyn_cast<llvm::Value *>(valOrVariable)) {
    auto *nodeAsVal = cast<llvm::MetadataAsValue>(value);
    node = cast<llvm::DILocalVariable>(nodeAsVal->getMetadata());
  } else {
    node = cast<llvm::DILocalVariable *>(valOrVariable);
  }
  return debugImporter->translate(node);
}

DILabelAttr ModuleImport::matchLabelAttr(llvm::Value *value) {
  auto *nodeAsVal = cast<llvm::MetadataAsValue>(value);
  auto *node = cast<llvm::DILabel>(nodeAsVal->getMetadata());
  return debugImporter->translate(node);
}

FPExceptionBehaviorAttr
ModuleImport::matchFPExceptionBehaviorAttr(llvm::Value *value) {
  auto *metadata = cast<llvm::MetadataAsValue>(value);
  auto *mdstr = cast<llvm::MDString>(metadata->getMetadata());
  std::optional<llvm::fp::ExceptionBehavior> optLLVM =
      llvm::convertStrToExceptionBehavior(mdstr->getString());
  assert(optLLVM && "Expecting FP exception behavior");
  return builder.getAttr<FPExceptionBehaviorAttr>(
      convertFPExceptionBehaviorFromLLVM(*optLLVM));
}

RoundingModeAttr ModuleImport::matchRoundingModeAttr(llvm::Value *value) {
  auto *metadata = cast<llvm::MetadataAsValue>(value);
  auto *mdstr = cast<llvm::MDString>(metadata->getMetadata());
  std::optional<llvm::RoundingMode> optLLVM =
      llvm::convertStrToRoundingMode(mdstr->getString());
  assert(optLLVM && "Expecting rounding mode");
  return builder.getAttr<RoundingModeAttr>(
      convertRoundingModeFromLLVM(*optLLVM));
}

FailureOr<SmallVector<AliasScopeAttr>>
ModuleImport::matchAliasScopeAttrs(llvm::Value *value) {
  auto *nodeAsVal = cast<llvm::MetadataAsValue>(value);
  auto *node = cast<llvm::MDNode>(nodeAsVal->getMetadata());
  return lookupAliasScopeAttrs(node);
}

Location ModuleImport::translateLoc(llvm::DILocation *loc) {
  return debugImporter->translateLoc(loc);
}

LogicalResult
ModuleImport::convertBranchArgs(llvm::Instruction *branch,
                                llvm::BasicBlock *target,
                                SmallVectorImpl<Value> &blockArguments) {
  for (auto inst = target->begin(); isa<llvm::PHINode>(inst); ++inst) {
    auto *phiInst = cast<llvm::PHINode>(&*inst);
    llvm::Value *value = phiInst->getIncomingValueForBlock(branch->getParent());
    FailureOr<Value> converted = convertValue(value);
    if (failed(converted))
      return failure();
    blockArguments.push_back(*converted);
  }
  return success();
}

FailureOr<SmallVector<Value>>
ModuleImport::convertCallOperands(llvm::CallBase *callInst,
                                  bool allowInlineAsm) {
  bool isInlineAsm = callInst->isInlineAsm();
  if (isInlineAsm && !allowInlineAsm)
    return failure();

  SmallVector<Value> operands;

  // Cannot use isIndirectCall() here because we need to handle Constant callees
  // that are not considered indirect calls by LLVM. However, in MLIR, they are
  // treated as indirect calls to constant operands that need to be converted.
  // Skip the callee operand if it's inline assembly, as it's handled separately
  // in InlineAsmOp.
  llvm::Value *calleeOperand = callInst->getCalledOperand();
  if (!isa<llvm::Function, llvm::GlobalIFunc>(calleeOperand) && !isInlineAsm) {
    FailureOr<Value> called = convertValue(calleeOperand);
    if (failed(called))
      return failure();
    operands.push_back(*called);
  }

  SmallVector<llvm::Value *> args(callInst->args());

  // A call can reach this generic path carrying a metadata operand. A modelled
  // intrinsic gets its metadata through `convertIntrinsicArguments` and never
  // arrives here -- but a function whose name merely starts with `llvm.` is
  // not an intrinsic, and the change above deliberately routes those down the
  // ordinary call path, metadata operands and all.
  //
  // `convertValue` *asserts* on metadata rather than declining, so that
  // aborted the import instead of reporting the instruction as unhandled.
  // Decline here so it takes the "dropped instruction" path like any other
  // operand shape the dialect cannot express.
  if (llvm::any_of(args, [](llvm::Value *arg) {
        return isa<llvm::MetadataAsValue>(arg);
      })) {
    // The caller returns failure without a diagnostic of its own, so the
    // reason is emitted here -- otherwise the import fails with nothing
    // printed at all, which is harder to act on than the crash was.
    return emitError(translateLoc(callInst->getDebugLoc()))
           << "unhandled instruction: a metadata operand has no dialect "
              "representation: "
           << renderValue(*callInst);
  }

  FailureOr<SmallVector<Value>> arguments = convertValues(args);
  if (failed(arguments))
    return failure();

  llvm::append_range(operands, *arguments);
  return operands;
}

/// Checks if `callType` and `calleeType` are compatible and can be represented
/// in MLIR.
static LogicalResult
checkFunctionTypeCompatibility(LLVMFunctionType callType,
                               LLVMFunctionType calleeType) {
  if (callType.getReturnType() != calleeType.getReturnType())
    return failure();

  if (calleeType.isVarArg()) {
    // For variadic functions, the call can have more types than the callee
    // specifies.
    if (callType.getNumParams() < calleeType.getNumParams())
      return failure();
  } else {
    // For non-variadic functions, the number of parameters needs to be the
    // same.
    if (callType.getNumParams() != calleeType.getNumParams())
      return failure();
  }

  // Check that all operands match.
  for (auto [operandType, argumentType] :
       llvm::zip(callType.getParams(), calleeType.getParams()))
    if (operandType != argumentType)
      return failure();

  return success();
}

FailureOr<LLVMFunctionType>
ModuleImport::convertFunctionType(llvm::CallBase *callInst,
                                  bool &isIncompatibleCall) {
  isIncompatibleCall = false;
  auto castOrFailure = [](Type convertedType) -> FailureOr<LLVMFunctionType> {
    auto funcTy = dyn_cast_or_null<LLVMFunctionType>(convertedType);
    if (!funcTy)
      return failure();
    return funcTy;
  };

  llvm::Value *calledOperand = callInst->getCalledOperand();
  FailureOr<LLVMFunctionType> callType =
      castOrFailure(convertType(callInst->getFunctionType()));
  if (failed(callType))
    return failure();
  auto *callee = dyn_cast<llvm::Function>(calledOperand);

  llvm::FunctionType *origCalleeType = nullptr;
  if (callee) {
    origCalleeType = callee->getFunctionType();
  } else if (auto *ifunc = dyn_cast<llvm::GlobalIFunc>(calledOperand)) {
    origCalleeType = cast<llvm::FunctionType>(ifunc->getValueType());
  }

  // For indirect calls, return the type of the call itself.
  if (!origCalleeType)
    return callType;

  FailureOr<LLVMFunctionType> calleeType =
      castOrFailure(convertType(origCalleeType));
  if (failed(calleeType))
    return failure();

  // A call passes its arguments as its own type says: as named ones up to the
  // last parameter of its type, and the rest as variadic ones. With
  // `keepCallTypes`, a call whose type differs from the type of its variadic
  // callee, such as a call of an unprototyped C function, keeps its own type:
  // it becomes a call through the callee's address, which the export writes as
  // the original call.
  if (keepCallTypes && *callType != *calleeType &&
      succeeded(checkFunctionTypeCompatibility(*callType, *calleeType))) {
    isIncompatibleCall = true;
    return callType;
  }

  // Compare the types and notify users via `isIncompatibleCall` if they are not
  // compatible.
  if (failed(checkFunctionTypeCompatibility(*callType, *calleeType))) {
    isIncompatibleCall = true;
    Location loc = translateLoc(callInst->getDebugLoc());
    emitWarning(loc) << "incompatible call and callee types: " << *callType
                     << " and " << *calleeType;
    return callType;
  }

  return calleeType;
}

FlatSymbolRefAttr ModuleImport::convertCalleeName(llvm::CallBase *callInst) {
  llvm::Value *calledOperand = callInst->getCalledOperand();
  if (isa<llvm::Function, llvm::GlobalIFunc>(calledOperand))
    return SymbolRefAttr::get(context, calledOperand->getName());
  return {};
}

/// Records an intrinsic call's call-site attributes on the op it became; see
/// `LLVMDialect::getIntrinsicCallFnAttrsName`.
void ModuleImport::setIntrinsicCallAttrs(llvm::CallInst *inst, Operation *op) {
  MLIRContext *context = op->getContext();
  llvm::AttributeList attrs = inst->getAttributes();
  SmallVector<Attribute> fnAttrs;
  for (llvm::Attribute attr : attrs.getFnAttrs()) {
    if (attr.isEnumAttribute()) {
      fnAttrs.push_back(StringAttr::get(
          context, llvm::Attribute::getNameFromAttrKind(attr.getKindAsEnum())));
    } else if (attr.isIntAttribute()) {
      fnAttrs.push_back(ArrayAttr::get(
          context,
          {StringAttr::get(context, llvm::Attribute::getNameFromAttrKind(
                                        attr.getKindAsEnum())),
           IntegerAttr::get(IntegerType::get(context, 64),
                            attr.getValueAsInt())}));
    } else if (attr.isStringAttribute()) {
      fnAttrs.push_back(ArrayAttr::get(
          context, {StringAttr::get(context, attr.getKindAsString()),
                    StringAttr::get(context, attr.getValueAsString())}));
    }
  }
  if (!fnAttrs.empty())
    op->setAttr(LLVMDialect::getIntrinsicCallFnAttrsName(),
                ArrayAttr::get(context, fnAttrs));
  // An op with typed argument slots already carries the parameter and return
  // attributes there; the generated import filled them. Recording them again
  // would carry every attribute twice and write it back twice on export.
  if (isa<ArgAndResultAttrsOpInterface>(op)) {
    // An immediate argument (`immarg`) is an attribute of the op, not an
    // operand, so its call-site attributes (LLVM 22 clang writes `noundef`
    // on a memory intrinsic's `isvolatile`) have no typed slot. The pass
    // import records them here, every other argument's left empty.
    if (passImport) {
      llvm::Function *callee = inst->getCalledFunction();
      SmallVector<Attribute> immArgAttrs;
      bool anyImmArgAttrs = false;
      for (unsigned i = 0, e = inst->arg_size(); i != e; ++i) {
        llvm::AttributeSet argAttr;
        if (callee && callee->hasParamAttribute(i, llvm::Attribute::ImmArg))
          argAttr = attrs.getParamAttrs(i);
        anyImmArgAttrs |= argAttr.hasAttributes();
        immArgAttrs.push_back(convertArgOrResultAttrSet(argAttr));
      }
      if (anyImmArgAttrs)
        op->setAttr(LLVMDialect::getIntrinsicCallArgAttrsName(),
                    ArrayAttr::get(context, immArgAttrs));
    }
    return;
  }
  SmallVector<Attribute> argAttrs;
  bool anyArgAttrs = false;
  for (unsigned i = 0, e = inst->arg_size(); i != e; ++i) {
    llvm::AttributeSet argAttr = attrs.getParamAttrs(i);
    anyArgAttrs |= argAttr.hasAttributes();
    argAttrs.push_back(convertArgOrResultAttrSet(argAttr));
  }
  if (anyArgAttrs)
    op->setAttr(LLVMDialect::getIntrinsicCallArgAttrsName(),
                ArrayAttr::get(context, argAttrs));
  if (attrs.getRetAttrs().hasAttributes())
    op->setAttr(LLVMDialect::getIntrinsicCallResAttrsName(),
                convertArgOrResultAttrSet(attrs.getRetAttrs()));
}

/// LLVM's bitcode reader has a function's debug records start tracking their
/// values in function order, so `findDbgUsers` lists a value's records last
/// in the function first. The conversion makes them in the blocks'
/// topological order, which MLIR's use lists (newest first) then keep. Puts
/// each value's record uses in function order, last first, in the places
/// record uses have: the other uses keep theirs.
static void orderDebugRecordUses(LLVMFuncOp funcOp) {
  DenseMap<Operation *, unsigned> position;
  SetVector<Value> values;
  for (Block &block : funcOp.getBody())
    for (Operation &op : block)
      if (isa<DbgValueOp, DbgDeclareOp>(op)) {
        position[&op] = position.size();
        for (Value value : op.getOperands())
          values.insert(value);
      }
  for (Value value : values) {
    SmallVector<unsigned> slots;
    SmallVector<std::pair<unsigned, unsigned>> records; // position, old index
    unsigned numUses = 0;
    for (OpOperand &use : value.getUses()) {
      auto it = position.find(use.getOwner());
      if (it != position.end()) {
        slots.push_back(numUses);
        records.push_back({it->second, numUses});
      }
      ++numUses;
    }
    if (records.size() < 2)
      continue;
    llvm::stable_sort(records,
                      [](auto a, auto b) { return a.first > b.first; });
    SmallVector<unsigned> indices(numUses);
    for (unsigned i = 0; i < numUses; ++i)
      indices[i] = i;
    bool identity = true;
    for (auto [slot, record] : llvm::zip(slots, records)) {
      indices[record.second] = slot;
      identity &= record.second == slot;
    }
    if (!identity)
      value.shuffleUseList(indices);
  }
}

/// The dialect's fast-math flags of `flags`.
static FastmathFlags convertFastmathFlagsFromLLVM(llvm::FastMathFlags flags) {
  FastmathFlags value = {};
  value = bitEnumSet(value, FastmathFlags::nnan, flags.noNaNs());
  value = bitEnumSet(value, FastmathFlags::ninf, flags.noInfs());
  value = bitEnumSet(value, FastmathFlags::nsz, flags.noSignedZeros());
  value = bitEnumSet(value, FastmathFlags::arcp, flags.allowReciprocal());
  value = bitEnumSet(value, FastmathFlags::contract, flags.allowContract());
  value = bitEnumSet(value, FastmathFlags::afn, flags.approxFunc());
  value = bitEnumSet(value, FastmathFlags::reassoc, flags.allowReassoc());
  return value;
}

void ModuleImport::setPhiFastmath(const SetVector<llvm::BasicBlock *> &blocks) {
  for (llvm::BasicBlock *bb : blocks) {
    SmallVector<Attribute> flags;
    bool any = false;
    for (llvm::PHINode &phi : bb->phis()) {
      FastmathFlags value = {};
      if (isa<llvm::FPMathOperator>(&phi))
        value = convertFastmathFlagsFromLLVM(phi.getFastMathFlags());
      any |= value != FastmathFlags{};
      flags.push_back(FastmathFlagsAttr::get(context, value));
    }
    if (!any)
      continue;
    Block *block = lookupBlock(bb);
    if (flags.size() != block->getNumArguments())
      continue;
    auto blockFlags = ArrayAttr::get(context, flags);
    for (BlockOperand &use : block->getUses()) {
      Operation *terminator = use.getOwner();
      SmallVector<Attribute> perSuccessor;
      if (auto existing = terminator->getAttrOfType<ArrayAttr>(
              LLVMDialect::getPhiFastmathAttrName()))
        perSuccessor.assign(existing.begin(), existing.end());
      else
        perSuccessor.assign(terminator->getNumSuccessors(),
                            UnitAttr::get(context));
      perSuccessor[use.getOperandNumber()] = blockFlags;
      terminator->setAttr(LLVMDialect::getPhiFastmathAttrName(),
                          ArrayAttr::get(context, perSuccessor));
    }
  }
}

void ModuleImport::setPhiPositions(
    const SetVector<llvm::BasicBlock *> &blocks) {
  if (blocks.empty())
    return;
  DenseMap<Block *, unsigned> blockIndex;
  for (auto [i, block] :
       llvm::enumerate(*lookupBlock(blocks.front())->getParent()))
    blockIndex[&block] = i;
  DenseMap<Operation *, SmallVector<int32_t>> positions;
  // Per terminator and successor, the edge's position among the incoming
  // values of each phi with an order of its own.
  DenseMap<Operation *, SmallVector<SmallVector<int32_t>>> argPositions;
  for (llvm::BasicBlock *bb : blocks) {
    auto phis = bb->phis();
    if (phis.empty())
      continue;
    Block *block = lookupBlock(bb);
    // The edges in `phi`'s incoming order. A predecessor with several edges
    // to the block appears once per edge, matched to its successors in order.
    auto incomingOf = [&](llvm::PHINode *phi)
        -> std::optional<SmallVector<std::pair<Operation *, unsigned>>> {
      SmallVector<std::pair<Operation *, unsigned>> incoming;
      DenseMap<llvm::BasicBlock *, unsigned> seen;
      for (llvm::BasicBlock *pred : phi->blocks()) {
        if (!blocks.contains(pred))
          continue;
        Operation *terminator = lookupBlock(pred)->getTerminator();
        unsigned occurrence = seen[pred]++;
        std::optional<unsigned> successor;
        for (unsigned i = 0, e = terminator->getNumSuccessors(); i != e; ++i)
          if (terminator->getSuccessor(i) == block && occurrence-- == 0) {
            successor = i;
            break;
          }
        // An invoke or callbr whose result the block's phis take reaches the
        // block through a forwarding block, whose branch is the edge here.
        if (!successor) {
          occurrence = seen[pred] - 1;
          for (Block *forward : terminator->getSuccessors()) {
            auto branch = dyn_cast<BrOp>(&forward->front());
            if (!branch || branch->getNextNode() ||
                !branch->hasAttr("llvm_forwarding_branch") ||
                branch.getDest() != block || occurrence-- != 0)
              continue;
            terminator = branch;
            successor = 0;
            break;
          }
        }
        if (!successor)
          return std::nullopt;
        incoming.emplace_back(terminator, *successor);
      }
      return incoming;
    };
    SmallVector<std::pair<Operation *, unsigned>> uses;
    for (BlockOperand &use : block->getUses())
      uses.emplace_back(use.getOwner(), use.getOperandNumber());
    std::optional<SmallVector<std::pair<Operation *, unsigned>>> first =
        incomingOf(&*phis.begin());
    if (!first || uses.size() != first->size())
      continue;
    llvm::sort(uses, [&](auto a, auto b) {
      return std::make_pair(blockIndex.lookup(a.first->getBlock()), a.second) >
             std::make_pair(blockIndex.lookup(b.first->getBlock()), b.second);
    });
    // The block's order is its first phi's.
    if (uses != *first) {
      for (auto [position, edge] : llvm::enumerate(*first)) {
        SmallVector<int32_t> &edgePositions = positions[edge.first];
        if (edgePositions.empty())
          edgePositions.assign(edge.first->getNumSuccessors(), -1);
        edgePositions[edge.second] = position;
      }
    }
    // A later phi with another order has an order of its own (the pass
    // import only).
    for (auto [index, phi] : llvm::enumerate(llvm::drop_begin(phis))) {
      if (!passImport)
        break;
      std::optional<SmallVector<std::pair<Operation *, unsigned>>> incoming =
          incomingOf(&phi);
      if (!incoming || *incoming == *first || incoming->size() != first->size())
        continue;
      for (auto [position, edge] : llvm::enumerate(*incoming)) {
        SmallVector<SmallVector<int32_t>> &perSuccessor =
            argPositions[edge.first];
        perSuccessor.resize(edge.first->getNumSuccessors());
        SmallVector<int32_t> &perArgument = perSuccessor[edge.second];
        perArgument.resize(block->getNumArguments(), -1);
        perArgument[index + 1] = position;
      }
    }
  }
  for (auto &[terminator, edgePositions] : positions)
    terminator->setAttr(LLVMDialect::getPhiPositionsAttrName(),
                        builder.getDenseI32ArrayAttr(edgePositions));
  for (auto &[terminator, perSuccessor] : argPositions) {
    SmallVector<Attribute> entries;
    for (SmallVector<int32_t> &perArgument : perSuccessor)
      entries.push_back(
          perArgument.empty()
              ? Attribute(builder.getUnitAttr())
              : Attribute(builder.getDenseI32ArrayAttr(perArgument)));
    terminator->setAttr(LLVMDialect::getPhiArgPositionsAttrName(),
                        builder.getArrayAttr(entries));
  }
}

LogicalResult ModuleImport::convertIntrinsic(llvm::CallInst *inst) {
  Block *block = builder.getInsertionBlock();
  Block::iterator end = builder.getInsertionPoint();
  bool atStart = end == block->begin();
  Block::iterator before = atStart ? end : std::prev(end);
  if (succeeded(iface.convertIntrinsic(builder, inst, *this))) {
    // The op the call became is the last one the conversion inserted.
    Block::iterator first = atStart ? block->begin() : std::next(before);
    if (first != builder.getInsertionPoint() &&
        (inst->getAttributes().hasFnAttrs() ||
         inst->getAttributes().hasRetAttrs() ||
         llvm::any_of(llvm::seq(inst->arg_size()), [&](unsigned i) {
           return inst->getAttributes().hasParamAttrs(i);
         }))) {
      Operation *op = &*std::prev(builder.getInsertionPoint());
      // `llvm.call_intrinsic` keeps the attributes itself.
      if (isa_and_present<LLVMDialect>(op->getDialect()) &&
          !isa<CallIntrinsicOp>(op))
        setIntrinsicCallAttrs(inst, op);
    }
    return success();
  }

  Location loc = translateLoc(inst->getDebugLoc());
  return emitError(loc) << "unhandled intrinsic: " << renderValue(*inst);
}

ArrayAttr
ModuleImport::convertAsmInlineOperandAttrs(const llvm::CallBase &llvmCall) {
  // One dictionary per call argument: the parameter attributes `llvm.call`
  // keeps in `arg_attrs`, with an indirect operand's element type under the
  // op's own `elementtype` key rather than as `llvm.elementtype`.
  SmallVector<mlir::Attribute> opAttrs;
  bool hasAttrs = false;
  llvm::AttributeList attrs = llvmCall.getAttributes();
  StringAttr llvmElementType =
      builder.getStringAttr(LLVMDialect::getElementTypeAttrName());
  for (unsigned argIdx = 0, e = llvmCall.arg_size(); argIdx < e; ++argIdx) {
    NamedAttrList dict(convertArgOrResultAttrSet(attrs.getParamAttrs(argIdx)));
    if (Attribute elementType = dict.erase(llvmElementType))
      dict.set(InlineAsmOp::getElementTypeAttrName(), elementType);
    hasAttrs |= !dict.empty();
    opAttrs.push_back(dict.getDictionary(builder.getContext()));
  }

  // Avoid emitting an array where all entries are empty dictionaries.
  return hasAttrs ? ArrayAttr::get(mlirModule->getContext(), opAttrs) : nullptr;
}

LogicalResult ModuleImport::convertInstruction(llvm::Instruction *inst) {
  // Convert all instructions that do not provide an MLIR builder.
  Location loc = translateLoc(inst->getDebugLoc());
  if (inst->getOpcode() == llvm::Instruction::Br) {
    auto *brInst = cast<llvm::BranchInst>(inst);

    SmallVector<Block *> succBlocks;
    SmallVector<SmallVector<Value>> succBlockArgs;
    for (auto i : llvm::seq<unsigned>(0, brInst->getNumSuccessors())) {
      llvm::BasicBlock *succ = brInst->getSuccessor(i);
      SmallVector<Value> blockArgs;
      if (failed(convertBranchArgs(brInst, succ, blockArgs)))
        return failure();
      succBlocks.push_back(lookupBlock(succ));
      succBlockArgs.push_back(blockArgs);
    }

    if (!brInst->isConditional()) {
      auto brOp = LLVM::BrOp::create(builder, loc, succBlockArgs.front(),
                                     succBlocks.front());
      mapNoResultOp(inst, brOp);
      return success();
    }
    FailureOr<Value> condition = convertValue(brInst->getCondition());
    if (failed(condition))
      return failure();
    auto condBrOp = LLVM::CondBrOp::create(
        builder, loc, *condition, succBlocks.front(), succBlockArgs.front(),
        succBlocks.back(), succBlockArgs.back());
    mapNoResultOp(inst, condBrOp);
    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::Switch) {
    auto *swInst = cast<llvm::SwitchInst>(inst);
    // Process the condition value.
    FailureOr<Value> condition = convertValue(swInst->getCondition());
    if (failed(condition))
      return failure();
    SmallVector<Value> defaultBlockArgs;
    // Process the default case.
    llvm::BasicBlock *defaultBB = swInst->getDefaultDest();
    if (failed(convertBranchArgs(swInst, defaultBB, defaultBlockArgs)))
      return failure();

    // Process the cases.
    unsigned numCases = swInst->getNumCases();
    SmallVector<SmallVector<Value>> caseOperands(numCases);
    SmallVector<ValueRange> caseOperandRefs(numCases);
    SmallVector<APInt> caseValues(numCases);
    SmallVector<Block *> caseBlocks(numCases);
    for (const auto &it : llvm::enumerate(swInst->cases())) {
      const llvm::SwitchInst::CaseHandle &caseHandle = it.value();
      llvm::BasicBlock *succBB = caseHandle.getCaseSuccessor();
      if (failed(convertBranchArgs(swInst, succBB, caseOperands[it.index()])))
        return failure();
      caseOperandRefs[it.index()] = caseOperands[it.index()];
      caseValues[it.index()] = caseHandle.getCaseValue()->getValue();
      caseBlocks[it.index()] = lookupBlock(succBB);
    }

    auto switchOp = SwitchOp::create(builder, loc, *condition,
                                     lookupBlock(defaultBB), defaultBlockArgs,
                                     caseValues, caseBlocks, caseOperandRefs);
    mapNoResultOp(inst, switchOp);
    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::PHI) {
    Type type = convertType(inst->getType());
    Location loc = translateLoc(inst->getDebugLoc());
    // A phi becomes a block argument, and a block argument has nowhere to
    // carry the fast-math flags a phi can have -- `Block` has no attribute
    // dictionary, and `arg_attrs` only reaches a function's entry block. So
    // `phi fast float` comes back as a plain `phi float` and the licence to
    // reassociate is gone.
    //
    // TODO: no carrier exists -- `Block` has no attribute API and
    // `BlockArgument` carries only a `Location`. Reported until then rather
    // than dropped silently.
    //
    // Flag first, as at the other warning sites in this file: `renderValue`
    // is the expensive part and it sits inside.
    if (emitExpensiveWarnings) {
      auto *fpOp = dyn_cast<llvm::FPMathOperator>(inst);
      if (fpOp && fpOp->getFastMathFlags().any())
        emitWarning(loc)
            << "dropped fast-math flags: a phi becomes a block argument, "
               "which cannot carry them: "
            << renderValue(*inst);
    }
    mapValue(inst, builder.getInsertionBlock()->addArgument(type, loc));
    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::Call) {
    auto *callInst = cast<llvm::CallInst>(inst);
    llvm::Value *calledOperand = callInst->getCalledOperand();

    FailureOr<SmallVector<Value>> operands =
        convertCallOperands(callInst, /*allowInlineAsm=*/true);
    if (failed(operands))
      return failure();

    auto callOp = [&]() -> FailureOr<Operation *> {
      if (auto *asmI = dyn_cast<llvm::InlineAsm>(calledOperand)) {
        Type resultTy = convertType(callInst->getType());
        if (!resultTy)
          return failure();
        ArrayAttr operandAttrs = convertAsmInlineOperandAttrs(*callInst);
        // `srcloc` and the alias attributes are filled in later from the
        // instruction's metadata.
        auto asmOp = builder.create<InlineAsmOp>(
            loc, resultTy, *operands, asmI->getAsmString(),
            asmI->getConstraintString(), asmI->hasSideEffects(),
            asmI->isAlignStack(),
            convertTailCallKindFromLLVM(callInst->getTailCallKind()),
            AsmDialectAttr::get(mlirModule.getContext(),
                                convertAsmDialectFromLLVM(asmI->getDialect())),
            operandAttrs);
        if (failed(convertInlineAsmAttributes(callInst, asmOp)))
          return failure();
        return asmOp.getOperation();
      }
      bool isIncompatibleCall;
      FailureOr<LLVMFunctionType> funcTy =
          convertFunctionType(callInst, isIncompatibleCall);
      if (failed(funcTy))
        return failure();

      FlatSymbolRefAttr callee = nullptr;
      if (isIncompatibleCall) {
        // Use an indirect call (in order to represent valid and verifiable LLVM
        // IR). Build the indirect call by passing an empty `callee` operand and
        // insert into `operands` to include the indirect call target.
        // The callee's address is a constant, made where the function's
        // constants are, once for all its uses (as LLVM has one function).
        if (importCalleeAddressesAsConstants) {
          FailureOr<Value> indirectCallVal =
              convertValue(callInst->getCalledOperand());
          if (failed(indirectCallVal))
            return failure();
          operands->insert(operands->begin(), *indirectCallVal);
        } else {
          FlatSymbolRefAttr calleeSym = convertCalleeName(callInst);
          Value indirectCallVal = LLVM::AddressOfOp::create(
              builder, loc, LLVM::LLVMPointerType::get(context), calleeSym);
          operands->insert(operands->begin(), indirectCallVal);
        }
      } else {
        // Regular direct call using callee name.
        callee = convertCalleeName(callInst);
      }
      CallOp callOp = CallOp::create(builder, loc, *funcTy, callee, *operands);
      if (callInst->hasOperandBundles()) {
        FailureOr<OperandBundles> bundles = convertOperandBundles(callInst);
        if (failed(bundles))
          return failure();
        callOp.getOpBundleOperandsMutable().join().assign(bundles->operands);
        callOp.setOpBundleSizesAttr(bundles->sizes);
        callOp.setOpBundleTagsAttr(bundles->tags);
      }

      if (failed(convertCallAttributes(callInst, callOp)))
        return failure();

      // An incompatible call keeps its attributes too: they index the call's
      // own arguments, which the indirect call takes unchanged.
      convertArgAndResultAttrs(callInst, callOp);
      return callOp.getOperation();
    }();

    if (failed(callOp))
      return failure();

    if (!callInst->getType()->isVoidTy())
      mapValue(inst, (*callOp)->getResult(0));
    else
      mapNoResultOp(inst, *callOp);
    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::LandingPad) {
    auto *lpInst = cast<llvm::LandingPadInst>(inst);

    SmallVector<Value> operands;
    operands.reserve(lpInst->getNumClauses());
    for (auto i : llvm::seq<unsigned>(0, lpInst->getNumClauses())) {
      FailureOr<Value> operand = convertValue(lpInst->getClause(i));
      if (failed(operand))
        return failure();
      operands.push_back(*operand);
    }

    Type type = convertType(lpInst->getType());
    auto lpOp =
        LandingpadOp::create(builder, loc, type, lpInst->isCleanup(), operands);
    mapValue(inst, lpOp);
    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::Invoke) {
    auto *invokeInst = cast<llvm::InvokeInst>(inst);

    if (invokeInst->isInlineAsm())
      return emitError(loc) << "invoke of inline assembly is not supported";

    FailureOr<SmallVector<Value>> operands = convertCallOperands(invokeInst);
    if (failed(operands))
      return failure();

    // Check whether the invoke result is an argument to the normal destination
    // block.
    bool invokeResultUsedInPhi = llvm::any_of(
        invokeInst->getNormalDest()->phis(), [&](const llvm::PHINode &phi) {
          return phi.getIncomingValueForBlock(invokeInst->getParent()) ==
                 invokeInst;
        });

    Block *normalDest = lookupBlock(invokeInst->getNormalDest());
    Block *directNormalDest = normalDest;
    if (invokeResultUsedInPhi) {
      // The invoke result cannot be an argument to the normal destination
      // block, as that would imply using the invoke operation result in its
      // definition, so we need to create a dummy block to serve as an
      // intermediate destination.
      OpBuilder::InsertionGuard g(builder);
      directNormalDest = builder.createBlock(normalDest);
    }

    SmallVector<Value> unwindArgs;
    if (failed(convertBranchArgs(invokeInst, invokeInst->getUnwindDest(),
                                 unwindArgs)))
      return failure();

    bool isIncompatibleInvoke;
    FailureOr<LLVMFunctionType> funcTy =
        convertFunctionType(invokeInst, isIncompatibleInvoke);
    if (failed(funcTy))
      return failure();

    FlatSymbolRefAttr calleeName = nullptr;
    if (isIncompatibleInvoke) {
      // Use an indirect invoke (in order to represent valid and verifiable LLVM
      // IR). Build the indirect invoke by passing an empty `callee` operand and
      // insert into `operands` to include the indirect invoke target.
      // The callee's address is a constant, made where the function's
      // constants are, once for all its uses (as LLVM has one function).
      if (importCalleeAddressesAsConstants) {
        FailureOr<Value> indirectInvokeVal =
            convertValue(invokeInst->getCalledOperand());
        if (failed(indirectInvokeVal))
          return failure();
        operands->insert(operands->begin(), *indirectInvokeVal);
      } else {
        FlatSymbolRefAttr calleeSym = convertCalleeName(invokeInst);
        Value indirectInvokeVal = LLVM::AddressOfOp::create(
            builder, loc, LLVM::LLVMPointerType::get(context), calleeSym);
        operands->insert(operands->begin(), indirectInvokeVal);
      }
    } else {
      // Regular direct invoke using callee name.
      calleeName = convertCalleeName(invokeInst);
    }
    // Create the invoke operation. Normal destination block arguments will be
    // added later on to handle the case in which the operation result is
    // included in this list.
    auto invokeOp = InvokeOp::create(
        builder, loc, *funcTy, calleeName, *operands, directNormalDest,
        ValueRange(), lookupBlock(invokeInst->getUnwindDest()), unwindArgs);

    if (invokeInst->hasOperandBundles()) {
      FailureOr<OperandBundles> bundles = convertOperandBundles(invokeInst);
      if (failed(bundles))
        return failure();
      invokeOp.getOpBundleOperandsMutable().join().assign(bundles->operands);
      invokeOp.setOpBundleSizesAttr(bundles->sizes);
      invokeOp.setOpBundleTagsAttr(bundles->tags);
    }

    if (failed(convertInvokeAttributes(invokeInst, invokeOp)))
      return failure();

    // An incompatible invoke keeps its attributes, as a call does.
    convertArgAndResultAttrs(invokeInst, invokeOp);

    if (!invokeInst->getType()->isVoidTy())
      mapValue(inst, invokeOp.getResults().front());
    else
      mapNoResultOp(inst, invokeOp);

    SmallVector<Value> normalArgs;
    if (failed(convertBranchArgs(invokeInst, invokeInst->getNormalDest(),
                                 normalArgs)))
      return failure();

    if (invokeResultUsedInPhi) {
      // The dummy normal dest block will just host an unconditional branch
      // instruction to the normal destination block passing the required block
      // arguments (including the invoke operation's result).
      OpBuilder::InsertionGuard g(builder);
      builder.setInsertionPointToStart(directNormalDest);
      auto forward = LLVM::BrOp::create(builder, loc, normalArgs, normalDest);
      // Tag the branch so an exporter can restore the invoke's direct edge:
      // the extra block changes the CFG an IRPGO hash is computed over.
      forward->setDiscardableAttr("llvm_forwarding_branch",
                                  builder.getUnitAttr());
    } else {
      // If the invoke operation's result is not a block argument to the normal
      // destination block, just add the block arguments as usual.
      assert(llvm::none_of(
                 normalArgs,
                 [&](Value val) { return val.getDefiningOp() == invokeOp; }) &&
             "An llvm.invoke operation cannot pass its result as a block "
             "argument.");
      invokeOp.getNormalDestOperandsMutable().append(normalArgs);
    }

    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::CallBr) {
    auto *callBrInst = cast<llvm::CallBrInst>(inst);
    auto *asmI = dyn_cast<llvm::InlineAsm>(callBrInst->getCalledOperand());
    if (!asmI)
      return emitError(loc) << "callbr of a callee other than inline assembly "
                               "is not supported";

    FailureOr<SmallVector<Value>> operands =
        convertCallOperands(callBrInst, /*allowInlineAsm=*/true);
    if (failed(operands))
      return failure();
    SmallVector<Type> resultTypes;
    if (!callBrInst->getType()->isVoidTy()) {
      Type resultType = convertType(callBrInst->getType());
      if (!resultType)
        return failure();
      resultTypes.push_back(resultType);
    }

    // A successor whose phis take the callbr's result is reached through a
    // forwarding block, as for an invoke: an op cannot pass its own result to
    // a successor. Every other successor takes its arguments directly; those
    // cannot name the result, which is defined last in the block.
    llvm::BasicBlock *parent = callBrInst->getParent();
    auto takesResult = [&](llvm::BasicBlock *succ) {
      return llvm::any_of(succ->phis(), [&](const llvm::PHINode &phi) {
        return phi.getIncomingValueForBlock(parent) == callBrInst;
      });
    };
    SmallVector<Block *> dests;
    SmallVector<SmallVector<Value>> destArgs;
    SmallVector<std::pair<Block *, llvm::BasicBlock *>> forwards;
    for (unsigned i = 0, e = callBrInst->getNumSuccessors(); i < e; ++i) {
      llvm::BasicBlock *succ = callBrInst->getSuccessor(i);
      Block *dest = lookupBlock(succ);
      SmallVector<Value> args;
      if (takesResult(succ)) {
        OpBuilder::InsertionGuard g(builder);
        Block *forward = builder.createBlock(dest);
        forwards.emplace_back(forward, succ);
        dest = forward;
      } else if (failed(convertBranchArgs(callBrInst, succ, args))) {
        return failure();
      }
      dests.push_back(dest);
      destArgs.push_back(std::move(args));
    }
    SmallVector<ValueRange> indirectArgs =
        llvm::to_vector_of<ValueRange>(llvm::drop_begin(destArgs));
    auto callBrOp = builder.create<CallBrOp>(
        loc, resultTypes, *operands, asmI->getAsmString(),
        asmI->getConstraintString(), asmI->hasSideEffects(),
        asmI->isAlignStack(),
        AsmDialectAttr::get(mlirModule.getContext(),
                            convertAsmDialectFromLLVM(asmI->getDialect())),
        convertAsmInlineOperandAttrs(*callBrInst), dests.front(),
        destArgs.front(), ArrayRef<Block *>(dests).drop_front(), indirectArgs);
    if (failed(convertCallBrAttributes(callBrInst, callBrOp)))
      return failure();
    if (resultTypes.empty())
      mapNoResultOp(inst, callBrOp);
    else
      mapValue(inst, callBrOp.getRes());

    for (auto [forward, succ] : forwards) {
      SmallVector<Value> args;
      if (failed(convertBranchArgs(callBrInst, succ, args)))
        return failure();
      OpBuilder::InsertionGuard g(builder);
      builder.setInsertionPointToStart(forward);
      auto branch = builder.create<LLVM::BrOp>(loc, args, lookupBlock(succ));
      // Tagged like the invoke's forwarding branch, so an exporter can
      // restore the direct edge.
      branch->setDiscardableAttr("llvm_forwarding_branch",
                                 builder.getUnitAttr());
    }
    return success();
  }
  if (inst->getOpcode() == llvm::Instruction::GetElementPtr) {
    auto *gepInst = cast<llvm::GetElementPtrInst>(inst);
    Type sourceElementType = convertType(gepInst->getSourceElementType());
    FailureOr<Value> basePtr = convertValue(gepInst->getOperand(0));
    if (failed(basePtr))
      return failure();

    // Treat every indices as dynamic since GEPOp::build will refine those
    // indices into static attributes later. One small downside of this
    // approach is that many unused `llvm.mlir.constant` would be emitted
    // at first place.
    SmallVector<GEPArg> indices;
    for (llvm::Value *operand : llvm::drop_begin(gepInst->operand_values())) {
      FailureOr<Value> index = convertValue(operand);
      if (failed(index))
        return failure();
      indices.push_back(*index);
    }

    Type type = convertType(inst->getType());
    auto gepOp = GEPOp::create(
        builder, loc, type, sourceElementType, *basePtr, indices,
        static_cast<GEPNoWrapFlags>(gepInst->getNoWrapFlags().getRaw()));
    mapValue(inst, gepOp);
    return success();
  }

  if (inst->getOpcode() == llvm::Instruction::IndirectBr) {
    auto *indBrInst = cast<llvm::IndirectBrInst>(inst);

    FailureOr<Value> basePtr = convertValue(indBrInst->getAddress());
    if (failed(basePtr))
      return failure();

    SmallVector<Block *> succBlocks;
    SmallVector<SmallVector<Value>> succBlockArgs;
    for (auto i : llvm::seq<unsigned>(0, indBrInst->getNumSuccessors())) {
      llvm::BasicBlock *succ = indBrInst->getSuccessor(i);
      SmallVector<Value> blockArgs;
      if (failed(convertBranchArgs(indBrInst, succ, blockArgs)))
        return failure();
      succBlocks.push_back(lookupBlock(succ));
      succBlockArgs.push_back(blockArgs);
    }
    SmallVector<ValueRange> succBlockArgsRange =
        llvm::to_vector_of<ValueRange>(succBlockArgs);
    Location loc = translateLoc(inst->getDebugLoc());
    auto indBrOp = LLVM::IndirectBrOp::create(builder, loc, *basePtr,
                                              succBlockArgsRange, succBlocks);

    mapNoResultOp(inst, indBrOp);
    return success();
  }

  // Convert all instructions that have an mlirBuilder.
  if (succeeded(convertInstructionImpl(builder, inst, *this, iface)))
    return success();

  return emitError(loc) << "unhandled instruction: " << renderValue(*inst);
}

LogicalResult ModuleImport::processInstruction(llvm::Instruction *inst) {
  // FIXME: Support uses of SubtargetData.
  // FIXME: Add support for call / operand attributes.
  // FIXME: Add support for the cleanupret, catchret, catchswitch, vaarg,
  // catchpad, cleanuppad instructions.

  // Convert LLVM intrinsics calls to MLIR intrinsics.
  //
  // `IntrinsicInst::classof` only asks whether the callee's name starts with
  // `llvm.` -- that is all `Function::isIntrinsic` checks. A call to an
  // `llvm.`-prefixed function that is *not* a known intrinsic therefore lands
  // here with `not_intrinsic` as its ID, which `LLVMImportInterface` asserts
  // on. Such a function is an ordinary declaration as far as the dialect is
  // concerned, so route it down the ordinary call path.
  if (auto *intrinsic = dyn_cast<llvm::IntrinsicInst>(inst);
      intrinsic &&
      intrinsic->getIntrinsicID() != llvm::Intrinsic::not_intrinsic)
    return convertIntrinsic(intrinsic);

  // Process debug records attached to this instruction. Debug variable records
  // are stored for later processing after all SSA values are converted, while
  // debug label records can be converted immediately.
  if (inst->DebugMarker) {
    for (llvm::DbgRecord &dbgRecord : inst->DebugMarker->getDbgRecordRange()) {
      // Store debug variable records for later processing.
      if (auto *dbgVariableRecord =
              dyn_cast<llvm::DbgVariableRecord>(&dbgRecord)) {
        addDebugRecord(dbgVariableRecord);
        continue;
      }
      Location loc = translateLoc(dbgRecord.getDebugLoc());
      auto emitUnsupportedWarning = [&]() -> LogicalResult {
        if (!emitExpensiveWarnings)
          return success();
        std::string options;
        llvm::raw_string_ostream optionsStream(options);
        dbgRecord.print(optionsStream);
        emitWarning(loc) << "unhandled debug record " << optionsStream.str();
        return success();
      };
      // Convert the debug label records in-place.
      if (auto *dbgLabelRecord = dyn_cast<llvm::DbgLabelRecord>(&dbgRecord)) {
        DILabelAttr labelAttr =
            debugImporter->translate(dbgLabelRecord->getLabel());
        if (!labelAttr)
          return emitUnsupportedWarning();
        LLVM::DbgLabelOp::create(builder, loc, labelAttr);
        continue;
      }
      // Warn if an unsupported debug record is encountered.
      return emitUnsupportedWarning();
    }
  }

  // Convert all remaining LLVM instructions to MLIR operations.
  return convertInstruction(inst);
}

FlatSymbolRefAttr ModuleImport::getPersonalityAsAttr(llvm::Function *f) {
  if (!f->hasPersonalityFn())
    return nullptr;

  llvm::Constant *pf = f->getPersonalityFn();

  // If it directly has a name, we can use it.
  if (pf->hasName())
    return SymbolRefAttr::get(builder.getContext(), pf->getName());

  // Handle no_cfi wrapper (used by CFI to get the real address instead of
  // the jump table entry).
  if (auto *noCFI = dyn_cast<llvm::NoCFIValue>(pf)) {
    llvm::GlobalValue *gv = noCFI->getGlobalValue();
    return SymbolRefAttr::get(builder.getContext(), gv->getName());
  }

  // If it doesn't have a name, currently, only function pointers that are
  // bitcast to i8* are parsed.
  if (auto *ce = dyn_cast<llvm::ConstantExpr>(pf)) {
    if (ce->getOpcode() == llvm::Instruction::BitCast &&
        ce->getType() == llvm::PointerType::getUnqual(f->getContext())) {
      if (auto *func = dyn_cast<llvm::Function>(ce->getOperand(0)))
        return SymbolRefAttr::get(builder.getContext(), func->getName());
    }
  }

  // General fallback: try stripping pointer casts to find a named value.
  if (llvm::Value *stripped = pf->stripPointerCasts())
    if (stripped->hasName())
      return SymbolRefAttr::get(builder.getContext(), stripped->getName());

  // Handle CFI jump table GEP expressions by finding an alias with the same
  // aliasee (LLVM uniquifies constant expressions, so pointer comparison
  // works).
  for (const llvm::GlobalAlias &alias : f->getParent()->aliases()) {
    if (alias.getAliasee() == pf)
      return SymbolRefAttr::get(builder.getContext(), alias.getName());
  }

  return FlatSymbolRefAttr();
}

static void processMemoryEffects(llvm::Function *func, LLVMFuncOp funcOp) {
  llvm::MemoryEffects memEffects = func->getMemoryEffects();

  auto othermem = convertModRefInfoFromLLVM(
      memEffects.getModRef(llvm::MemoryEffects::Location::Other));
  auto argMem = convertModRefInfoFromLLVM(
      memEffects.getModRef(llvm::MemoryEffects::Location::ArgMem));
  auto inaccessibleMem = convertModRefInfoFromLLVM(
      memEffects.getModRef(llvm::MemoryEffects::Location::InaccessibleMem));
  auto errnoMem = convertModRefInfoFromLLVM(
      memEffects.getModRef(llvm::MemoryEffects::Location::ErrnoMem));
  auto targetMem0 = convertModRefInfoFromLLVM(
      memEffects.getModRef(llvm::MemoryEffects::Location::TargetMem0));
  auto targetMem1 = convertModRefInfoFromLLVM(
      memEffects.getModRef(llvm::MemoryEffects::Location::TargetMem1));
  auto memAttr =
      MemoryEffectsAttr::get(funcOp.getContext(), othermem, argMem,
                             inaccessibleMem, errnoMem, targetMem0, targetMem1);
  // Only set the attr when it does not match the default value.
  if (memAttr.isReadWrite())
    return;
  funcOp.setMemoryEffectsAttr(memAttr);
}

// List of LLVM IR attributes that map to an explicit attribute on the MLIR
// LLVMFuncOp.
static constexpr std::array kExplicitLLVMFuncOpAttributes{
    StringLiteral("aarch64_in_za"),
    StringLiteral("aarch64_inout_za"),
    StringLiteral("aarch64_new_za"),
    StringLiteral("aarch64_out_za"),
    StringLiteral("aarch64_preserves_za"),
    StringLiteral("aarch64_pstate_sm_body"),
    StringLiteral("aarch64_pstate_sm_compatible"),
    StringLiteral("aarch64_pstate_sm_enabled"),
    StringLiteral("alwaysinline"),
    StringLiteral("convergent"),
    StringLiteral("denormal-fp-math"),
    StringLiteral("denormal-fp-math-f32"),
    StringLiteral("fp-contract"),
    StringLiteral("frame-pointer"),
    StringLiteral("inlinehint"),
    StringLiteral("instrument-function-entry"),
    StringLiteral("instrument-function-exit"),
    StringLiteral("memory"),
    StringLiteral("no-infs-fp-math"),
    StringLiteral("no-nans-fp-math"),
    StringLiteral("no-signed-zeros-fp-math"),
    StringLiteral("noinline"),
    StringLiteral("nounwind"),
    StringLiteral("optnone"),
    StringLiteral("target-features"),
    StringLiteral("tune-cpu"),
    StringLiteral("uwtable"),
    StringLiteral("vscale_range"),
    StringLiteral("willreturn"),
};

/// Anything the function import calls explicit has a typed slot on
/// `llvm.func`, so the matching call-site slot must exist too -- otherwise the
/// same LLVM attribute is structured on one carrier and a string in a bag on
/// the other. Checked rather than remembered: adding a slot to `llvm.func`
/// without adding it to the call is a build failure, not a slow divergence.
static_assert(
    [] {
      // Character-wise: `StringRef::operator==` is not constexpr here.
      auto same = [](StringLiteral a, StringLiteral b) {
        if (a.size() != b.size())
          return false;
        for (size_t i = 0, e = a.size(); i != e; ++i)
          if (a.data()[i] != b.data()[i])
            return false;
        return true;
      };
      for (StringLiteral explicitName : kExplicitLLVMFuncOpAttributes) {
        bool modelled = false;
        for (StringLiteral callSiteName :
             LLVMDialect::kModelledCallSiteAttrNames)
          modelled = modelled || same(callSiteName, explicitName);
        if (!modelled)
          return false;
      }
      return true;
    }(),
    "every attribute explicit on llvm.func needs a call-site slot too; see "
    "LLVMDialect::getModelledCallSiteAttrNames");

/// Converts LLVM attributes from `func` into MLIR attributes and adds them
/// to `funcOp` as passthrough attributes, skipping those listed in
/// `kExplicitLLVMFuncAttributes`.
static void processPassthroughAttrs(llvm::Function *func, LLVMFuncOp funcOp) {
  llvm::AttributeSet funcAttrs = func->getAttributes().getAttributes(
      llvm::AttributeList::AttrIndex::FunctionIndex);
  ArrayAttr passthroughAttr =
      convertLLVMAttributesToMLIR(funcOp.getLoc(), funcOp.getContext(),
                                  funcAttrs, kExplicitLLVMFuncOpAttributes);
  if (!passthroughAttr.empty())
    funcOp.setPassthroughAttr(passthroughAttr);
}

void ModuleImport::processFunctionAttributes(llvm::Function *func,
                                             LLVMFuncOp funcOp) {
  processMemoryEffects(func, funcOp);
  processPassthroughAttrs(func, funcOp);

  if (func->hasFnAttribute(llvm::Attribute::NoInline))
    funcOp.setNoInline(true);
  if (func->hasFnAttribute(llvm::Attribute::AlwaysInline))
    funcOp.setAlwaysInline(true);
  if (func->hasFnAttribute(llvm::Attribute::InlineHint))
    funcOp.setInlineHint(true);
  if (func->hasFnAttribute(llvm::Attribute::OptimizeNone))
    funcOp.setOptimizeNone(true);
  if (func->hasFnAttribute(llvm::Attribute::Convergent))
    funcOp.setConvergent(true);
  if (func->hasFnAttribute(llvm::Attribute::NoUnwind))
    funcOp.setNoUnwind(true);
  if (func->hasFnAttribute(llvm::Attribute::WillReturn))
    funcOp.setWillReturn(true);

  if (func->hasFnAttribute("aarch64_pstate_sm_enabled"))
    funcOp.setArmStreaming(true);
  else if (func->hasFnAttribute("aarch64_pstate_sm_body"))
    funcOp.setArmLocallyStreaming(true);
  else if (func->hasFnAttribute("aarch64_pstate_sm_compatible"))
    funcOp.setArmStreamingCompatible(true);

  if (func->hasFnAttribute("aarch64_new_za"))
    funcOp.setArmNewZa(true);
  else if (func->hasFnAttribute("aarch64_in_za"))
    funcOp.setArmInZa(true);
  else if (func->hasFnAttribute("aarch64_out_za"))
    funcOp.setArmOutZa(true);
  else if (func->hasFnAttribute("aarch64_inout_za"))
    funcOp.setArmInoutZa(true);
  else if (func->hasFnAttribute("aarch64_preserves_za"))
    funcOp.setArmPreservesZa(true);

  llvm::Attribute attr = func->getFnAttribute(llvm::Attribute::VScaleRange);
  if (attr.isValid()) {
    MLIRContext *context = funcOp.getContext();
    auto intTy = IntegerType::get(context, 32);
    funcOp.setVscaleRangeAttr(LLVM::VScaleRangeAttr::get(
        context, IntegerAttr::get(intTy, attr.getVScaleRangeMin()),
        IntegerAttr::get(intTy, attr.getVScaleRangeMax().value_or(0))));
  }

  // Process frame-pointer attribute.
  if (func->hasFnAttribute("frame-pointer")) {
    StringRef stringRefFramePointerKind =
        func->getFnAttribute("frame-pointer").getValueAsString();
    funcOp.setFramePointerAttr(LLVM::FramePointerKindAttr::get(
        funcOp.getContext(), LLVM::framePointerKind::symbolizeFramePointerKind(
                                 stringRefFramePointerKind)
                                 .value()));
  }

  if (llvm::Attribute attr = func->getFnAttribute("target-cpu");
      attr.isStringAttribute())
    funcOp.setTargetCpuAttr(StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("tune-cpu");
      attr.isStringAttribute())
    funcOp.setTuneCpuAttr(StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("target-features");
      attr.isStringAttribute())
    funcOp.setTargetFeaturesAttr(
        LLVM::TargetFeaturesAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("reciprocal-estimates");
      attr.isStringAttribute())
    funcOp.setReciprocalEstimatesAttr(
        StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("prefer-vector-width");
      attr.isStringAttribute())
    funcOp.setPreferVectorWidth(attr.getValueAsString());

  if (llvm::Attribute attr = func->getFnAttribute("no-infs-fp-math");
      attr.isStringAttribute())
    funcOp.setNoInfsFpMath(attr.getValueAsBool());

  if (llvm::Attribute attr = func->getFnAttribute("no-nans-fp-math");
      attr.isStringAttribute())
    funcOp.setNoNansFpMath(attr.getValueAsBool());

  if (llvm::Attribute attr = func->getFnAttribute("instrument-function-entry");
      attr.isStringAttribute())
    funcOp.setInstrumentFunctionEntry(
        StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("instrument-function-exit");
      attr.isStringAttribute())
    funcOp.setInstrumentFunctionExit(
        StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("no-signed-zeros-fp-math");
      attr.isStringAttribute())
    funcOp.setNoSignedZerosFpMath(attr.getValueAsBool());

  if (llvm::Attribute attr = func->getFnAttribute("denormal-fp-math");
      attr.isStringAttribute())
    funcOp.setDenormalFpMathAttr(
        StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("denormal-fp-math-f32");
      attr.isStringAttribute())
    funcOp.setDenormalFpMathF32Attr(
        StringAttr::get(context, attr.getValueAsString()));

  if (llvm::Attribute attr = func->getFnAttribute("fp-contract");
      attr.isStringAttribute())
    funcOp.setFpContractAttr(StringAttr::get(context, attr.getValueAsString()));

  if (func->hasUWTable()) {
    ::llvm::UWTableKind uwtableKind = func->getUWTableKind();
    funcOp.setUwtableKindAttr(LLVM::UWTableKindAttr::get(
        funcOp.getContext(), convertUWTableKindFromLLVM(uwtableKind)));
  }
}

DictionaryAttr
ModuleImport::convertArgOrResultAttrSet(llvm::AttributeSet llvmAttrSet) {
  SmallVector<NamedAttribute> paramAttrs;
  for (auto [llvmKind, mlirName] : getAttrKindToNameMapping()) {
    auto llvmAttr = llvmAttrSet.getAttribute(llvmKind);
    // Skip attributes that are not attached.
    if (!llvmAttr.isValid())
      continue;

    // `captures(none)` becomes the `nocapture` unit attribute. Any other
    // capture info, such as `captures(ret: address, provenance)` on a parameter
    // the function returns, becomes `llvm.captures` holding `CaptureInfo`'s
    // integer encoding, the one bitcode uses.
    if (llvmAttr.hasKindAsEnum() &&
        llvmAttr.getKindAsEnum() == llvm::Attribute::Captures) {
      llvm::CaptureInfo captureInfo = llvmAttr.getCaptureInfo();
      bool capturesNothing = llvm::capturesNothing(captureInfo);
      if (mlirName == LLVMDialect::getNoCaptureAttrName() && capturesNothing)
        paramAttrs.push_back(
            builder.getNamedAttr(mlirName, builder.getUnitAttr()));
      else if (mlirName == LLVMDialect::getCapturesAttrName() &&
               !capturesNothing)
        paramAttrs.push_back(builder.getNamedAttr(
            mlirName, builder.getI64IntegerAttr(captureInfo.toIntValue())));
      continue;
    }

    Attribute mlirAttr;
    if (llvmAttr.isTypeAttribute())
      mlirAttr = TypeAttr::get(convertType(llvmAttr.getValueAsType()));
    else if (llvmAttr.isIntAttribute())
      mlirAttr = builder.getI64IntegerAttr(llvmAttr.getValueAsInt());
    else if (llvmAttr.isEnumAttribute())
      mlirAttr = builder.getUnitAttr();
    else if (llvmAttr.isConstantRangeAttribute()) {
      const llvm::ConstantRange &value = llvmAttr.getValueAsConstantRange();
      mlirAttr = builder.getAttr<LLVM::ConstantRangeAttr>(value.getLower(),
                                                          value.getUpper());
    } else if (llvmAttr.isConstantRangeListAttribute()) {
      // `initializes` is a list of disjoint ranges rather than a single one, so
      // it becomes an array of the same range attribute the scalar kinds use.
      SmallVector<Attribute> ranges;
      for (const llvm::ConstantRange &range :
           llvmAttr.getValueAsConstantRangeList())
        ranges.push_back(builder.getAttr<LLVM::ConstantRangeAttr>(
            range.getLower(), range.getUpper()));
      mlirAttr = builder.getArrayAttr(ranges);
    } else {
      llvm_unreachable("unexpected parameter attribute kind");
    }
    paramAttrs.push_back(builder.getNamedAttr(mlirName, mlirAttr));
  }

  return builder.getDictionaryAttr(paramAttrs);
}

void ModuleImport::convertArgAndResultAttrs(llvm::Function *func,
                                            LLVMFuncOp funcOp) {
  auto llvmAttrs = func->getAttributes();
  for (size_t i = 0, e = funcOp.getNumArguments(); i < e; ++i) {
    llvm::AttributeSet llvmArgAttrs = llvmAttrs.getParamAttrs(i);
    funcOp.setArgAttrs(i, convertArgOrResultAttrSet(llvmArgAttrs));
  }
  // Convert the result attributes and attach them wrapped in an ArrayAttribute
  // to the funcOp.
  llvm::AttributeSet llvmResAttr = llvmAttrs.getRetAttrs();
  if (!llvmResAttr.hasAttributes())
    return;
  funcOp.setResAttrsAttr(
      builder.getArrayAttr({convertArgOrResultAttrSet(llvmResAttr)}));
}

void ModuleImport::convertArgAndResultAttrs(
    llvm::CallBase *call, ArgAndResultAttrsOpInterface attrsOp,
    ArrayRef<unsigned> immArgPositions) {
  // Compute the set of immediate argument positions.
  llvm::SmallDenseSet<unsigned> immArgPositionsSet(immArgPositions.begin(),
                                                   immArgPositions.end());
  // Convert the argument attributes and filter out immediate arguments.
  llvm::AttributeList llvmAttrs = call->getAttributes();
  SmallVector<llvm::AttributeSet> llvmArgAttrsSet;
  bool anyArgAttrs = false;
  for (size_t i = 0, e = call->arg_size(); i < e; ++i) {
    // Skip immediate arguments.
    if (immArgPositionsSet.contains(i))
      continue;
    llvmArgAttrsSet.emplace_back(llvmAttrs.getParamAttrs(i));
    if (llvmArgAttrsSet.back().hasAttributes())
      anyArgAttrs = true;
  }
  auto getArrayAttr = [&](ArrayRef<DictionaryAttr> dictAttrs) {
    SmallVector<Attribute> attrs;
    for (auto &dict : dictAttrs)
      attrs.push_back(dict ? dict : builder.getDictionaryAttr({}));
    return builder.getArrayAttr(attrs);
  };
  if (anyArgAttrs) {
    SmallVector<DictionaryAttr> argAttrs;
    for (auto &llvmArgAttrs : llvmArgAttrsSet)
      argAttrs.emplace_back(convertArgOrResultAttrSet(llvmArgAttrs));
    attrsOp.setArgAttrsAttr(getArrayAttr(argAttrs));
  }

  // Convert the result attributes.
  llvm::AttributeSet llvmResAttr = llvmAttrs.getRetAttrs();
  if (!llvmResAttr.hasAttributes())
    return;
  DictionaryAttr resAttrs = convertArgOrResultAttrSet(llvmResAttr);
  attrsOp.setResAttrsAttr(getArrayAttr({resAttrs}));
}

/// Reads the call-site function attributes the dialect models with a typed
/// slot. Shared by the call and invoke paths, which take the same set: an
/// invoke is a call with an unwind edge, and LLVM allows the same attributes
/// on both.
template <typename Op>
static void setModelledCallSiteAttrs(llvm::CallBase *inst, Op op) {
  // Query the attributes directly instead of using `inst->getFnAttr(Kind)`, the
  // latter does additional lookup to the parent and inherits, changing the
  // semantics too early.
  const llvm::AttributeList attrs = inst->getAttributes();
  auto has = [&](llvm::Attribute::AttrKind kind) {
    return attrs.getFnAttr(kind).isValid();
  };
  if (has(llvm::Attribute::OptimizeForSize))
    op.setOptSize(true);
  if (has(llvm::Attribute::MinSize))
    op.setMinSize(true);
  if (has(llvm::Attribute::NoReturn))
    op.setNoReturn(true);
  if (has(llvm::Attribute::Cold))
    op.setCold(true);
  if (has(llvm::Attribute::NoMerge))
    op.setNoMerge(true);
  if (has(llvm::Attribute::Builtin))
    op.setBuiltin(true);
  if (has(llvm::Attribute::Convergent))
    op.setConvergent(true);
  if (has(llvm::Attribute::NoUnwind))
    op.setNoUnwind(true);
  if (has(llvm::Attribute::WillReturn))
    op.setWillReturn(true);
  if (has(llvm::Attribute::NoInline))
    op.setNoInline(true);
  if (has(llvm::Attribute::AlwaysInline))
    op.setAlwaysInline(true);
  if (has(llvm::Attribute::InlineHint))
    op.setInlineHint(true);

  // The attributes `llvm.func` already models with a typed slot get the same
  // slot here, with the same name and type, rather than being flattened into
  // `passthrough`. `getModelledCallSiteAttrNames` keeps them out of the bag.
  if (has(llvm::Attribute::OptimizeNone))
    op.setOptimizeNone(true);

  llvm::Attribute vscale = attrs.getFnAttr(llvm::Attribute::VScaleRange);
  if (vscale.isValid()) {
    auto i32 = IntegerType::get(op.getContext(), 32);
    op.setVscaleRangeAttr(VScaleRangeAttr::get(
        op.getContext(), IntegerAttr::get(i32, vscale.getVScaleRangeMin()),
        IntegerAttr::get(i32, vscale.getVScaleRangeMax().value_or(0))));
  }

  llvm::Attribute uwtable = attrs.getFnAttr(llvm::Attribute::UWTable);
  if (uwtable.isValid())
    op.setUwtableKindAttr(UWTableKindAttr::get(
        op.getContext(), convertUWTableKindFromLLVM(
                             llvm::UWTableKind(uwtable.getValueAsInt()))));

  MLIRContext *ctx = op.getContext();
  auto stringAttr = [&](StringRef name) -> llvm::Attribute {
    llvm::Attribute attr = attrs.getFnAttr(name);
    return attr.isStringAttribute() ? attr : llvm::Attribute();
  };

  if (llvm::Attribute attr = stringAttr("frame-pointer"); attr.isValid())
    if (auto kind = framePointerKind::symbolizeFramePointerKind(
            attr.getValueAsString()))
      op.setFramePointerAttr(FramePointerKindAttr::get(ctx, *kind));
  if (llvm::Attribute attr = stringAttr("target-features"); attr.isValid())
    op.setTargetFeaturesAttr(
        TargetFeaturesAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("target-cpu"); attr.isValid())
    op.setTargetCpuAttr(StringAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("tune-cpu"); attr.isValid())
    op.setTuneCpuAttr(StringAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("denormal-fp-math"); attr.isValid())
    op.setDenormalFpMathAttr(StringAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("denormal-fp-math-f32"); attr.isValid())
    op.setDenormalFpMathF32Attr(StringAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("fp-contract"); attr.isValid())
    op.setFpContractAttr(StringAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("instrument-function-entry");
      attr.isValid())
    op.setInstrumentFunctionEntryAttr(
        StringAttr::get(ctx, attr.getValueAsString()));
  if (llvm::Attribute attr = stringAttr("instrument-function-exit");
      attr.isValid())
    op.setInstrumentFunctionExitAttr(
        StringAttr::get(ctx, attr.getValueAsString()));

  // These five are booleans spelled as strings, as they are on a function.
  if (llvm::Attribute attr = stringAttr("unsafe-fp-math"); attr.isValid())
    op.setUnsafeFpMath(attr.getValueAsBool());
  if (llvm::Attribute attr = stringAttr("no-infs-fp-math"); attr.isValid())
    op.setNoInfsFpMath(attr.getValueAsBool());
  if (llvm::Attribute attr = stringAttr("no-nans-fp-math"); attr.isValid())
    op.setNoNansFpMath(attr.getValueAsBool());
  if (llvm::Attribute attr = stringAttr("approx-func-fp-math"); attr.isValid())
    op.setApproxFuncFpMath(attr.getValueAsBool());
  if (llvm::Attribute attr = stringAttr("no-signed-zeros-fp-math");
      attr.isValid())
    op.setNoSignedZerosFpMath(attr.getValueAsBool());

  // The SME family, spelled `arm_*` here and `aarch64_*` in LLVM.
  if (attrs.hasFnAttr("aarch64_pstate_sm_enabled"))
    op.setArmStreaming(true);
  if (attrs.hasFnAttr("aarch64_pstate_sm_body"))
    op.setArmLocallyStreaming(true);
  if (attrs.hasFnAttr("aarch64_pstate_sm_compatible"))
    op.setArmStreamingCompatible(true);
  if (attrs.hasFnAttr("aarch64_new_za"))
    op.setArmNewZa(true);
  if (attrs.hasFnAttr("aarch64_in_za"))
    op.setArmInZa(true);
  if (attrs.hasFnAttr("aarch64_out_za"))
    op.setArmOutZa(true);
  if (attrs.hasFnAttr("aarch64_inout_za"))
    op.setArmInoutZa(true);
  if (attrs.hasFnAttr("aarch64_preserves_za"))
    op.setArmPreservesZa(true);

  // From the attribute list, not `inst->getMemoryEffects()`: that one folds in
  // the callee's own effects -- `ME &= Fn->getMemoryEffects()` -- so a call
  // site carrying no `memory(...)` of its own would come back with one copied
  // from the declaration, and the export would then write it onto the call.
  // That is the same inherited-lookup problem the comment at the top of this
  // helper is about, and the packed attribute is readable directly.
  llvm::MemoryEffects memEffects = attrs.getMemoryEffects();
  auto memAttr = MemoryEffectsAttr::get(
      op.getContext(),
      convertModRefInfoFromLLVM(
          memEffects.getModRef(llvm::MemoryEffects::Location::Other)),
      convertModRefInfoFromLLVM(
          memEffects.getModRef(llvm::MemoryEffects::Location::ArgMem)),
      convertModRefInfoFromLLVM(
          memEffects.getModRef(llvm::MemoryEffects::Location::InaccessibleMem)),
      convertModRefInfoFromLLVM(
          memEffects.getModRef(llvm::MemoryEffects::Location::ErrnoMem)),
      convertModRefInfoFromLLVM(
          memEffects.getModRef(llvm::MemoryEffects::Location::TargetMem0)),
      convertModRefInfoFromLLVM(
          memEffects.getModRef(llvm::MemoryEffects::Location::TargetMem1)));
  // Only set the attribute when it does not match the default value.
  if (!memAttr.isReadWrite())
    op.setMemoryEffectsAttr(memAttr);

  // `allocsize` carries one or two argument indices. The second is optional --
  // `allocsize(0)` and `allocsize(0, 1)` are both legal -- so the attribute
  // holds however many there are rather than padding to a fixed width.
  llvm::Attribute allocSize = attrs.getFnAttr(llvm::Attribute::AllocSize);
  if (allocSize.isValid()) {
    std::pair<unsigned, std::optional<unsigned>> args =
        allocSize.getAllocSizeArgs();
    SmallVector<int32_t, 2> indices{static_cast<int32_t>(args.first)};
    if (args.second)
      indices.push_back(static_cast<int32_t>(*args.second));
    op.setAllocSizeAttr(DenseI32ArrayAttr::get(op->getContext(), indices));
  }
}

/// Collects the call-site function attributes with no typed slot into
/// `passthrough`.
///
/// Everything LLVM allows at the function index of a call that the op does not
/// model: the open-ended string attributes (`"target-cpu"="generic"`,
/// `"no-builtin-memcpy"`, whatever a frontend invents), and the enum and
/// integer ones with no slot -- `nobuiltin`, `returns_twice`, `strictfp`,
/// `alignstack(16)` and the rest of a list roughly fifty long. Slots are right
/// for the handful a pass actually asks about; a slot each for the tail would
/// be ODS churn for attributes nothing queries, and dropping them is what this
/// stack exists to stop.
///
/// The ones that *do* have a slot are left out, so the same fact is never
/// reachable two ways. `LLVMDialect::getModelledCallSiteAttrNames` is the one
/// list, shared with the export.
template <typename Op>
static LogicalResult setCallSitePassthroughAttrs(llvm::CallBase *inst, Op op) {
  MLIRContext *context = op->getContext();
  ArrayRef<StringLiteral> modelled =
      LLVMDialect::getModelledCallSiteAttrNames();
  SmallVector<Attribute> passthroughs;
  for (llvm::Attribute attr : inst->getAttributes().getAttributes(
           llvm::AttributeList::AttrIndex::FunctionIndex)) {
    // A type attribute at the function index is not something LLVM can express
    // -- `byval` and friends belong on a parameter -- so this is unreachable
    // from a module that LLVM's own verifier accepted, and there is no way to
    // write a test for it.
    //
    // It is still checked rather than assumed. The reason this stack exists is
    // that attributes were going missing silently, and `getAttributes()`
    // returns whatever the module holds; an assumption here would be one more
    // place where a malformed input loses data without saying so.
    if (attr.isTypeAttribute())
      return op.emitOpError(
          "unexpected type attribute among the call-site function attributes");

    StringRef name =
        attr.isStringAttribute()
            ? attr.getKindAsString()
            : llvm::Attribute::getNameFromAttrKind(attr.getKindAsEnum());
    // An attribute the op has a slot for is already recorded there.
    //
    // For an enum or integer attribute the name settles it. For a string
    // attribute it does not: `"noreturn"` spelled as a string is a different
    // attribute from the enum `noreturn`, and dropping it because the names
    // coincide would lose it. But where LLVM has no enum of that name --
    // `frame-pointer`, `target-features`, the `aarch64_*` family -- the string
    // *is* the attribute the slot models, so it belongs in the slot alone.
    if (llvm::is_contained(modelled, name) &&
        (!attr.isStringAttribute() ||
         llvm::Attribute::getAttrKindFromName(name) == llvm::Attribute::None))
      continue;

    auto key = StringAttr::get(context, name);
    // The shape of an entry says which of the three kinds it was, because the
    // names overlap: `"noreturn"` is a perfectly good *string* attribute and a
    // different thing from the enum `noreturn`, and `alignstack` is an integer
    // one. So a bare name is an enum attribute, a name paired with an integer
    // is an integer attribute, and a name paired with a string is a string
    // attribute -- whether or not the string is empty.
    //
    // `LLVMFuncOp::passthrough` writes integer values as strings and a
    // valueless string attribute as a bare name, and so cannot tell those
    // apart. Round-tripping them is the point here, hence the difference.
    if (attr.isEnumAttribute()) {
      passthroughs.push_back(key);
      continue;
    }
    if (attr.isIntAttribute()) {
      passthroughs.push_back(ArrayAttr::get(
          context, {key, IntegerAttr::get(IntegerType::get(context, 64),
                                          attr.getValueAsInt())}));
      continue;
    }
    passthroughs.push_back(ArrayAttr::get(
        context, {key, StringAttr::get(context, attr.getValueAsString())}));
  }

  if (!passthroughs.empty())
    op.setPassthroughAttr(ArrayAttr::get(context, passthroughs));
  return success();
}

template <typename Op>
static LogicalResult convertCallBaseAttributes(llvm::CallBase *inst, Op op) {
  op.setCConv(convertCConvFromLLVM(inst->getCallingConv()));
  // Here rather than at each caller: both importers already route through
  // this, so the two cannot end up with different sets by one call site being
  // updated and the other forgotten.
  setModelledCallSiteAttrs(inst, op);
  return setCallSitePassthroughAttrs(inst, op);
}

LogicalResult ModuleImport::convertInvokeAttributes(llvm::InvokeInst *inst,
                                                    InvokeOp op) {
  return convertCallBaseAttributes(inst, op);
}

LogicalResult ModuleImport::convertCallBrAttributes(llvm::CallBrInst *inst,
                                                    CallBrOp op) {
  if (inst->getCallingConv() != llvm::CallingConv::C)
    return op.emitOpError("callbr with a calling convention other than C is "
                          "not supported");
  setModelledCallSiteAttrs(inst, op);
  return setCallSitePassthroughAttrs(inst, op);
}

LogicalResult ModuleImport::convertInlineAsmAttributes(llvm::CallInst *inst,
                                                       InlineAsmOp op) {
  if (inst->getCallingConv() != llvm::CallingConv::C)
    return op.emitOpError("inline asm with a calling convention other than C "
                          "is not supported");
  setModelledCallSiteAttrs(inst, op);
  llvm::AttributeSet resAttrs = inst->getAttributes().getRetAttrs();
  if (resAttrs.hasAttributes())
    op.setResAttrsAttr(
        builder.getArrayAttr({convertArgOrResultAttrSet(resAttrs)}));
  return setCallSitePassthroughAttrs(inst, op);
}

LogicalResult ModuleImport::convertCallAttributes(llvm::CallInst *inst,
                                                  CallOp op) {
  setFastmathFlagsAttr(inst, op.getOperation());
  op.setTailCallKind(convertTailCallKindFromLLVM(inst->getTailCallKind()));

  return convertCallBaseAttributes(inst, op);
}

static void orderDebugRecordUses(LLVMFuncOp funcOp);

LogicalResult ModuleImport::processFunction(llvm::Function *func) {
  clearRegionState();

  auto functionType =
      dyn_cast<LLVMFunctionType>(convertType(func->getFunctionType()));
  if (func->isIntrinsic() &&
      iface.isConvertibleIntrinsic(func->getIntrinsicID()))
    return success();

  bool dsoLocal = func->isDSOLocal();
  CConv cconv = convertCConvFromLLVM(func->getCallingConv());

  // Insert the function at the end of the module.
  OpBuilder::InsertionGuard guard(builder);
  builder.setInsertionPointToEnd(mlirModule.getBody());

  Location loc = debugImporter->translateFuncLocation(func);
  LLVMFuncOp funcOp = LLVMFuncOp::create(
      builder, loc, func->getName(), functionType,
      convertLinkageFromLLVM(func->getLinkage()), dsoLocal, cconv);

  convertArgAndResultAttrs(func, funcOp);

  if (FlatSymbolRefAttr personality = getPersonalityAsAttr(func))
    funcOp.setPersonalityAttr(personality);
  else if (func->hasPersonalityFn())
    emitWarning(funcOp.getLoc(), "could not deduce personality, skipping it");

  // Prefix and prologue data. `getConstantAsAttr` returns null for a constant
  // that needs a region to express, so those are reported rather than dropped
  // without a word -- the point of this pass is that nothing goes missing
  // quietly.
  if (func->hasPrefixData()) {
    if (Attribute prefix = getConstantAsAttr(func->getPrefixData()))
      funcOp.setPrefixDataAttr(prefix);
    else
      emitWarning(funcOp.getLoc(), "dropped prefix data: not expressible as an "
                                   "attribute");
  }
  if (func->hasPrologueData()) {
    if (Attribute prologue = getConstantAsAttr(func->getPrologueData()))
      funcOp.setPrologueDataAttr(prologue);
    else
      emitWarning(funcOp.getLoc(),
                  "dropped prologue data: not expressible as an attribute");
  }

  if (func->hasGC())
    funcOp.setGarbageCollector(StringRef(func->getGC()));

  if (func->hasAtLeastLocalUnnamedAddr())
    funcOp.setUnnamedAddr(convertUnnamedAddrFromLLVM(func->getUnnamedAddr()));

  if (func->hasSection())
    funcOp.setSection(StringRef(func->getSection()));

  funcOp.setVisibility_(convertVisibilityFromLLVM(func->getVisibility()));

  if (func->hasComdat())
    funcOp.setComdatAttr(comdatMapping.lookup(func->getComdat()));

  if (llvm::MaybeAlign maybeAlign = func->getAlign())
    funcOp.setAlignment(maybeAlign->value());

  // Handle Function attributes.
  processFunctionAttributes(func, funcOp);

  // Convert non-debug metadata by using the dialect interface.
  SmallVector<std::pair<unsigned, llvm::MDNode *>> allMetadata;
  func->getAllMetadata(allMetadata);
  SmallVector<llvm::MDNode *> typeNodes;
  for (auto &[kind, node] : allMetadata) {
    if (kind == llvm::LLVMContext::MD_dbg)
      continue;
    if (!iface.isConvertibleMetadata(kind)) {
      // By name, so that a module without it registers no metadata kind.
      if (node->getNumOperands() == 0 &&
          getMetadataKindName(func->getContext(), kind) == "lto.internalized") {
        funcOp->setAttr(LLVMDialect::getLTOInternalizedAttrName(),
                        builder.getUnitAttr());
        continue;
      }
      if (emitExpensiveWarnings)
        emitWarning(funcOp.getLoc())
            << "dropped function metadata: !"
            << getMetadataKindName(func->getContext(), kind) << " on "
            << renderValue(*func);
      continue;
    }
    if (kind == llvm::LLVMContext::MD_type) {
      typeNodes.push_back(node);
      continue;
    }
    if (failed(iface.setMetadataAttrs(builder, kind, node, funcOp, *this))) {
      emitWarning(funcOp.getLoc())
          << "unhandled function metadata: " << renderMetadata(node) << " on "
          << renderValue(*func);
    }
  }
  batchSetTypeMetadata(builder, typeNodes, funcOp, *this);

  if (func->isDeclaration())
    return success();

  // Collect the set of basic blocks reachable from the function's entry block.
  // This step is crucial as LLVM IR can contain unreachable blocks that
  // self-dominate. As a result, an operation might utilize a variable it
  // defines, which the import does not support. Given that MLIR lacks block
  // label support, we can safely remove unreachable blocks, as there are no
  // indirect branch instructions that could potentially target these blocks.
  llvm::df_iterator_default_set<llvm::BasicBlock *> reachable;
  for (llvm::BasicBlock *basicBlock : llvm::depth_first_ext(func, reachable))
    (void)basicBlock;

  // Eagerly create all reachable blocks.
  SmallVector<llvm::BasicBlock *> reachableBasicBlocks;
  for (llvm::BasicBlock &basicBlock : *func) {
    // Skip unreachable blocks.
    if (!reachable.contains(&basicBlock)) {
      if (basicBlock.hasAddressTaken())
        return emitError(funcOp.getLoc())
               << "unreachable block '" << basicBlock.getName()
               << "' with address taken";
      continue;
    }
    Region &body = funcOp.getBody();
    Block *block = builder.createBlock(&body, body.end());
    mapBlock(&basicBlock, block);
    reachableBasicBlocks.push_back(&basicBlock);
  }

  // Add function arguments to the entry block.
  for (const auto &it : llvm::enumerate(func->args())) {
    BlockArgument blockArg = funcOp.getFunctionBody().addArgument(
        functionType.getParamType(it.index()), funcOp.getLoc());
    mapValue(&it.value(), blockArg);
  }

  // Process the blocks in topological order. The ordered traversal ensures
  // operands defined in a dominating block have a valid mapping to an MLIR
  // value once a block is translated.
  SetVector<llvm::BasicBlock *> blocks =
      getTopologicallySortedBlocks(reachableBasicBlocks);
  setConstantInsertionPointToStart(lookupBlock(blocks.front()));
  for (llvm::BasicBlock *basicBlock : blocks)
    if (failed(processBasicBlock(basicBlock, lookupBlock(basicBlock))))
      return failure();
  setPhiPositions(blocks);
  setPhiFastmath(blocks);

  // Process the debug intrinsics that require a delayed conversion after
  // everything else was converted.
  if (failed(processDebugIntrinsics()))
    return failure();
  if (passImport)
    orderDebugRecordUses(funcOp);

  // Process the debug records that require a delayed conversion after
  // everything else was converted.
  if (failed(processDebugRecords()))
    return failure();

  return success();
}

/// Checks if `dbgIntr` is a kill location that holds metadata instead of an SSA
/// value.
static bool isMetadataKillLocation(llvm::DbgVariableIntrinsic *dbgIntr) {
  if (!dbgIntr->isKillLocation())
    return false;
  llvm::Value *value = dbgIntr->getArgOperand(0);
  auto *nodeAsVal = dyn_cast<llvm::MetadataAsValue>(value);
  if (!nodeAsVal)
    return false;
  return !isa<llvm::ValueAsMetadata>(nodeAsVal->getMetadata());
}

/// Ensure that the debug intrinsic is inserted right after the operand
/// definition. Otherwise, the operand might not necessarily dominate the
/// intrinsic. If the defining operation is a terminator, insert the intrinsic
/// into a dominated block.
static LogicalResult setDebugIntrinsicBuilderInsertionPoint(
    mlir::OpBuilder &builder, DominanceInfo &domInfo, Value argOperand) {
  if (Operation *op = argOperand.getDefiningOp();
      op && op->hasTrait<OpTrait::IsTerminator>()) {
    // Find a dominated block that can hold the debug intrinsic.
    auto dominatedBlocks = domInfo.getNode(op->getBlock())->children();
    // If no block is dominated by the terminator, this intrinisc cannot be
    // converted.
    if (dominatedBlocks.empty())
      return failure();
    // Set insertion point before the terminator, to avoid inserting something
    // before landingpads.
    Block *dominatedBlock = (*dominatedBlocks.begin())->getBlock();
    builder.setInsertionPoint(dominatedBlock->getTerminator());
  } else {
    Value insertPt = argOperand;
    if (auto blockArg = dyn_cast<BlockArgument>(argOperand)) {
      // The value might be coming from a phi node and is now a block argument,
      // which means the insertion point is set to the start of the block. If
      // this block is a target destination of an invoke, the insertion point
      // must happen after the landing pad operation.
      Block *insertionBlock = argOperand.getParentBlock();
      if (!insertionBlock->empty() &&
          isa<LandingpadOp>(insertionBlock->front()))
        insertPt = cast<LandingpadOp>(insertionBlock->front()).getRes();
    }

    builder.setInsertionPointAfterValue(insertPt);
  }
  return success();
}

/// Picks the operand a debug operation that names two of them has to be
/// inserted after. An assignment names an address as well as a value, and the
/// operation has to come after both, so the anchor has to be one that the
/// other dominates. Ask rather than assume: a block argument has no defining
/// operation to compare positions with, and two values in sibling regions
/// dominate each other in neither direction. When no such anchor exists the
/// operation cannot be placed anywhere legal, so failure is returned and the
/// caller declines it instead of putting it somewhere that fails SSA
/// verification later.
static FailureOr<Value> selectDebugOperandAnchor(DominanceInfo &domInfo,
                                                 Value value, Value address) {
  if (value == address)
    return value;

  // `DominanceInfo` compares a value against an *operation*, so the definition
  // point of a block argument -- which has no defining operation -- is spelled
  // out: the top of its block, which a value in that same block is already
  // past.
  auto dominatesDefinitionOf = [&](Value a, Value b) {
    if (Operation *definingOp = b.getDefiningOp())
      return domInfo.properlyDominates(a, definingOp);
    // Two block arguments of one block are defined at the same point, so
    // either serves as the anchor; `properlyDominates` on the blocks would say
    // no in both directions and the operation would be dropped for no reason.
    if (isa<BlockArgument>(a) && a.getParentBlock() == b.getParentBlock())
      return true;
    // Otherwise `properlyDominates`, to match the branch above rather than
    // leaning on the same-block case being excluded somewhere else.
    return domInfo.properlyDominates(a.getParentBlock(), b.getParentBlock());
  };

  if (dominatesDefinitionOf(value, address))
    return address;
  if (dominatesDefinitionOf(address, value))
    return value;
  return failure();
}

std::tuple<DILocalVariableAttr, DIExpressionAttr, Value>
ModuleImport::processDebugOpArgumentsAndInsertionPt(
    Location loc,
    llvm::function_ref<FailureOr<Value>()> convertArgOperandToValue,
    llvm::Value *address,
    llvm::PointerUnion<llvm::Value *, llvm::DILocalVariable *> variable,
    llvm::DIExpression *expression, DominanceInfo &domInfo) {
  // Drop debug intrinsics if the associated debug information cannot be
  // translated due to an unsupported construct.
  DILocalVariableAttr localVarAttr = matchLocalVariableAttr(variable);
  if (!localVarAttr)
    return {};
  FailureOr<Value> argOperand = convertArgOperandToValue();
  if (failed(argOperand)) {
    emitError(loc) << "failed to convert a debug operand: "
                   << renderValue(*address);
    return {};
  }

  if (setDebugIntrinsicBuilderInsertionPoint(builder, domInfo, *argOperand)
          .failed())
    return {};

  return {localVarAttr, debugImporter->translateExpression(expression),
          *argOperand};
}

LogicalResult
ModuleImport::processDebugIntrinsic(llvm::DbgVariableIntrinsic *dbgIntr,
                                    DominanceInfo &domInfo) {
  Location loc = translateLoc(dbgIntr->getDebugLoc());
  auto emitUnsupportedWarning = [&]() {
    if (emitExpensiveWarnings)
      emitWarning(loc) << "dropped intrinsic: " << renderValue(*dbgIntr);
    return success();
  };

  OpBuilder::InsertionGuard guard(builder);

  // A dbg.value with an argument list becomes the plain record when the list
  // holds one live value and its expression has a plain form. With
  // `passImport`, any other nonempty list becomes a record with the
  // list's values (the first as the value, the rest as additional values)
  // and its expression. Any other list becomes a poison kill location that
  // keeps only the expression's fragment, which ends the variable's previous
  // location as the list does. A dbg.declare or dbg.assign with an argument
  // list is dropped.
  llvm::Value *locationOperand = dbgIntr->getArgOperand(0);
  llvm::DIExpression *expression = dbgIntr->getExpression();
  SmallVector<llvm::Value *> listValues;
  if (dbgIntr->hasArgList()) {
    if (!isa<llvm::DbgValueInst>(dbgIntr) ||
        isa<llvm::DbgAssignIntrinsic>(dbgIntr))
      return emitUnsupportedWarning();
    llvm::LLVMContext &context = dbgIntr->getContext();
    SmallVector<llvm::Value *> operands(dbgIntr->location_ops());
    const llvm::DIExpression *plain = nullptr;
    if (operands.size() == 1 && !dbgIntr->isKillLocation())
      plain = llvm::DIExpression::convertToNonVariadicExpression(expression)
                  .value_or(nullptr);
    // An empty list is a kill location; a poison location's type is unused.
    llvm::Value *value =
        operands.empty()
            ? llvm::PoisonValue::get(llvm::Type::getInt64Ty(context))
            : operands.front();
    if (!plain && !operands.empty() && passImport) {
      listValues.assign(operands.begin() + 1, operands.end());
      plain = expression;
    } else if (!plain) {
      // The variable's location is lost for this range, as the warning for a
      // dropped record says.
      if (emitExpensiveWarnings && !operands.empty() &&
          !dbgIntr->isKillLocation())
        emitWarning(loc) << "dropped the location of intrinsic: "
                         << renderValue(*dbgIntr);
      value = llvm::PoisonValue::get(value->getType());
      llvm::DIExpression *empty = llvm::DIExpression::get(context, {});
      plain = empty;
      if (std::optional<llvm::DIExpression::FragmentInfo> fragment =
              expression->getFragmentInfo())
        if (std::optional<llvm::DIExpression *> fragmentOnly =
                llvm::DIExpression::createFragmentExpression(
                    empty, fragment->OffsetInBits, fragment->SizeInBits))
          plain = *fragmentOnly;
    }
    expression = const_cast<llvm::DIExpression *>(plain);
    locationOperand =
        llvm::MetadataAsValue::get(context, llvm::ValueAsMetadata::get(value));
  } else if (isMetadataKillLocation(dbgIntr)) {
    // Drop debug intrinsics with kill locations that have metadata nodes as
    // location operand, which cannot be converted to poison as the type cannot
    // be reconstructed.
    // TODO: Support this case.
    return emitUnsupportedWarning();
  }

  auto convertArgOperandToValue = [&]() {
    return convertMetadataValue(locationOperand);
  };

  auto [localVariableAttr, locationExprAttr, locVal] =
      processDebugOpArgumentsAndInsertionPt(
          loc, convertArgOperandToValue, locationOperand,
          dbgIntr->getArgOperand(1), expression, domInfo);

  if (!localVariableAttr)
    return emitUnsupportedWarning();

  if (!locVal) // Expected if localVariableAttr is present.
    return failure();

  // An argument list's additional values (the pass import only); the record
  // has to come after every operand.
  SmallVector<Value> additionalValues;
  for (llvm::Value *listValue : listValues) {
    FailureOr<Value> converted =
        convertMetadataValue(llvm::MetadataAsValue::get(
            dbgIntr->getContext(), llvm::ValueAsMetadata::get(listValue)));
    if (failed(converted))
      return emitError(loc) << "failed to convert a debug intrinsic operand: "
                            << renderValue(*dbgIntr);
    additionalValues.push_back(*converted);
  }
  if (!additionalValues.empty()) {
    Value anchor = locVal;
    for (Value other : additionalValues) {
      FailureOr<Value> next = selectDebugOperandAnchor(domInfo, anchor, other);
      if (failed(next))
        return emitUnsupportedWarning();
      anchor = *next;
    }
    if (failed(
            setDebugIntrinsicBuilderInsertionPoint(builder, domInfo, anchor)))
      return emitUnsupportedWarning();
  }

  // Prefer the record's original position: before the operation of the next
  // instruction in its block. A record placed right after its operand's
  // definition gives the variable that value over a different range, and
  // can leave its scope entirely; a constant operand is defined at the
  // function entry, outside every inlined scope. The placement above is the
  // fallback for operands that do not dominate that position.
  auto originalPosition = [&]() -> Operation * {
    Block *block = lookupBlock(dbgIntr->getParent());
    if (!block)
      return nullptr;
    for (llvm::Instruction *next = dbgIntr->getNextNode(); next;
         next = next->getNextNode()) {
      // Variable records are placed after the rest, like this one; a label is
      // already in place.
      if (isa<llvm::DbgVariableIntrinsic>(next))
        continue;
      if (Operation *op = lookupOperation(next); op && op->getBlock() == block)
        // A landingpad must stay first in its block, so a record attached to
        // it goes right after it.
        return isa<LandingpadOp>(op) ? op->getNextNode() : op;
    }
    return nullptr;
  };
  Operation *original = originalPosition();
  auto dominatesOriginal = [&](Value value) {
    return original && domInfo.properlyDominates(value, original);
  };
  if (dominatesOriginal(locVal) &&
      llvm::all_of(additionalValues, dominatesOriginal))
    builder.setInsertionPoint(original);

  Operation *op = nullptr;
  if (isa<llvm::DbgDeclareInst>(dbgIntr)) {
    op = LLVM::DbgDeclareOp::create(builder, loc, locVal, localVariableAttr,
                                    locationExprAttr);
  } else if (auto *assign = dyn_cast<llvm::DbgAssignIntrinsic>(dbgIntr)) {
    // Before `DbgValueInst`: an assignment *is* one as far as the class
    // hierarchy goes, and matching it as a plain value would drop the address
    // and the identity that links it to its store.
    //
    // An assignment names an address as well as a value. Operand 4 of
    // `(value, variable, valueExpr, assignID, address, addressExpr)`; the
    // wrapped operand, not `getRawAddress()`, which unwraps to `Metadata`.
    FailureOr<Value> addressOperand =
        convertMetadataValue(assign->getArgOperand(4));
    // A deleted address is left behind as an empty `MDNode` -- the LLVM
    // verifier names it a valid undef address -- and no value converts from
    // that. `processDebugRecord` drops such an assignment; failing here
    // instead would take the whole module's import down with it.
    if (failed(addressOperand))
      return emitUnsupportedWarning();
    // The operation has to come after both operands, so it is re-anchored on
    // whichever of the two the other dominates.
    FailureOr<Value> anchor =
        selectDebugOperandAnchor(domInfo, locVal, *addressOperand);
    if (failed(anchor))
      return emitUnsupportedWarning();
    if (failed(
            setDebugIntrinsicBuilderInsertionPoint(builder, domInfo, *anchor)))
      return emitUnsupportedWarning();
    if (dominatesOriginal(locVal) && dominatesOriginal(*addressOperand))
      builder.setInsertionPoint(original);
    op = LLVM::DbgAssignOp::create(
        builder, loc, locVal, localVariableAttr, locationExprAttr,
        debugImporter->translate(assign->getAssignID()), *addressOperand,
        debugImporter->translateExpression(assign->getAddressExpression()));
  } else if (isa<llvm::DbgValueInst>(dbgIntr)) {
    op = LLVM::DbgValueOp::create(builder, loc, locVal, localVariableAttr,
                                  locationExprAttr, additionalValues);
  } else {
    return emitUnsupportedWarning();
  }

  mapNoResultOp(dbgIntr, op);
  setNonDebugMetadataAttrs(dbgIntr, op);
  return success();
}

LogicalResult
ModuleImport::processDebugRecord(llvm::DbgVariableRecord &dbgRecord,
                                 DominanceInfo &domInfo) {
  OpBuilder::InsertionGuard guard(builder);
  Location loc = translateLoc(dbgRecord.getDebugLoc());
  auto emitUnsupportedWarning = [&]() -> LogicalResult {
    if (!emitExpensiveWarnings)
      return success();
    std::string options;
    llvm::raw_string_ostream optionsStream(options);
    dbgRecord.print(optionsStream);
    emitWarning(loc) << "unhandled debug variable record "
                     << optionsStream.str();
    return success();
  };

  // Drop debug records with an argument list.
  // TODO: Support this case.
  if (dbgRecord.hasArgList())
    return emitUnsupportedWarning();

  // An assignment names an address as well as a value: `getAddress()` is the
  // address it assigns to, and the value assigned is location operand 0. Every
  // other record spells its single location operand as the address, so there
  // the two coincide.
  llvm::Value *locationOperand =
      dbgRecord.isDbgAssign() ? dbgRecord.getValue() : dbgRecord.getAddress();

  // Drop all other debug records with a address operand that cannot be
  // converted to an SSA value such as an empty metadata node.
  // TODO: Support this case.
  if (!locationOperand || !dbgRecord.getAddress())
    return emitUnsupportedWarning();

  auto convertOperandToValue = [&](llvm::Value *value) -> FailureOr<Value> {
    // Return the mapped value if it has been converted before.
    auto it = valueMapping.find(value);
    if (it != valueMapping.end())
      return it->getSecond();

    // Convert constants such as immediate values that have no mapping yet.
    if (auto *constant = dyn_cast<llvm::Constant>(value))
      return convertConstantExpr(constant);
    return failure();
  };
  auto convertArgOperandToValue = [&]() -> FailureOr<Value> {
    return convertOperandToValue(locationOperand);
  };

  auto [localVariableAttr, locationExprAttr, locVal] =
      processDebugOpArgumentsAndInsertionPt(
          loc, convertArgOperandToValue, locationOperand,
          dbgRecord.getVariable(), dbgRecord.getExpression(), domInfo);

  if (!localVariableAttr)
    return emitUnsupportedWarning();

  if (!locVal) // Expected if localVariableAttr is present.
    return failure();

  if (dbgRecord.isDbgDeclare()) {
    LLVM::DbgDeclareOp::create(builder, loc, locVal, localVariableAttr,
                               locationExprAttr);
  } else if (dbgRecord.isDbgValue()) {
    LLVM::DbgValueOp::create(builder, loc, locVal, localVariableAttr,
                             locationExprAttr);
  } else { // isDbgAssign
    // The address arrives the same way the value does, and an assignment whose
    // address will not convert is no more droppable than one whose value will
    // not.
    FailureOr<Value> addressOperand =
        convertOperandToValue(dbgRecord.getAddress());
    if (failed(addressOperand))
      return emitUnsupportedWarning();
    // The record has to come after both operands, so it is re-anchored on
    // whichever of the two the other dominates.
    FailureOr<Value> anchor =
        selectDebugOperandAnchor(domInfo, locVal, *addressOperand);
    if (failed(anchor))
      return emitUnsupportedWarning();
    if (failed(
            setDebugIntrinsicBuilderInsertionPoint(builder, domInfo, *anchor)))
      return emitUnsupportedWarning();
    LLVM::DbgAssignOp::create(
        builder, loc, locVal, localVariableAttr, locationExprAttr,
        debugImporter->translate(dbgRecord.getAssignID()), *addressOperand,
        debugImporter->translateExpression(dbgRecord.getAddressExpression()));
  }

  return success();
}

LogicalResult ModuleImport::processDebugIntrinsics() {
  DominanceInfo domInfo;
  for (llvm::Instruction *inst : debugIntrinsics) {
    auto *intrCall = cast<llvm::DbgVariableIntrinsic>(inst);
    if (failed(processDebugIntrinsic(intrCall, domInfo)))
      return failure();
  }
  return success();
}

LogicalResult ModuleImport::processDebugRecords() {
  DominanceInfo domInfo;
  for (llvm::DbgVariableRecord *dbgRecord : dbgRecords)
    if (failed(processDebugRecord(*dbgRecord, domInfo)))
      return failure();
  dbgRecords.clear();
  return success();
}

LogicalResult ModuleImport::processBasicBlock(llvm::BasicBlock *bb,
                                              Block *block) {
  builder.setInsertionPointToStart(block);
  for (llvm::Instruction &inst : *bb) {
    if (failed(processInstruction(&inst)))
      return failure();

    // Skip additional processing when the instructions is a debug intrinsics
    // that was not yet converted.
    if (debugIntrinsics.contains(&inst))
      continue;

    // Set the non-debug metadata attributes on the imported operation and emit
    // a warning if an instruction other than a phi instruction is dropped
    // during the import.
    if (Operation *op = lookupOperation(&inst)) {
      setNonDebugMetadataAttrs(&inst, op);
      // An instruction whose operands are all constants is an instruction
      // in LLVM IR until a pass folds it; the export would fold the
      // operation into a constant, and passes would take it for one (the
      // pass import only).
      if (passImport && op->getNumResults() == 1 &&
          inst.getNumOperands() != 0 &&
          isa<llvm::BinaryOperator, llvm::UnaryOperator, llvm::CastInst,
              llvm::CmpInst, llvm::GetElementPtrInst, llvm::SelectInst,
              llvm::ExtractElementInst, llvm::InsertElementInst,
              llvm::ShuffleVectorInst, llvm::ExtractValueInst,
              llvm::InsertValueInst>(inst) &&
          !isa<llvm::ScalableVectorType>(inst.getType()) &&
          llvm::all_of(inst.operands(), [](const llvm::Use &use) {
            return isa<llvm::Constant>(use.get()) &&
                   !isa<llvm::ScalableVectorType>(use->getType());
          }))
        op->setAttr(LLVMDialect::getNoFoldAttrName(),
                    UnitAttr::get(op->getContext()));
      // A call's tail marker. `llvm.call` has a typed slot and sets it itself;
      // an intrinsic op has none, and LLVM marks intrinsic calls `tail`
      // routinely -- 10,035 of them in one real library. Without this the
      // marker is dropped and the tail-call optimisation it licenses with it.
      // Only a `call` can be a tail call -- an `invoke` cannot. Skipped when
      // the op already carries the marker in a typed slot: `llvm.call` spells
      // that `TailCallKind` and `llvm.inline_asm` spells it `tail_call_kind`,
      // and setting this as well would write it twice. Testing for the
      // attribute rather than naming the ops keeps a third op that grows a
      // slot from silently getting both.
      // A debug intrinsic is excluded: it leaves as a debug *record*, which
      // has no tail marker at all, so keeping one would be a promise the
      // export cannot honour.
      if (auto *callInst = dyn_cast<llvm::CallInst>(&inst);
          callInst && !isa<llvm::DbgInfoIntrinsic>(callInst) &&
          !op->hasAttr("TailCallKind") && !op->hasAttr("tail_call_kind") &&
          callInst->getTailCallKind() != llvm::CallInst::TCK_None)
        op->setAttr(
            LLVMDialect::getTailCallKindAttrName(),
            TailCallKindAttr::get(context, convertTailCallKindFromLLVM(
                                               callInst->getTailCallKind())));
    } else if (inst.getOpcode() != llvm::Instruction::PHI) {
      if (emitExpensiveWarnings) {
        Location loc = debugImporter->translateLoc(inst.getDebugLoc());
        emitWarning(loc) << "dropped instruction: " << renderValue(inst);
      }
    }
  }

  if (bb->hasAddressTaken()) {
    OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointToStart(block);
    BlockTagOp::create(builder, block->getParentOp()->getLoc(),
                       BlockTagAttr::get(context, bb->getNumber()));
  }
  return success();
}

FailureOr<SmallVector<AccessGroupAttr>>
ModuleImport::lookupAccessGroupAttrs(const llvm::MDNode *node) const {
  return loopAnnotationImporter->lookupAccessGroupAttrs(node);
}

LoopAnnotationAttr
ModuleImport::translateLoopAnnotationAttr(const llvm::MDNode *node,
                                          Location loc) const {
  return loopAnnotationImporter->translateLoopAnnotation(node, loc);
}

DITypeAttr ModuleImport::translateDebugType(llvm::DIType *type) {
  return debugImporter->translate(type);
}

DIAssignIDAttr ModuleImport::translateDIAssignID(llvm::DIAssignID *node) {
  return debugImporter->translate(node);
}

FailureOr<DereferenceableAttr>
ModuleImport::translateDereferenceableAttr(const llvm::MDNode *node,
                                           unsigned kindID) {
  Location loc = mlirModule.getLoc();

  // The only operand should be a constant integer representing the number of
  // dereferenceable bytes.
  if (node->getNumOperands() != 1)
    return emitError(loc) << "dereferenceable metadata must have one operand: "
                          << renderMetadata(node);

  auto *numBytesMD = dyn_cast<llvm::ConstantAsMetadata>(node->getOperand(0));
  auto *numBytesCst = dyn_cast<llvm::ConstantInt>(numBytesMD->getValue());
  if (!numBytesCst || !numBytesCst->getValue().isNonNegative())
    return emitError(loc) << "dereferenceable metadata operand must be a "
                             "non-negative constant integer: "
                          << renderMetadata(node);

  bool mayBeNull = kindID == llvm::LLVMContext::MD_dereferenceable_or_null;
  auto derefAttr = builder.getAttr<DereferenceableAttr>(
      numBytesCst->getZExtValue(), mayBeNull);

  return derefAttr;
}

OwningOpRef<ModuleOp> mlir::translateLLVMIRToModule(
    std::unique_ptr<llvm::Module> llvmModule, MLIRContext *context,
    bool emitExpensiveWarnings, bool dropDICompositeTypeElements,
    bool loadAllDialects, bool preferUnregisteredIntrinsics,
    bool importStructsAsLiterals, bool flatCompositeTypes,
    bool compactLocations, bool passImport, bool keepCallTypes) {
  // Preload all registered dialects to allow the import to iterate the
  // registered LLVMImportDialectInterface implementations and query the
  // supported LLVM IR constructs before starting the translation. Assumes the
  // LLVM and DLTI dialects that convert the core LLVM IR constructs have been
  // registered before.
  assert(llvm::is_contained(context->getAvailableDialects(),
                            LLVMDialect::getDialectNamespace()));
  assert(llvm::is_contained(context->getAvailableDialects(),
                            DLTIDialect::getDialectNamespace()));
  if (loadAllDialects)
    context->loadAllAvailableDialects();
  OwningOpRef<ModuleOp> module(ModuleOp::create(FileLineColLoc::get(
      StringAttr::get(context, llvmModule->getSourceFileName()), /*line=*/0,
      /*column=*/0)));

  ModuleImport moduleImport(module.get(), std::move(llvmModule),
                            emitExpensiveWarnings, dropDICompositeTypeElements,
                            preferUnregisteredIntrinsics,
                            importStructsAsLiterals, flatCompositeTypes,
                            compactLocations, passImport, keepCallTypes);
  if (failed(moduleImport.initializeImportInterface()))
    return {};
  if (failed(moduleImport.convertDataLayout()))
    return {};
  if (failed(moduleImport.convertComdats()))
    return {};
  if (failed(moduleImport.convertMetadata()))
    return {};
  if (failed(moduleImport.convertGlobals()))
    return {};
  if (failed(moduleImport.convertFunctions()))
    return {};
  if (failed(moduleImport.convertAliases()))
    return {};
  if (failed(moduleImport.convertIFuncs()))
    return {};
  moduleImport.convertTargetTriple();
  moduleImport.convertModuleLevelAsm();
  // Runs last: which compile units are already reachable is only known once
  // every function, global and alias has been imported.
  moduleImport.convertDebugCompileUnitsMetadata();
  moduleImport.convertDebugCompositeTypes();
  if (passImport)
    moduleImport.convertDebugTemplateValueGlobals();
  return module;
}
