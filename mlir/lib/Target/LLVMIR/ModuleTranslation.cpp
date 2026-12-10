//===- ModuleTranslation.cpp - MLIR to LLVM conversion --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the translation between an MLIR LLVM dialect module and
// the corresponding LLVMIR module. It only handles core LLVM IR operations.
//
//===----------------------------------------------------------------------===//

#include "mlir/Target/LLVMIR/ModuleTranslation.h"

#include "AttrKindDetail.h"
#include "DebugTranslation.h"
#include "LoopAnnotationTranslation.h"
#include "mlir/Analysis/TopologicalSortUtils.h"
#include "mlir/Dialect/DLTI/DLTI.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/LLVMIR/LLVMInterfaces.h"
#include "mlir/Dialect/LLVMIR/Transforms/DIExpressionLegalization.h"
#include "mlir/Dialect/LLVMIR/Transforms/LegalizeForExport.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Attributes.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/DialectResourceBlobManager.h"
#include "mlir/Support/LLVM.h"
#include "mlir/Target/LLVMIR/LLVMTranslationInterface.h"
#include "mlir/Target/LLVMIR/TypeToLLVM.h"

#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/Analysis/TargetFolder.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/Frontend/OpenMP/OMPIRBuilder.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/ConstantFolder.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/NoFolder.h"
#include "llvm/IR/ProfDataUtils.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include <numeric>
#include <optional>

#define DEBUG_TYPE "llvm-dialect-to-llvm-ir"

using namespace mlir;
using namespace mlir::LLVM;
using namespace mlir::LLVM::detail;

[[clang::no_destroy]] static llvm::cl::opt<bool> exportEmptyAliasScopes(
    "mlir-llvm-export-empty-alias-scopes", llvm::cl::init(false),
    llvm::cl::Hidden,
    llvm::cl::desc("Write an empty list of alias scopes as an empty node "
                   "(`!noalias !{}`, as LLVM's MDNode::intersect leaves it), "
                   "not as no metadata"));
#include "mlir/Dialect/LLVMIR/LLVMConversionEnumsToLLVM.inc"

namespace {
/// A customized inserter for LLVM's IRBuilder that captures all LLVM IR
/// instructions that are created for future reference.
///
/// This is intended to be used with the `CollectionScope` RAII object:
///
///     llvm::IRBuilder<..., InstructionCapturingInserter> builder;
///     {
///       InstructionCapturingInserter::CollectionScope scope(builder);
///       // Call IRBuilder methods as usual.
///
///       // This will return a list of all instructions created by the builder,
///       // in order of creation.
///       builder.getInserter().getCapturedInstructions();
///     }
///     // This will return an empty list.
///     builder.getInserter().getCapturedInstructions();
///
/// The capturing functionality is _disabled_ by default for performance
/// consideration. It needs to be explicitly enabled, which is achieved by
/// creating a `CollectionScope`.
class InstructionCapturingInserter : public llvm::IRBuilderCallbackInserter {
public:
  /// Constructs the inserter.
  InstructionCapturingInserter()
      : llvm::IRBuilderCallbackInserter([this](llvm::Instruction *instruction) {
          if (LLVM_LIKELY(enabled))
            capturedInstructions.push_back(instruction);
        }) {}

  /// Returns the list of LLVM IR instructions captured since the last cleanup.
  ArrayRef<llvm::Instruction *> getCapturedInstructions() const {
    return capturedInstructions;
  }

  /// Clears the list of captured LLVM IR instructions.
  void clearCapturedInstructions() { capturedInstructions.clear(); }

  /// RAII object enabling the capture of created LLVM IR instructions.
  class CollectionScope {
  public:
    /// Creates the scope for the given inserter.
    CollectionScope(llvm::IRBuilderBase &irBuilder, bool isBuilderCapturing);

    /// Ends the scope.
    ~CollectionScope();

    ArrayRef<llvm::Instruction *> getCapturedInstructions() {
      if (!inserter)
        return {};
      return inserter->getCapturedInstructions();
    }

  private:
    /// Back reference to the inserter.
    InstructionCapturingInserter *inserter = nullptr;

    /// List of instructions in the inserter prior to this scope.
    SmallVector<llvm::Instruction *> previouslyCollectedInstructions;

    /// Whether the inserter was enabled prior to this scope.
    bool wasEnabled;
  };

  /// Enable or disable the capturing mechanism.
  void setEnabled(bool enabled = true) { this->enabled = enabled; }

private:
  /// List of captured instructions.
  SmallVector<llvm::Instruction *> capturedInstructions;

  /// Whether the collection is enabled.
  bool enabled = false;
};

/// A folder that wraps TargetFolder but preserves the original GEP no-wrap
/// flags instead of allowing SymbolicallyEvaluateGEP to infer additional
/// flags (such as inferring inbounds for GEPs into globals with known sizes,
/// or promoting nusw+nneg to nuw). This matches the behavior of direct
/// ConstantExpr creation in traditional codegen (e.g. Clang CodeGen), which
/// does not go through constant folding.
class StrictGEPTargetFolder : public llvm::TargetFolder {
public:
  explicit StrictGEPTargetFolder(const llvm::DataLayout &DL)
      : llvm::TargetFolder(DL) {}

  llvm::Value *FoldGEP(llvm::Type *Ty, llvm::Value *Ptr,
                       llvm::ArrayRef<llvm::Value *> IdxList,
                       llvm::GEPNoWrapFlags NW) const override {
    llvm::Value *Result = TargetFolder::FoldGEP(Ty, Ptr, IdxList, NW);
    if (!Result)
      return nullptr;

    // TargetFolder's constant folding (via SymbolicallyEvaluateGEP) may infer
    // additional no-wrap flags beyond what was requested. For example, it
    // infers inbounds for GEPs into globals with known dereferenceable sizes,
    // and promotes nusw+nneg to nuw. Strip any flags that were added beyond
    // what the caller specified to match traditional codegen behavior.
    if (auto *CE = llvm::dyn_cast<llvm::ConstantExpr>(Result)) {
      if (CE->getOpcode() == llvm::Instruction::GetElementPtr) {
        auto *GEP = llvm::cast<llvm::GEPOperator>(CE);
        if (GEP->getNoWrapFlags() != NW) {
          llvm::SmallVector<llvm::Value *> Ops(GEP->idx_begin(),
                                               GEP->idx_end());
          return llvm::ConstantExpr::getGetElementPtr(
              GEP->getSourceElementType(),
              llvm::cast<llvm::Constant>(GEP->getPointerOperand()), Ops, NW,
              GEP->getInRange());
        }
      }
    }
    return Result;
  }
};

/// The folder of a function body's IRBuilder: the DataLayout-aware
/// TargetFolder, or with `movedPassTranslation` or `bodiesAsWritten` the
/// ConstantFolder, which keeps a constant as the module holds it, as LLVM
/// passes build it with IRBuilder's default folder (the TargetFolder would
/// infer `inbounds nuw` on a constant GEP of a global through
/// SymbolicallyEvaluateGEP). LLVM 20's translation built every function body
/// with the ConstantFolder.
class MovedPassFolder final : public llvm::IRBuilderFolder {
public:
  MovedPassFolder(const llvm::DataLayout &dl, bool asWritten)
      : target(dl), asWritten(asWritten) {}

  llvm::Value *FoldBinOp(llvm::Instruction::BinaryOps opc, llvm::Value *lhs,
                         llvm::Value *rhs) const override {
    return asWritten ? plain.FoldBinOp(opc, lhs, rhs)
                     : target.FoldBinOp(opc, lhs, rhs);
  }
  llvm::Value *FoldExactBinOp(llvm::Instruction::BinaryOps opc,
                              llvm::Value *lhs, llvm::Value *rhs,
                              bool isExact) const override {
    return asWritten ? plain.FoldExactBinOp(opc, lhs, rhs, isExact)
                     : target.FoldExactBinOp(opc, lhs, rhs, isExact);
  }
  llvm::Value *FoldNoWrapBinOp(llvm::Instruction::BinaryOps opc,
                               llvm::Value *lhs, llvm::Value *rhs, bool hasNUW,
                               bool hasNSW) const override {
    return asWritten ? plain.FoldNoWrapBinOp(opc, lhs, rhs, hasNUW, hasNSW)
                     : target.FoldNoWrapBinOp(opc, lhs, rhs, hasNUW, hasNSW);
  }
  llvm::Value *FoldBinOpFMF(llvm::Instruction::BinaryOps opc, llvm::Value *lhs,
                            llvm::Value *rhs,
                            llvm::FastMathFlags fmf) const override {
    return asWritten ? plain.FoldBinOpFMF(opc, lhs, rhs, fmf)
                     : target.FoldBinOpFMF(opc, lhs, rhs, fmf);
  }
  llvm::Value *FoldUnOpFMF(llvm::Instruction::UnaryOps opc, llvm::Value *v,
                           llvm::FastMathFlags fmf) const override {
    return asWritten ? plain.FoldUnOpFMF(opc, v, fmf)
                     : target.FoldUnOpFMF(opc, v, fmf);
  }
  llvm::Value *FoldCmp(llvm::CmpInst::Predicate p, llvm::Value *lhs,
                       llvm::Value *rhs) const override {
    return asWritten ? plain.FoldCmp(p, lhs, rhs) : target.FoldCmp(p, lhs, rhs);
  }
  llvm::Value *FoldGEP(llvm::Type *ty, llvm::Value *ptr,
                       llvm::ArrayRef<llvm::Value *> idxList,
                       llvm::GEPNoWrapFlags nw) const override {
    return asWritten ? plain.FoldGEP(ty, ptr, idxList, nw)
                     : target.FoldGEP(ty, ptr, idxList, nw);
  }
  llvm::Value *FoldSelect(llvm::Value *c, llvm::Value *t,
                          llvm::Value *f) const override {
    return asWritten ? plain.FoldSelect(c, t, f) : target.FoldSelect(c, t, f);
  }
  llvm::Value *
  FoldExtractValue(llvm::Value *agg,
                   llvm::ArrayRef<unsigned> idxList) const override {
    return asWritten ? plain.FoldExtractValue(agg, idxList)
                     : target.FoldExtractValue(agg, idxList);
  }
  llvm::Value *
  FoldInsertValue(llvm::Value *agg, llvm::Value *val,
                  llvm::ArrayRef<unsigned> idxList) const override {
    return asWritten ? plain.FoldInsertValue(agg, val, idxList)
                     : target.FoldInsertValue(agg, val, idxList);
  }
  llvm::Value *FoldExtractElement(llvm::Value *vec,
                                  llvm::Value *idx) const override {
    return asWritten ? plain.FoldExtractElement(vec, idx)
                     : target.FoldExtractElement(vec, idx);
  }
  llvm::Value *FoldInsertElement(llvm::Value *vec, llvm::Value *newElt,
                                 llvm::Value *idx) const override {
    return asWritten ? plain.FoldInsertElement(vec, newElt, idx)
                     : target.FoldInsertElement(vec, newElt, idx);
  }
  llvm::Value *FoldShuffleVector(llvm::Value *v1, llvm::Value *v2,
                                 llvm::ArrayRef<int> mask) const override {
    return asWritten ? plain.FoldShuffleVector(v1, v2, mask)
                     : target.FoldShuffleVector(v1, v2, mask);
  }
  llvm::Value *FoldCast(llvm::Instruction::CastOps op, llvm::Value *v,
                        llvm::Type *destTy) const override {
    return asWritten ? plain.FoldCast(op, v, destTy)
                     : target.FoldCast(op, v, destTy);
  }
  llvm::Value *
  FoldBinaryIntrinsic(llvm::Intrinsic::ID id, llvm::Value *lhs,
                      llvm::Value *rhs, llvm::Type *ty,
                      llvm::Instruction *fmfSource = nullptr) const override {
    return asWritten ? plain.FoldBinaryIntrinsic(id, lhs, rhs, ty, fmfSource)
                     : target.FoldBinaryIntrinsic(id, lhs, rhs, ty, fmfSource);
  }
  llvm::Value *CreatePointerCast(llvm::Constant *c,
                                 llvm::Type *destTy) const override {
    return asWritten ? plain.CreatePointerCast(c, destTy)
                     : target.CreatePointerCast(c, destTy);
  }
  llvm::Value *
  CreatePointerBitCastOrAddrSpaceCast(llvm::Constant *c,
                                      llvm::Type *destTy) const override {
    return asWritten ? plain.CreatePointerBitCastOrAddrSpaceCast(c, destTy)
                     : target.CreatePointerBitCastOrAddrSpaceCast(c, destTy);
  }

private:
  llvm::TargetFolder target;
  llvm::ConstantFolder plain;
  bool asWritten;
};

using CapturingIRBuilder =
    llvm::IRBuilder<MovedPassFolder, InstructionCapturingInserter>;
} // namespace

InstructionCapturingInserter::CollectionScope::CollectionScope(
    llvm::IRBuilderBase &irBuilder, bool isBuilderCapturing) {

  if (!isBuilderCapturing)
    return;

  auto &capturingIRBuilder = static_cast<CapturingIRBuilder &>(irBuilder);
  inserter = &capturingIRBuilder.getInserter();
  wasEnabled = inserter->enabled;
  if (wasEnabled)
    previouslyCollectedInstructions.swap(inserter->capturedInstructions);
  inserter->setEnabled(true);
}

InstructionCapturingInserter::CollectionScope::~CollectionScope() {
  if (!inserter)
    return;

  previouslyCollectedInstructions.swap(inserter->capturedInstructions);
  // If collection was enabled (likely in another, surrounding scope), keep
  // the instructions collected in this scope.
  if (wasEnabled) {
    llvm::append_range(inserter->capturedInstructions,
                       previouslyCollectedInstructions);
  }
  inserter->setEnabled(wasEnabled);
}

/// Translates the given data layout spec attribute to the LLVM IR data layout.
/// Only integer, float, pointer and endianness entries are currently supported.
static FailureOr<llvm::DataLayout>
translateDataLayout(DataLayoutSpecInterface attribute,
                    const DataLayout &dataLayout,
                    std::optional<Location> loc = std::nullopt) {
  if (!loc)
    loc = UnknownLoc::get(attribute.getContext());

  // Translate the endianness attribute.
  std::string llvmDataLayout;
  llvm::raw_string_ostream layoutStream(llvmDataLayout);
  for (DataLayoutEntryInterface entry : attribute.getEntries()) {
    auto key = llvm::dyn_cast_if_present<StringAttr>(entry.getKey());
    if (!key)
      continue;
    if (key.getValue() == DLTIDialect::kDataLayoutEndiannessKey) {
      auto value = cast<StringAttr>(entry.getValue());
      bool isLittleEndian =
          value.getValue() == DLTIDialect::kDataLayoutEndiannessLittle;
      layoutStream << "-" << (isLittleEndian ? "e" : "E");
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutManglingModeKey) {
      auto value = cast<StringAttr>(entry.getValue());
      layoutStream << "-m:" << value.getValue();
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutProgramMemorySpaceKey) {
      auto value = cast<IntegerAttr>(entry.getValue());
      uint64_t space = value.getValue().getZExtValue();
      // Skip the default address space.
      if (space == 0)
        continue;
      layoutStream << "-P" << space;
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutGlobalMemorySpaceKey) {
      auto value = cast<IntegerAttr>(entry.getValue());
      uint64_t space = value.getValue().getZExtValue();
      // Skip the default address space.
      if (space == 0)
        continue;
      layoutStream << "-G" << space;
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutAllocaMemorySpaceKey) {
      auto value = cast<IntegerAttr>(entry.getValue());
      uint64_t space = value.getValue().getZExtValue();
      // Skip the default address space.
      if (space == 0)
        continue;
      layoutStream << "-A" << space;
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutStackAlignmentKey) {
      auto value = cast<IntegerAttr>(entry.getValue());
      uint64_t alignment = value.getValue().getZExtValue();
      // Skip the default stack alignment.
      if (alignment == 0)
        continue;
      layoutStream << "-S" << alignment;
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutFunctionPointerAlignmentKey) {
      auto value = cast<FunctionPointerAlignmentAttr>(entry.getValue());
      uint64_t alignment = value.getAlignment();
      // Skip the default function pointer alignment.
      if (alignment == 0)
        continue;
      layoutStream << "-F" << (value.getFunctionDependent() ? "n" : "i")
                   << alignment;
      continue;
    }
    if (key.getValue() == DLTIDialect::kDataLayoutLegalIntWidthsKey) {
      layoutStream << "-n";
      llvm::interleave(
          cast<DenseI32ArrayAttr>(entry.getValue()).asArrayRef(), layoutStream,
          [&](int32_t val) { layoutStream << val; }, ":");
      continue;
    }
    emitError(*loc) << "unsupported data layout key " << key;
    return failure();
  }

  // Go through the list of entries to check which types are explicitly
  // specified in entries. Where possible, data layout queries are used instead
  // of directly inspecting the entries.
  for (DataLayoutEntryInterface entry : attribute.getEntries()) {
    auto type = llvm::dyn_cast_if_present<Type>(entry.getKey());
    if (!type)
      continue;
    // Data layout for the index type is irrelevant at this point.
    if (isa<IndexType>(type))
      continue;
    layoutStream << "-";
    LogicalResult result =
        llvm::TypeSwitch<Type, LogicalResult>(type)
            .Case<IntegerType, Float16Type, Float32Type, Float64Type,
                  Float80Type, Float128Type>([&](Type type) -> LogicalResult {
              if (auto intType = dyn_cast<IntegerType>(type)) {
                if (intType.getSignedness() != IntegerType::Signless)
                  return emitError(*loc)
                         << "unsupported data layout for non-signless integer "
                         << intType;
                layoutStream << "i";
              } else {
                layoutStream << "f";
              }
              uint64_t size = dataLayout.getTypeSizeInBits(type);
              uint64_t abi = dataLayout.getTypeABIAlignment(type) * 8u;
              uint64_t preferred =
                  dataLayout.getTypePreferredAlignment(type) * 8u;
              layoutStream << size << ":" << abi;
              if (abi != preferred)
                layoutStream << ":" << preferred;
              return success();
            })
            .Case([&](LLVMPointerType type) {
              layoutStream << "p" << type.getAddressSpace() << ":";
              uint64_t size = dataLayout.getTypeSizeInBits(type);
              uint64_t abi = dataLayout.getTypeABIAlignment(type) * 8u;
              uint64_t preferred =
                  dataLayout.getTypePreferredAlignment(type) * 8u;
              uint64_t index = *dataLayout.getTypeIndexBitwidth(type);
              layoutStream << size << ":" << abi << ":" << preferred << ":"
                           << index;
              return success();
            })
            .Default([loc](Type type) {
              return emitError(*loc)
                     << "unsupported type in data layout: " << type;
            });
    if (failed(result))
      return failure();
  }
  StringRef layoutSpec(llvmDataLayout);
  layoutSpec.consume_front("-");

  return llvm::DataLayout(layoutSpec);
}

/// Builds a constant of a sequential LLVM type `type`, potentially containing
/// other sequential types recursively, from the individual constant values
/// provided in `constants`. `shape` contains the number of elements in nested
/// sequential types. Reports errors at `loc` and returns nullptr on error.
static llvm::Constant *
buildSequentialConstant(ArrayRef<llvm::Constant *> &constants,
                        ArrayRef<int64_t> shape, llvm::Type *type,
                        Location loc) {
  if (shape.empty()) {
    llvm::Constant *result = constants.front();
    constants = constants.drop_front();
    return result;
  }

  llvm::Type *elementType;
  if (auto *arrayTy = dyn_cast<llvm::ArrayType>(type)) {
    elementType = arrayTy->getElementType();
  } else if (auto *vectorTy = dyn_cast<llvm::VectorType>(type)) {
    elementType = vectorTy->getElementType();
  } else {
    emitError(loc) << "expected sequential LLVM types wrapping a scalar";
    return nullptr;
  }

  SmallVector<llvm::Constant *, 8> nested;
  nested.reserve(shape.front());
  for (int64_t i = 0; i < shape.front(); ++i) {
    nested.push_back(buildSequentialConstant(constants, shape.drop_front(),
                                             elementType, loc));
    if (!nested.back())
      return nullptr;
  }

  if (shape.size() == 1 && type->isVectorTy())
    return llvm::ConstantVector::get(nested);
  return llvm::ConstantArray::get(
      llvm::ArrayType::get(elementType, shape.front()), nested);
}

/// Returns the first non-sequential type nested in sequential types.
static llvm::Type *getInnermostElementType(llvm::Type *type) {
  do {
    if (auto *arrayTy = dyn_cast<llvm::ArrayType>(type)) {
      type = arrayTy->getElementType();
    } else if (auto *vectorTy = dyn_cast<llvm::VectorType>(type)) {
      type = vectorTy->getElementType();
    } else {
      return type;
    }
  } while (true);
}

/// Convert a dense elements attribute to an LLVM IR constant using its raw data
/// storage if possible. This supports elements attributes of tensor or vector
/// type and avoids constructing separate objects for individual values of the
/// innermost dimension. Constants for other dimensions are still constructed
/// recursively. Returns null if constructing from raw data is not supported for
/// this type, e.g., element type is not a power-of-two-sized primitive. Reports
/// other errors at `loc`.
static llvm::Constant *
convertDenseElementsAttr(Location loc, DenseElementsAttr denseElementsAttr,
                         llvm::Type *llvmType,
                         const ModuleTranslation &moduleTranslation) {
  if (!denseElementsAttr)
    return nullptr;

  llvm::Type *innermostLLVMType = getInnermostElementType(llvmType);
  if (!llvm::ConstantDataSequential::isElementTypeCompatible(innermostLLVMType))
    return nullptr;

  ShapedType type = denseElementsAttr.getType();
  if (type.getNumElements() == 0)
    return nullptr;

  // Check that the raw data size matches what is expected for the scalar size.
  // TODO: in theory, we could repack the data here to keep constructing from
  // raw data.
  // TODO: we may also need to consider endianness when cross-compiling to an
  // architecture where it is different.
  int64_t elementByteSize = denseElementsAttr.getRawData().size() /
                            denseElementsAttr.getNumElements();
  if (8 * elementByteSize != innermostLLVMType->getScalarSizeInBits())
    return nullptr;

  // Compute the shape of all dimensions but the innermost. Note that the
  // innermost dimension may be that of the vector element type.
  bool hasVectorElementType = isa<VectorType>(type.getElementType());
  int64_t numAggregates =
      denseElementsAttr.getNumElements() /
      (hasVectorElementType ? 1
                            : denseElementsAttr.getType().getShape().back());
  ArrayRef<int64_t> outerShape = type.getShape();
  if (!hasVectorElementType)
    outerShape = outerShape.drop_back();

  // Handle the case of vector splat, LLVM has special support for it.
  if (denseElementsAttr.isSplat() &&
      (isa<VectorType>(type) || hasVectorElementType)) {
    llvm::Constant *splatValue = LLVM::detail::getLLVMConstant(
        innermostLLVMType, denseElementsAttr.getSplatValue<Attribute>(), loc,
        moduleTranslation);
    llvm::Constant *splatVector =
        llvm::ConstantDataVector::getSplat(0, splatValue);
    SmallVector<llvm::Constant *> constants(numAggregates, splatVector);
    ArrayRef<llvm::Constant *> constantsRef = constants;
    return buildSequentialConstant(constantsRef, outerShape, llvmType, loc);
  }
  if (denseElementsAttr.isSplat())
    return nullptr;

  // In case of non-splat, create a constructor for the innermost constant from
  // a piece of raw data.
  std::function<llvm::Constant *(StringRef)> buildCstData;
  if (isa<TensorType>(type)) {
    auto vectorElementType = dyn_cast<VectorType>(type.getElementType());
    if (vectorElementType && vectorElementType.getRank() == 1) {
      buildCstData = [&](StringRef data) {
        return llvm::ConstantDataVector::getRaw(
            data, vectorElementType.getShape().back(), innermostLLVMType);
      };
    } else if (!vectorElementType) {
      buildCstData = [&](StringRef data) {
        return llvm::ConstantDataArray::getRaw(data, type.getShape().back(),
                                               innermostLLVMType);
      };
    }
  } else if (isa<VectorType>(type)) {
    buildCstData = [&](StringRef data) {
      return llvm::ConstantDataVector::getRaw(data, type.getShape().back(),
                                              innermostLLVMType);
    };
  }
  if (!buildCstData)
    return nullptr;

  // Create innermost constants and defer to the default constant creation
  // mechanism for other dimensions.
  SmallVector<llvm::Constant *> constants;
  int64_t aggregateSize = denseElementsAttr.getType().getShape().back() *
                          (innermostLLVMType->getScalarSizeInBits() / 8);
  constants.reserve(numAggregates);
  for (unsigned i = 0; i < numAggregates; ++i) {
    StringRef data(denseElementsAttr.getRawData().data() + i * aggregateSize,
                   aggregateSize);
    constants.push_back(buildCstData(data));
  }

  ArrayRef<llvm::Constant *> constantsRef = constants;
  return buildSequentialConstant(constantsRef, outerShape, llvmType, loc);
}

/// Convert a dense resource elements attribute to an LLVM IR constant using its
/// raw data storage if possible. This supports elements attributes of tensor or
/// vector type and avoids constructing separate objects for individual values
/// of the innermost dimension. Constants for other dimensions are still
/// constructed recursively. Returns nullptr on failure and emits errors at
/// `loc`.
static llvm::Constant *convertDenseResourceElementsAttr(
    Location loc, DenseResourceElementsAttr denseResourceAttr,
    llvm::Type *llvmType, const ModuleTranslation &moduleTranslation) {
  assert(denseResourceAttr && "expected non-null attribute");

  llvm::Type *innermostLLVMType = getInnermostElementType(llvmType);
  if (!llvm::ConstantDataSequential::isElementTypeCompatible(
          innermostLLVMType)) {
    emitError(loc, "no known conversion for innermost element type");
    return nullptr;
  }

  ShapedType type = denseResourceAttr.getType();
  assert(type.getNumElements() > 0 && "Expected non-empty elements attribute");

  AsmResourceBlob *blob = denseResourceAttr.getRawHandle().getBlob();
  if (!blob) {
    emitError(loc, "resource does not exist");
    return nullptr;
  }

  ArrayRef<char> rawData = blob->getData();

  // Check that the raw data size matches what is expected for the scalar size.
  // TODO: in theory, we could repack the data here to keep constructing from
  // raw data.
  // TODO: we may also need to consider endianness when cross-compiling to an
  // architecture where it is different.
  int64_t numElements = denseResourceAttr.getType().getNumElements();
  int64_t elementByteSize = rawData.size() / numElements;
  if (8 * elementByteSize != innermostLLVMType->getScalarSizeInBits()) {
    emitError(loc, "raw data size does not match element type size");
    return nullptr;
  }

  // Compute the shape of all dimensions but the innermost. Note that the
  // innermost dimension may be that of the vector element type.
  bool hasVectorElementType = isa<VectorType>(type.getElementType());
  int64_t numAggregates =
      numElements / (hasVectorElementType
                         ? 1
                         : denseResourceAttr.getType().getShape().back());
  ArrayRef<int64_t> outerShape = type.getShape();
  if (!hasVectorElementType)
    outerShape = outerShape.drop_back();

  // Create a constructor for the innermost constant from a piece of raw data.
  std::function<llvm::Constant *(StringRef)> buildCstData;
  if (isa<TensorType>(type)) {
    auto vectorElementType = dyn_cast<VectorType>(type.getElementType());
    if (vectorElementType && vectorElementType.getRank() == 1) {
      buildCstData = [&](StringRef data) {
        return llvm::ConstantDataVector::getRaw(
            data, vectorElementType.getShape().back(), innermostLLVMType);
      };
    } else if (!vectorElementType) {
      buildCstData = [&](StringRef data) {
        return llvm::ConstantDataArray::getRaw(data, type.getShape().back(),
                                               innermostLLVMType);
      };
    }
  } else if (isa<VectorType>(type)) {
    buildCstData = [&](StringRef data) {
      return llvm::ConstantDataVector::getRaw(data, type.getShape().back(),
                                              innermostLLVMType);
    };
  }
  if (!buildCstData) {
    emitError(loc, "unsupported dense_resource type");
    return nullptr;
  }

  // Create innermost constants and defer to the default constant creation
  // mechanism for other dimensions.
  SmallVector<llvm::Constant *> constants;
  int64_t aggregateSize = denseResourceAttr.getType().getShape().back() *
                          (innermostLLVMType->getScalarSizeInBits() / 8);
  constants.reserve(numAggregates);
  for (unsigned i = 0; i < numAggregates; ++i) {
    StringRef data(rawData.data() + i * aggregateSize, aggregateSize);
    constants.push_back(buildCstData(data));
  }

  ArrayRef<llvm::Constant *> constantsRef = constants;
  return buildSequentialConstant(constantsRef, outerShape, llvmType, loc);
}

/// Create an LLVM IR constant of `llvmType` from the MLIR attribute `attr`.
/// This currently supports integer, floating point, splat and dense element
/// attributes and combinations thereof. Also, an array attribute with two
/// elements is supported to represent a complex constant.  In case of error,
/// report it to `loc` and return nullptr.
llvm::Constant *mlir::LLVM::detail::getLLVMConstant(
    llvm::Type *llvmType, Attribute attr, Location loc,
    const ModuleTranslation &moduleTranslation) {
  if (!attr || isa<UndefAttr>(attr))
    return llvm::UndefValue::get(llvmType);
  if (isa<ZeroAttr>(attr))
    return llvm::Constant::getNullValue(llvmType);
  if (auto *structType = dyn_cast<::llvm::StructType>(llvmType)) {
    auto arrayAttr = dyn_cast<ArrayAttr>(attr);
    if (!arrayAttr) {
      emitError(loc, "expected an array attribute for a struct constant");
      return nullptr;
    }
    SmallVector<llvm::Constant *> structElements;
    structElements.reserve(structType->getNumElements());
    for (auto [elemType, elemAttr] :
         zip_equal(structType->elements(), arrayAttr)) {
      llvm::Constant *element =
          getLLVMConstant(elemType, elemAttr, loc, moduleTranslation);
      if (!element)
        return nullptr;
      structElements.push_back(element);
    }
    return llvm::ConstantStruct::get(structType, structElements);
  }
  // For integer types, we allow a mismatch in sizes as the index type in
  // MLIR might have a different size than the index type in the LLVM module.
  if (auto intAttr = dyn_cast<IntegerAttr>(attr)) {
    // If the attribute is an unsigned integer or a 1-bit integer, zero-extend
    // the value to the bit width of the LLVM type. Otherwise, sign-extend.
    auto intTy = dyn_cast<IntegerType>(intAttr.getType());
    APInt value;
    if (intTy && (intTy.isUnsigned() || intTy.getWidth() == 1))
      value = intAttr.getValue().zextOrTrunc(llvmType->getIntegerBitWidth());
    else
      value = intAttr.getValue().sextOrTrunc(llvmType->getIntegerBitWidth());
    return llvm::ConstantInt::get(llvmType, value);
  }
  if (auto floatAttr = dyn_cast<FloatAttr>(attr)) {
    const llvm::fltSemantics &sem = floatAttr.getValue().getSemantics();
    // Special case for 8-bit floats, which are represented by integers due to
    // the lack of native fp8 types in LLVM at the moment. Additionally, handle
    // targets (like AMDGPU) that don't implement bfloat and convert all bfloats
    // to i16.
    unsigned floatWidth = APFloat::getSizeInBits(sem);
    if (llvmType->isIntegerTy(floatWidth))
      return llvm::ConstantInt::get(llvmType,
                                    floatAttr.getValue().bitcastToAPInt());
    if (llvmType !=
        llvm::Type::getFloatingPointTy(llvmType->getContext(),
                                       floatAttr.getValue().getSemantics())) {
      emitError(loc, "FloatAttr does not match expected type of the constant");
      return nullptr;
    }
    return llvm::ConstantFP::get(llvmType, floatAttr.getValue());
  }
  if (auto funcAttr = dyn_cast<FlatSymbolRefAttr>(attr))
    return llvm::ConstantExpr::getBitCast(
        moduleTranslation.lookupFunction(funcAttr.getValue()), llvmType);
  if (auto splatAttr = dyn_cast<SplatElementsAttr>(attr)) {
    llvm::Type *elementType;
    uint64_t numElements;
    bool isScalable = false;
    if (auto *arrayTy = dyn_cast<llvm::ArrayType>(llvmType)) {
      elementType = arrayTy->getElementType();
      numElements = arrayTy->getNumElements();
    } else if (auto *fVectorTy = dyn_cast<llvm::FixedVectorType>(llvmType)) {
      elementType = fVectorTy->getElementType();
      numElements = fVectorTy->getNumElements();
    } else if (auto *sVectorTy = dyn_cast<llvm::ScalableVectorType>(llvmType)) {
      elementType = sVectorTy->getElementType();
      numElements = sVectorTy->getMinNumElements();
      isScalable = true;
    } else {
      llvm_unreachable("unrecognized constant vector type");
    }
    // Splat value is a scalar. Extract it only if the element type is not
    // another sequence type. The recursion terminates because each step removes
    // one outer sequential type.
    bool elementTypeSequential =
        isa<llvm::ArrayType, llvm::VectorType>(elementType);
    llvm::Constant *child = getLLVMConstant(
        elementType,
        elementTypeSequential ? splatAttr
                              : splatAttr.getSplatValue<Attribute>(),
        loc, moduleTranslation);
    if (!child)
      return nullptr;
    if (llvmType->isVectorTy())
      return llvm::ConstantVector::getSplat(
          llvm::ElementCount::get(numElements, /*Scalable=*/isScalable), child);
    if (llvmType->isArrayTy()) {
      auto *arrayType = llvm::ArrayType::get(elementType, numElements);
      if (child->isZeroValue() && !elementType->isFPOrFPVectorTy()) {
        return llvm::ConstantAggregateZero::get(arrayType);
      }
      if (llvm::ConstantDataSequential::isElementTypeCompatible(elementType)) {
        // TODO: Handle all compatible types. This code only handles integer.
        if (isa<llvm::IntegerType>(elementType)) {
          if (llvm::ConstantInt *ci = dyn_cast<llvm::ConstantInt>(child)) {
            if (ci->getBitWidth() == 8) {
              SmallVector<int8_t> constants(numElements, ci->getZExtValue());
              return llvm::ConstantDataArray::get(elementType->getContext(),
                                                  constants);
            }
            if (ci->getBitWidth() == 16) {
              SmallVector<int16_t> constants(numElements, ci->getZExtValue());
              return llvm::ConstantDataArray::get(elementType->getContext(),
                                                  constants);
            }
            if (ci->getBitWidth() == 32) {
              SmallVector<int32_t> constants(numElements, ci->getZExtValue());
              return llvm::ConstantDataArray::get(elementType->getContext(),
                                                  constants);
            }
            if (ci->getBitWidth() == 64) {
              SmallVector<int64_t> constants(numElements, ci->getZExtValue());
              return llvm::ConstantDataArray::get(elementType->getContext(),
                                                  constants);
            }
          }
        }
      }
      // std::vector is used here to accomodate large number of elements that
      // exceed SmallVector capacity.
      std::vector<llvm::Constant *> constants(numElements, child);
      return llvm::ConstantArray::get(arrayType, constants);
    }
  }

  // Try using raw elements data if possible.
  if (llvm::Constant *result =
          convertDenseElementsAttr(loc, dyn_cast<DenseElementsAttr>(attr),
                                   llvmType, moduleTranslation)) {
    return result;
  }

  if (auto denseResourceAttr = dyn_cast<DenseResourceElementsAttr>(attr)) {
    return convertDenseResourceElementsAttr(loc, denseResourceAttr, llvmType,
                                            moduleTranslation);
  }

  // Fall back to element-by-element construction otherwise.
  if (auto elementsAttr = dyn_cast<ElementsAttr>(attr)) {
    assert(elementsAttr.getShapedType().hasStaticShape());
    assert(!elementsAttr.getShapedType().getShape().empty() &&
           "unexpected empty elements attribute shape");

    SmallVector<llvm::Constant *, 8> constants;
    constants.reserve(elementsAttr.getNumElements());
    llvm::Type *innermostType = getInnermostElementType(llvmType);
    for (auto n : elementsAttr.getValues<Attribute>()) {
      constants.push_back(
          getLLVMConstant(innermostType, n, loc, moduleTranslation));
      if (!constants.back())
        return nullptr;
    }
    ArrayRef<llvm::Constant *> constantsRef = constants;
    llvm::Constant *result = buildSequentialConstant(
        constantsRef, elementsAttr.getShapedType().getShape(), llvmType, loc);
    assert(constantsRef.empty() && "did not consume all elemental constants");
    return result;
  }

  if (auto stringAttr = dyn_cast<StringAttr>(attr)) {
    return llvm::ConstantDataArray::get(moduleTranslation.getLLVMContext(),
                                        ArrayRef<char>{stringAttr.getValue()});
  }

  // Handle arrays of structs that cannot be represented as DenseElementsAttr
  // in MLIR.
  if (auto arrayAttr = dyn_cast<ArrayAttr>(attr)) {
    if (auto *arrayTy = dyn_cast<llvm::ArrayType>(llvmType)) {
      llvm::Type *elementType = arrayTy->getElementType();
      Attribute previousElementAttr;
      llvm::Constant *elementCst = nullptr;
      SmallVector<llvm::Constant *> constants;
      constants.reserve(arrayTy->getNumElements());
      for (Attribute elementAttr : arrayAttr) {
        // Arrays with a single value or with repeating values are quite common.
        // Short-circuit the translation when the element value is the same as
        // the previous one.
        if (!previousElementAttr || previousElementAttr != elementAttr) {
          previousElementAttr = elementAttr;
          elementCst =
              getLLVMConstant(elementType, elementAttr, loc, moduleTranslation);
          if (!elementCst)
            return nullptr;
        }
        constants.push_back(elementCst);
      }
      return llvm::ConstantArray::get(arrayTy, constants);
    }
  }

  emitError(loc, "unsupported constant value");
  return nullptr;
}

ModuleTranslation::ModuleTranslation(Operation *module,
                                     std::unique_ptr<llvm::Module> llvmModule)
    : mlirModule(module), llvmModule(std::move(llvmModule)),
      debugTranslation(
          std::make_unique<DebugTranslation>(module, *this->llvmModule)),
      loopAnnotationTranslation(std::make_unique<LoopAnnotationTranslation>(
          *this, *this->llvmModule)),
      typeTranslator(this->llvmModule->getContext()),
      iface(module->getContext()) {
  assert(satisfiesLLVMModule(mlirModule) &&
         "mlirModule should honor LLVM's module semantics.");
}

ModuleTranslation::~ModuleTranslation() {
  if (ompBuilder && !ompBuilder->isFinalized())
    ompBuilder->finalize();
}

void ModuleTranslation::forgetMapping(Region &region) {
  SmallVector<Region *> toProcess;
  toProcess.push_back(&region);
  while (!toProcess.empty()) {
    Region *current = toProcess.pop_back_val();
    for (Block &block : *current) {
      blockMapping.erase(&block);
      for (Value arg : block.getArguments())
        valueMapping.erase(arg);
      for (Operation &op : block) {
        for (Value value : op.getResults())
          valueMapping.erase(value);
        if (op.hasSuccessors())
          branchMapping.erase(&op);
        if (isa<LLVM::GlobalOp>(op))
          globalsMapping.erase(&op);
        if (isa<LLVM::AliasOp>(op))
          aliasesMapping.erase(&op);
        if (isa<LLVM::IFuncOp>(op))
          ifuncMapping.erase(&op);
        if (isa<LLVM::CallOp>(op))
          callMapping.erase(&op);
        llvm::append_range(
            toProcess,
            llvm::map_range(op.getRegions(), [](Region &r) { return &r; }));
      }
    }
  }
}

/// Get the SSA value passed to the current block from the terminator operation
/// of its predecessor.
static Value getPHISourceValue(Block *current, Block *pred,
                               unsigned numArguments, unsigned index) {
  Operation &terminator = *pred->getTerminator();
  if (auto branch = dyn_cast<BranchOpInterface>(terminator)) {
#ifndef NDEBUG
    llvm::SmallPtrSet<Block *, 4> seenSuccessors;
    for (unsigned i = 0, e = terminator.getNumSuccessors(); i < e; ++i) {
      Block *successor = terminator.getSuccessor(i);
      SuccessorOperands successorOperands = branch.getSuccessorOperands(i);
      assert(
          (!seenSuccessors.contains(successor) || successorOperands.empty()) &&
          "successors with arguments in LLVM branches must be different "
          "blocks");
      seenSuccessors.insert(successor);
    }
#endif

    for (unsigned i = 0, e = terminator.getNumSuccessors(); i < e; ++i) {
      if (terminator.getSuccessor(i) != current)
        continue;
      SuccessorOperands successorOperands = branch.getSuccessorOperands(i);
      if (successorOperands.size() <= index ||
          successorOperands.isOperandProduced(index)) {
        assert(index < terminator.getNumResults() &&
               "produced successor operand must map to an op result");
        return terminator.getResult(index);
      }
      return successorOperands[index];
    }
  }

  if (auto callBrOp = dyn_cast<LLVM::CallBrOp>(terminator)) {
    for (unsigned i = 0, e = callBrOp->getNumSuccessors(); i < e; ++i)
      if (callBrOp->getSuccessor(i) == current)
        return callBrOp.getSuccessorOperands(i)[index];
  }

  if (auto invokeOp = dyn_cast<LLVM::InvokeOp>(terminator)) {
    return invokeOp.getNormalDest() == current
               ? invokeOp.getNormalDestOperands()[index]
               : invokeOp.getUnwindDestOperands()[index];
  }

  llvm_unreachable(
      "only branch, switch, invoke or callbr operations can be terminators "
      "of a block that has successors");
}

/// LLVM's fast-math flags of `flags`.
static llvm::FastMathFlags convertFastmathFlagsToLLVM(FastmathFlags flags) {
  llvm::FastMathFlags result;
  result.setNoNaNs(bitEnumContainsAll(flags, FastmathFlags::nnan));
  result.setNoInfs(bitEnumContainsAll(flags, FastmathFlags::ninf));
  result.setNoSignedZeros(bitEnumContainsAll(flags, FastmathFlags::nsz));
  result.setAllowReciprocal(bitEnumContainsAll(flags, FastmathFlags::arcp));
  result.setAllowContract(bitEnumContainsAll(flags, FastmathFlags::contract));
  result.setApproxFunc(bitEnumContainsAll(flags, FastmathFlags::afn));
  result.setAllowReassoc(bitEnumContainsAll(flags, FastmathFlags::reassoc));
  return result;
}

/// Connect the PHI nodes to the results of preceding blocks.
void mlir::LLVM::detail::connectPHINodes(Region &region,
                                         const ModuleTranslation &state) {
  // Skip the first block, it cannot be branched to and its arguments correspond
  // to the arguments of the LLVM function.
  DenseMap<Block *, unsigned> blockIndex;
  for (Block &bb : llvm::drop_begin(region)) {
    llvm::BasicBlock *llvmBB = state.lookupBlock(&bb);
    auto phis = llvmBB->phis();
    auto numArguments = bb.getNumArguments();
    assert(numArguments == std::distance(phis.begin(), phis.end()));
    if (numArguments == 0)
      continue;
    // The incoming edges in the order `llvm.phi_positions` records, and
    // otherwise in reverse block order, each terminator's successors last to
    // first. See `LLVMDialect::getPhiPositionsAttrName`.
    struct Edge {
      Block *pred;
      unsigned blockIndex;
      unsigned successor;
      int64_t position;
      DenseI32ArrayAttr argPositions;
    };
    SmallVector<Edge> edges;
    for (BlockOperand &use : bb.getUses()) {
      Operation *owner = use.getOwner();
      int64_t position = std::numeric_limits<int64_t>::max();
      if (auto attr = owner->getAttrOfType<DenseI32ArrayAttr>(
              LLVMDialect::getPhiPositionsAttrName());
          attr && use.getOperandNumber() < attr.size() &&
          attr[use.getOperandNumber()] >= 0)
        position = attr[use.getOperandNumber()];
      DenseI32ArrayAttr argPositions;
      if (auto attr = owner->getAttrOfType<ArrayAttr>(
              LLVMDialect::getPhiArgPositionsAttrName());
          attr && use.getOperandNumber() < attr.size())
        argPositions =
            dyn_cast<DenseI32ArrayAttr>(attr[use.getOperandNumber()]);
      edges.push_back({owner->getBlock(), 0, use.getOperandNumber(), position,
                       argPositions});
    }
    if (edges.size() > 1) {
      if (blockIndex.empty())
        for (auto [i, block] : llvm::enumerate(region))
          blockIndex[&block] = i;
      for (Edge &edge : edges)
        edge.blockIndex = blockIndex.lookup(edge.pred);
      llvm::stable_sort(edges, [](const Edge &a, const Edge &b) {
        if (a.position != b.position)
          return a.position < b.position;
        return std::make_pair(a.blockIndex, a.successor) >
               std::make_pair(b.blockIndex, b.successor);
      });
    }
    // The phis' fast-math flags, which every edge into the block records.
    ArrayAttr fastmath;
    for (const Edge &edge : edges)
      if (auto perSuccessor =
              edge.pred->getTerminator()->getAttrOfType<ArrayAttr>(
                  LLVMDialect::getPhiFastmathAttrName());
          perSuccessor && edge.successor < perSuccessor.size())
        if ((fastmath = dyn_cast<ArrayAttr>(perSuccessor[edge.successor])))
          break;
    for (auto [index, phiNode] : llvm::enumerate(phis)) {
      if (fastmath && index < fastmath.size() &&
          isa<llvm::FPMathOperator>(&phiNode))
        if (auto flags = dyn_cast<FastmathFlagsAttr>(fastmath[index]))
          phiNode.setFastMathFlags(
              convertFastmathFlagsToLLVM(flags.getValue()));
      // A phi whose position every edge gives (`llvm.phi_arg_positions`)
      // has an incoming order of its own.
      SmallVector<std::pair<int32_t, const Edge *>> own;
      for (const Edge &edge : edges) {
        if (!edge.argPositions || index >= edge.argPositions.size() ||
            edge.argPositions[index] < 0)
          break;
        own.emplace_back(edge.argPositions[index], &edge);
      }
      SmallVector<const Edge *> order;
      if (own.size() == edges.size() && !own.empty()) {
        llvm::stable_sort(own, llvm::less_first());
        for (auto &entry : own)
          order.push_back(entry.second);
      } else {
        for (const Edge &edge : edges)
          order.push_back(&edge);
      }
      for (const Edge *edgePtr : order) {
        const Edge &edge = *edgePtr;
        Block *pred = edge.pred;
        // Find the LLVM IR block that contains the converted terminator
        // instruction and use it in the PHI node. Note that this block is not
        // necessarily the same as state.lookupBlock(pred), some operations
        // (in particular, OpenMP operations using OpenMPIRBuilder) may have
        // split the blocks.
        llvm::Instruction *terminator =
            state.lookupBranch(pred->getTerminator());
        assert(terminator && "missing the mapping for a terminator");
        llvm::Value *incoming = state.lookupValue(
            getPHISourceValue(&bb, pred, numArguments, index));
        // When CIR-to-LLVM lowering produces block arguments whose LLVM IR
        // types diverge from the incoming values (e.g., a coerced i64 vs
        // ptr, or integer width mismatches from ABI coercion), insert a
        // cast so the PHI node is well-formed.
        if (incoming->getType() != phiNode.getType()) {
          llvm::IRBuilder<> builder(terminator);
          llvm::Type *phiTy = phiNode.getType();
          llvm::Type *incTy = incoming->getType();
          if (incTy->isPointerTy() && phiTy->isIntegerTy())
            incoming = builder.CreatePtrToInt(incoming, phiTy);
          else if (incTy->isIntegerTy() && phiTy->isPointerTy())
            incoming = builder.CreateIntToPtr(incoming, phiTy);
          else if (incTy->isIntegerTy() && phiTy->isIntegerTy())
            incoming = builder.CreateZExtOrTrunc(incoming, phiTy);
          else if (incTy->isFloatingPointTy() && phiTy->isFloatingPointTy())
            incoming = builder.CreateFPCast(incoming, phiTy);
          else
            incoming = builder.CreateBitCast(incoming, phiTy);
        }
        phiNode.addIncoming(incoming, terminator->getParent());
      }
    }
  }
}

llvm::CallInst *mlir::LLVM::detail::createIntrinsicCall(
    llvm::IRBuilderBase &builder, llvm::Intrinsic::ID intrinsic,
    ArrayRef<llvm::Value *> args, ArrayRef<llvm::Type *> tys) {
  return builder.CreateIntrinsic(intrinsic, tys, args);
}

llvm::CallInst *mlir::LLVM::detail::createIntrinsicCall(
    llvm::IRBuilderBase &builder, llvm::Intrinsic::ID intrinsic,
    llvm::Type *retTy, ArrayRef<llvm::Value *> args) {
  return builder.CreateIntrinsic(retTy, intrinsic, args);
}

llvm::CallInst *mlir::LLVM::detail::createIntrinsicCall(
    llvm::IRBuilderBase &builder, ModuleTranslation &moduleTranslation,
    Operation *intrOp, llvm::Intrinsic::ID intrinsic, unsigned numResults,
    ArrayRef<unsigned> overloadedResults, ArrayRef<unsigned> overloadedOperands,
    ArrayRef<unsigned> immArgPositions,
    ArrayRef<StringLiteral> immArgAttrNames) {
  assert(immArgPositions.size() == immArgAttrNames.size() &&
         "LLVM `immArgPositions` and MLIR `immArgAttrNames` should have equal "
         "length");

  SmallVector<llvm::OperandBundleDef> opBundles;
  size_t numOpBundleOperands = 0;
  auto opBundleSizesAttr = cast_if_present<DenseI32ArrayAttr>(
      intrOp->getAttr(LLVMDialect::getOpBundleSizesAttrName()));
  auto opBundleTagsAttr = cast_if_present<ArrayAttr>(
      intrOp->getAttr(LLVMDialect::getOpBundleTagsAttrName()));

  if (opBundleSizesAttr && opBundleTagsAttr) {
    ArrayRef<int> opBundleSizes = opBundleSizesAttr.asArrayRef();
    assert(opBundleSizes.size() == opBundleTagsAttr.size() &&
           "operand bundles and tags do not match");

    numOpBundleOperands = llvm::sum_of(opBundleSizes);
    assert(numOpBundleOperands <= intrOp->getNumOperands() &&
           "operand bundle operands is more than the number of operands");

    ValueRange operands = intrOp->getOperands().take_back(numOpBundleOperands);
    size_t nextOperandIdx = 0;
    opBundles.reserve(opBundleSizesAttr.size());

    for (auto [opBundleTagAttr, bundleSize] :
         llvm::zip(opBundleTagsAttr, opBundleSizes)) {
      auto bundleTag = cast<StringAttr>(opBundleTagAttr).str();
      auto bundleOperands = moduleTranslation.lookupValues(
          operands.slice(nextOperandIdx, bundleSize));
      opBundles.emplace_back(std::move(bundleTag), std::move(bundleOperands));
      nextOperandIdx += bundleSize;
    }
  }

  // Map operands and attributes to LLVM values.
  auto opOperands = intrOp->getOperands().drop_back(numOpBundleOperands);
  auto operands = moduleTranslation.lookupValues(opOperands);
  SmallVector<llvm::Value *> args(immArgPositions.size() + operands.size());
  for (auto [immArgPos, immArgName] :
       llvm::zip(immArgPositions, immArgAttrNames)) {
    auto attr = llvm::cast<TypedAttr>(intrOp->getAttr(immArgName));
    assert(attr.getType().isIntOrFloat() && "expected int or float immarg");
    auto *type = moduleTranslation.convertType(attr.getType());
    args[immArgPos] = LLVM::detail::getLLVMConstant(
        type, attr, intrOp->getLoc(), moduleTranslation);
  }
  unsigned opArg = 0;
  for (auto &arg : args) {
    if (!arg)
      arg = operands[opArg++];
  }

  // Resolve overloaded intrinsic declaration.
  SmallVector<llvm::Type *> overloadedTypes;
  for (unsigned overloadedResultIdx : overloadedResults) {
    if (numResults > 1) {
      // More than one result is mapped to an LLVM struct.
      overloadedTypes.push_back(moduleTranslation.convertType(
          llvm::cast<LLVM::LLVMStructType>(intrOp->getResult(0).getType())
              .getBody()[overloadedResultIdx]));
    } else {
      overloadedTypes.push_back(
          moduleTranslation.convertType(intrOp->getResult(0).getType()));
    }
  }
  for (unsigned overloadedOperandIdx : overloadedOperands)
    overloadedTypes.push_back(args[overloadedOperandIdx]->getType());
  llvm::Module *module = builder.GetInsertBlock()->getModule();
  llvm::Function *llvmIntr = llvm::Intrinsic::getOrInsertDeclaration(
      module, intrinsic, overloadedTypes);

  return builder.CreateCall(llvmIntr, args, opBundles);
}

/// Given a single MLIR operation, create the corresponding LLVM IR operation
/// using the `builder`.
LogicalResult ModuleTranslation::convertOperation(Operation &op,
                                                  llvm::IRBuilderBase &builder,
                                                  bool recordInsertions) {
  const LLVMTranslationDialectInterface *opIface = iface.getInterfaceFor(&op);
  if (!opIface)
    return op.emitError("cannot be converted to LLVM IR: missing "
                        "`LLVMTranslationDialectInterface` registration for "
                        "dialect for op: ")
           << op.getName();

  InstructionCapturingInserter::CollectionScope scope(builder,
                                                      recordInsertions);
  // An operation whose constant operands came from a pass replacing an
  // instruction's operand is an instruction in LLVM IR: build it without
  // folding, at the same place and location.
  if (op.hasAttr(LLVMDialect::getNoFoldAttrName())) {
    llvm::BasicBlock *block = builder.GetInsertBlock();
    llvm::BasicBlock::iterator insertPoint = builder.GetInsertPoint();
    // The instruction before the insertion point, so that the instructions
    // the conversion makes can be found and given the op's dialect
    // attributes (its profile, for one) as on the folding path.
    llvm::Instruction *before =
        insertPoint == block->begin() ? nullptr : &*std::prev(insertPoint);
    llvm::IRBuilder<llvm::NoFolder> noFolder(builder.getContext());
    noFolder.SetInsertPoint(block, insertPoint);
    noFolder.SetCurrentDebugLocation(builder.getCurrentDebugLocation());
    if (failed(opIface->convertOperation(&op, noFolder, *this)))
      return op.emitError("LLVM Translation failed for operation: ")
             << op.getName();
    SmallVector<llvm::Instruction *> created;
    for (auto it = before ? std::next(before->getIterator()) : block->begin();
         it != insertPoint; ++it)
      created.push_back(&*it);
    if (auto iface = dyn_cast<AnnotationOpInterface>(&op))
      setAnnotationMetadata(iface, created);
    return convertDialectAttributes(&op, created);
  }
  if (failed(opIface->convertOperation(&op, builder, *this)))
    return op.emitError("LLVM Translation failed for operation: ")
           << op.getName();

  // Keyed on the interface, and given the instructions the op produced, because
  // a carrier such as llvm.store has no result to look the instruction up by.
  if (auto iface = dyn_cast<AnnotationOpInterface>(&op))
    setAnnotationMetadata(iface, scope.getCapturedInstructions());

  return convertDialectAttributes(&op, scope.getCapturedInstructions());
}

/// Convert block to LLVM IR.  Unless `ignoreArguments` is set, emit PHI nodes
/// to define values corresponding to the MLIR block arguments.  These nodes
/// are not connected to the source basic blocks, which may not exist yet.  Uses
/// `builder` to construct the LLVM IR. Expects the LLVM IR basic block to have
/// been created for `bb` and included in the block mapping.  Inserts new
/// instructions at the end of the block and leaves `builder` in a state
/// suitable for further insertion into the end of the block.
LogicalResult ModuleTranslation::convertBlockImpl(Block &bb,
                                                  bool ignoreArguments,
                                                  llvm::IRBuilderBase &builder,
                                                  bool recordInsertions) {
  builder.SetInsertPoint(lookupBlock(&bb));
  auto *subprogram = builder.GetInsertBlock()->getParent()->getSubprogram();

  // Before traversing operations, make block arguments available through
  // value remapping and PHI nodes, but do not add incoming edges for the PHI
  // nodes just yet: those values may be defined by this or following blocks.
  // This step is omitted if "ignoreArguments" is set.  The arguments of the
  // first block have been already made available through the remapping of
  // LLVM function arguments.
  if (!ignoreArguments) {
    auto predecessors = bb.getPredecessors();
    unsigned numPredecessors =
        std::distance(predecessors.begin(), predecessors.end());
    for (auto arg : bb.getArguments()) {
      auto wrappedType = arg.getType();
      if (!isCompatibleType(wrappedType))
        return emitError(bb.front().getLoc(),
                         "block argument does not have an LLVM type");
      builder.SetCurrentDebugLocation(
          debugTranslation->translateLoc(arg.getLoc(), subprogram));
      llvm::Type *type = convertType(wrappedType);
      llvm::PHINode *phi = builder.CreatePHI(type, numPredecessors);
      mapValue(arg, phi);
    }
  }

  // Traverse operations.
  for (auto &op : bb) {
    // Set the current debug location within the builder.
    builder.SetCurrentDebugLocation(
        debugTranslation->translateLoc(op.getLoc(), subprogram));

    if (failed(convertOperation(op, builder, recordInsertions)))
      return failure();

    // Set the branch weight metadata on the translated instruction.
    if (auto iface = dyn_cast<WeightedBranchOpInterface>(op))
      setBranchWeightsMetadata(iface);
  }

  return success();
}

/// A helper method to get the single Block in an operation honoring LLVM's
/// module requirements.
static Block &getModuleBody(Operation *module) {
  return module->getRegion(0).front();
}

/// The constant `base` with each of `inserts` (a position and a value)
/// inserted in order, which is the constant a chain of `insertvalue`
/// instructions folds to. Each aggregate is rebuilt once, however many inserts
/// write into it. Returns null if a position is empty or out of range, or if an
/// aggregate on the way has no elements to read.
static llvm::Constant *foldInsertValues(
    llvm::Constant *base,
    ArrayRef<std::pair<ArrayRef<int64_t>, llvm::Constant *>> inserts) {
  // An aggregate as its elements, each a constant or an aggregate whose
  // elements are being replaced in turn.
  struct Node {
    llvm::Type *type = nullptr;
    SmallVector<llvm::Constant *> constants;
    SmallVector<std::unique_ptr<Node>> nodes;
  };
  auto expand = [](llvm::Constant *constant) -> std::unique_ptr<Node> {
    auto node = std::make_unique<Node>();
    node->type = constant->getType();
    unsigned numElements;
    if (auto *structType = dyn_cast<llvm::StructType>(node->type))
      numElements = structType->getNumElements();
    else if (auto *arrayType = dyn_cast<llvm::ArrayType>(node->type))
      numElements = arrayType->getNumElements();
    else
      return nullptr;
    for (unsigned i = 0; i < numElements; ++i) {
      llvm::Constant *element = constant->getAggregateElement(i);
      if (!element)
        return nullptr;
      node->constants.push_back(element);
    }
    node->nodes.resize(numElements);
    return node;
  };
  std::unique_ptr<Node> root = expand(base);
  if (!root)
    return nullptr;
  for (auto [position, value] : inserts) {
    if (position.empty())
      return nullptr;
    Node *node = root.get();
    for (int64_t index : position.drop_back()) {
      if (index < 0 || static_cast<size_t>(index) >= node->constants.size())
        return nullptr;
      std::unique_ptr<Node> &child = node->nodes[index];
      if (!child && !(child = expand(node->constants[index])))
        return nullptr;
      node = child.get();
    }
    int64_t index = position.back();
    if (index < 0 || static_cast<size_t>(index) >= node->constants.size())
      return nullptr;
    node->constants[index] = value;
    node->nodes[index] = nullptr;
  }
  std::function<llvm::Constant *(Node &)> build = [&](Node &node) {
    for (auto [constant, child] : llvm::zip_equal(node.constants, node.nodes))
      if (child)
        constant = build(*child);
    if (auto *structType = dyn_cast<llvm::StructType>(node.type))
      return llvm::ConstantStruct::get(structType, node.constants);
    return llvm::ConstantArray::get(cast<llvm::ArrayType>(node.type),
                                    node.constants);
  };
  return build(*root);
}

/// A helper method to decide if a constant must not be set as a global variable
/// initializer. For an external linkage variable, the variable with an
/// initializer is considered externally visible and defined in this module, the
/// variable without an initializer is externally available and is defined
/// elsewhere.
static bool shouldDropGlobalInitializer(llvm::GlobalValue::LinkageTypes linkage,
                                        llvm::Constant *cst) {
  return (linkage == llvm::GlobalVariable::ExternalLinkage && !cst) ||
         linkage == llvm::GlobalVariable::ExternalWeakLinkage;
}

/// Sets the runtime preemption specifier of `gv` to dso_local if
/// `dsoLocalRequested` is true, otherwise it is left unchanged.
static void addRuntimePreemptionSpecifier(bool dsoLocalRequested,
                                          llvm::GlobalValue *gv) {
  if (dsoLocalRequested)
    gv->setDSOLocal(true);
}

/// Attempts to translate an MLIR attribute identified by `key`, optionally with
/// the given `value`, into an LLVM IR attribute. Reports errors at `loc` if
/// any. If the attribute name corresponds to a known LLVM IR attribute kind,
/// creates the LLVM attribute of that kind; otherwise, keeps it as a string
/// attribute. Performs additional checks for attributes known to have or not
/// have a value in order to avoid assertions inside LLVM upon construction.
static FailureOr<llvm::Attribute>
convertMLIRAttributeToLLVM(Location loc, llvm::LLVMContext &ctx, StringRef key,
                           StringRef value = StringRef()) {
  auto kind = llvm::Attribute::getAttrKindFromName(key);
  if (kind == llvm::Attribute::None)
    return llvm::Attribute::get(ctx, key, value);

  if (llvm::Attribute::isIntAttrKind(kind)) {
    if (value.empty())
      return emitError(loc) << "LLVM attribute '" << key << "' expects a value";

    int64_t result;
    if (!value.getAsInteger(/*Radix=*/0, result))
      return llvm::Attribute::get(ctx, kind, result);
    return llvm::Attribute::get(ctx, key, value);
  }

  if (!value.empty())
    return emitError(loc) << "LLVM attribute '" << key
                          << "' does not expect a value, found '" << value
                          << "'";

  return llvm::Attribute::get(ctx, kind);
}

/// Converts the MLIR attributes listed in the given array attribute into LLVM
/// attributes. Returns an `AttrBuilder` containing the converted attributes.
/// Reports error to `loc` if any and returns immediately. Expects `arrayAttr`
/// to contain either string attributes, treated as value-less LLVM attributes,
/// or array attributes containing two string attributes, with the first string
/// being the name of the corresponding LLVM attribute and the second string
/// beings its value. Note that even integer attributes are expected to have
/// their values expressed as strings.
static FailureOr<llvm::AttrBuilder>
convertMLIRAttributesToLLVM(Location loc, llvm::LLVMContext &ctx,
                            ArrayAttr arrayAttr, StringRef arrayAttrName) {
  llvm::AttrBuilder attrBuilder(ctx);
  if (!arrayAttr)
    return attrBuilder;

  for (Attribute attr : arrayAttr) {
    if (auto stringAttr = dyn_cast<StringAttr>(attr)) {
      FailureOr<llvm::Attribute> llvmAttr =
          convertMLIRAttributeToLLVM(loc, ctx, stringAttr.getValue());
      if (failed(llvmAttr))
        return failure();
      attrBuilder.addAttribute(*llvmAttr);
      continue;
    }

    auto arrayAttr = dyn_cast<ArrayAttr>(attr);
    if (!arrayAttr || arrayAttr.size() != 2)
      return emitError(loc) << "expected '" << arrayAttrName
                            << "' to contain string or array attributes";

    auto keyAttr = dyn_cast<StringAttr>(arrayAttr[0]);
    auto valueAttr = dyn_cast<StringAttr>(arrayAttr[1]);
    if (!keyAttr || !valueAttr)
      return emitError(loc) << "expected arrays within '" << arrayAttrName
                            << "' to contain two strings";

    FailureOr<llvm::Attribute> llvmAttr = convertMLIRAttributeToLLVM(
        loc, ctx, keyAttr.getValue(), valueAttr.getValue());
    if (failed(llvmAttr))
      return failure();
    attrBuilder.addAttribute(*llvmAttr);
  }

  return attrBuilder;
}

/// Writes the GlobalObject-level metadata kinds back onto `go`. Shared by the
/// global-variable and the function export paths so the two cannot drift.
template <typename OpTy>
static void setGlobalObjectMetadata(OpTy op, llvm::GlobalObject *go) {
  llvm::LLVMContext &ctx = go->getContext();
  llvm::Type *i64 = llvm::Type::getInt64Ty(ctx);

  if (op.getExclude())
    go->setMetadata(llvm::LLVMContext::MD_exclude, llvm::MDNode::get(ctx, {}));

  if (std::optional<uint64_t> visibility = op.getVcallVisibility())
    go->setMetadata(
        llvm::LLVMContext::MD_vcall_visibility,
        llvm::MDNode::get(ctx, {llvm::ConstantAsMetadata::get(
                                   llvm::ConstantInt::get(i64, *visibility))}));

  // The verifier requires exactly 32 bits here.
  if (std::optional<uint32_t> kcfiType = op.getKcfiType())
    go->setMetadata(
        llvm::LLVMContext::MD_kcfi_type,
        llvm::MDNode::get(ctx,
                          {llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                              llvm::Type::getInt32Ty(ctx), *kcfiType))}));

  if (LLVM::ConstantRangeAttr range = op.getAbsoluteSymbolAttr()) {
    llvm::Metadata *bounds[] = {
        llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(ctx, range.getLower())),
        llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(ctx, range.getUpper()))};
    go->setMetadata(llvm::LLVMContext::MD_absolute_symbol,
                    llvm::MDNode::get(ctx, bounds));
  }

  if (std::optional<StringRef> prefix = op.getSectionPrefix())
    go->setMetadata(
        llvm::LLVMContext::MD_section_prefix,
        llvm::MDBuilder(ctx).createGlobalObjectSectionPrefix(*prefix));
}

LogicalResult ModuleTranslation::convertGlobalsAndAliases() {
  // Mapping from compile unit to its respective set of global variables.
  DenseMap<llvm::DICompileUnit *, SmallVector<llvm::Metadata *>> allGVars;

  // First, create all global variables and global aliases in LLVM IR. A global
  // or alias body may refer to another global/alias or itself, so all the
  // mapping needs to happen prior to body conversion.

  // Create all llvm::GlobalVariable
  for (auto op : getModuleBody(mlirModule).getOps<LLVM::GlobalOp>()) {
    llvm::Type *type = convertType(op.getType());
    llvm::Constant *cst = nullptr;
    if (op.getValueOrNull()) {
      // String attributes are treated separately because they cannot appear as
      // in-function constants and are thus not supported by getLLVMConstant.
      if (auto strAttr = dyn_cast_or_null<StringAttr>(op.getValueOrNull())) {
        cst = llvm::ConstantDataArray::getString(
            llvmModule->getContext(), strAttr.getValue(), /*AddNull=*/false);
        type = cst->getType();
      } else if (!(cst = getLLVMConstant(type, op.getValueOrNull(), op.getLoc(),
                                         *this))) {
        return failure();
      }
    }

    auto linkage = convertLinkageToLLVM(op.getLinkage());

    // LLVM IR requires constant with linkage other than external or weak
    // external to have initializers. If MLIR does not provide an initializer,
    // default to undef.
    bool dropInitializer = shouldDropGlobalInitializer(linkage, cst);
    if (!dropInitializer && !cst)
      cst = llvm::UndefValue::get(type);
    else if (dropInitializer && cst)
      cst = nullptr;

    auto *var = new llvm::GlobalVariable(
        *llvmModule, type, op.getConstant(), linkage, cst, op.getSymName(),
        /*InsertBefore=*/nullptr,
        op.getThreadLocal_() ? llvm::GlobalValue::GeneralDynamicTLSModel
                             : llvm::GlobalValue::NotThreadLocal,
        op.getAddrSpace(), op.getExternallyInitialized());

    if (std::optional<mlir::SymbolRefAttr> comdat = op.getComdat()) {
      auto selectorOp = cast<ComdatSelectorOp>(
          symbolTable().lookupNearestSymbolFrom(op, *comdat));
      var->setComdat(comdatMapping.lookup(selectorOp));
    }

    if (op.getUnnamedAddr().has_value())
      var->setUnnamedAddr(convertUnnamedAddrToLLVM(*op.getUnnamedAddr()));

    if (op.getSection().has_value())
      var->setSection(*op.getSection());

    addRuntimePreemptionSpecifier(op.getDsoLocal(), var);

    std::optional<uint64_t> alignment = op.getAlignment();
    if (alignment.has_value())
      var->setAlignment(llvm::MaybeAlign(alignment.value()));

    var->setVisibility(convertVisibilityToLLVM(op.getVisibility_()));

    setGlobalObjectMetadata(op, var);

    globalsMapping.try_emplace(op, var);

    // Add debug information if present.
    if (op.getDbgExprs()) {
      for (auto exprAttr :
           op.getDbgExprs()->getAsRange<DIGlobalVariableExpressionAttr>()) {
        llvm::DIGlobalVariableExpression *diGlobalExpr =
            debugTranslation->translateGlobalVariableExpression(exprAttr);
        llvm::DIGlobalVariable *diGlobalVar = diGlobalExpr->getVariable();
        var->addDebugInfo(diGlobalExpr);

        // There is no `globals` field in DICompileUnitAttr which can be
        // directly assigned to DICompileUnit. We have to build the list by
        // looking at the dbgExpr of all the GlobalOps. The scope of the
        // variable is used to get the DICompileUnit in which to add it. But
        // there are cases where the scope of a global does not directly point
        // to the DICompileUnit and we have to do a bit more work to get to
        // it. Some of those cases are:
        //
        // 1. For the languages that support modules, the scope hierarchy can
        // be variable -> DIModule -> DICompileUnit
        //
        // 2. For the Fortran common block variable, the scope hierarchy can
        // be variable -> DICommonBlock -> DISubprogram -> DICompileUnit
        //
        // 3. For entities like static local variables in C or variable with
        // SAVE attribute in Fortran, the scope hierarchy can be
        // variable -> DISubprogram -> DICompileUnit
        llvm::DIScope *scope = diGlobalVar->getScope();
        if (auto *mod = dyn_cast_if_present<llvm::DIModule>(scope))
          scope = mod->getScope();
        else if (auto *cb = dyn_cast_if_present<llvm::DICommonBlock>(scope)) {
          if (auto *sp =
                  dyn_cast_if_present<llvm::DISubprogram>(cb->getScope()))
            scope = sp->getUnit();
        } else if (auto *sp = dyn_cast_if_present<llvm::DISubprogram>(scope))
          scope = sp->getUnit();

        // Get the compile unit (scope) of the the global variable. A variable
        // marked unlisted is in no unit's list.
        if (llvm::DICompileUnit *compileUnit =
                dyn_cast_if_present<llvm::DICompileUnit>(scope);
            compileUnit &&
            !op->hasAttr(LLVMDialect::getDbgUnlistedAttrName())) {
          // Update the compile unit with this incoming global variable
          // expression during the finalizing step later.
          allGVars[compileUnit].push_back(diGlobalExpr);
        }
      }
    }

    // Forward the target-specific attributes to LLVM.
    FailureOr<llvm::AttrBuilder> convertedTargetSpecificAttrs =
        convertMLIRAttributesToLLVM(op.getLoc(), var->getContext(),
                                    op.getTargetSpecificAttrsAttr(),
                                    op.getTargetSpecificAttrsAttrName());
    if (failed(convertedTargetSpecificAttrs))
      return failure();
    var->addAttributes(*convertedTargetSpecificAttrs);
  }

  // Create all llvm::GlobalAlias
  for (auto op : getModuleBody(mlirModule).getOps<LLVM::AliasOp>()) {
    llvm::Type *type = convertType(op.getType());
    llvm::Constant *cst = nullptr;
    llvm::GlobalValue::LinkageTypes linkage =
        convertLinkageToLLVM(op.getLinkage());
    llvm::Module &llvmMod = *llvmModule;

    // Note address space and aliasee info isn't set just yet.
    llvm::GlobalAlias *var = llvm::GlobalAlias::create(
        type, op.getAddrSpace(), linkage, op.getSymName(), /*placeholder*/ cst,
        &llvmMod);

    var->setThreadLocalMode(op.getThreadLocal_()
                                ? llvm::GlobalAlias::GeneralDynamicTLSModel
                                : llvm::GlobalAlias::NotThreadLocal);

    // Note there is no need to setup the comdat because GlobalAlias calls into
    // the aliasee comdat information automatically.

    if (op.getUnnamedAddr().has_value())
      var->setUnnamedAddr(convertUnnamedAddrToLLVM(*op.getUnnamedAddr()));

    var->setVisibility(convertVisibilityToLLVM(op.getVisibility_()));

    addRuntimePreemptionSpecifier(op.getDsoLocal(), var);

    aliasesMapping.try_emplace(op, var);
  }

  // Create the ifuncs before any body is converted: a global or alias body may
  // take an ifunc's address, and an ifunc's resolver may be an alias.
  if (failed(convertIFuncs()))
    return failure();

  // Convert global variable bodies. The IRBuilder folder type is selected
  // by `useStrictGEPFolderForGlobals` so that CIR (which sets the flag via
  // the `translateModuleToLLVMIR` parameter) keeps strict no-wrap-flag
  // preservation, while every other in-tree consumer gets upstream
  // `llvm::TargetFolder` behaviour.
  auto convertOneInitializer =
      [&](LLVM::GlobalOp op, Block *initializer,
          llvm::IRBuilderBase &builder) -> LogicalResult {
    [[maybe_unused]] int numConstantsHit = 0;
    [[maybe_unused]] int numConstantsErased = 0;
    DenseMap<llvm::ConstantAggregate *, int> constantAggregateUseMap;

    // When emitting an LLVM constant, a new constant is created and the old
    // constant may become dangling and take space. We should remove the
    // dangling constants to avoid memory explosion especially for constant
    // arrays whose number of elements is large.
    // Because multiple operations may refer to the same constant, we need
    // to count the number of uses of each constant array and remove it only
    // when the count becomes zero. `track` records `result`'s constant and
    // releases the constants of the operands its conversion consumed.
    auto track = [&](Value result, ValueRange consumed) {
      auto *cst = cast<llvm::Constant>(lookupValue(result));
      if (auto *agg = dyn_cast<llvm::ConstantAggregate>(cst)) {
        numConstantsHit++;
        int numUsers = std::distance(result.use_begin(), result.use_end());
        auto [iterator, inserted] =
            constantAggregateUseMap.try_emplace(agg, numUsers);
        if (!inserted) {
          // Key already exists, update the value
          iterator->second += numUsers;
        }
      }
      // Scan the operands of the operation to decrement the use count of
      // constants. Erase the constant if the use count becomes zero.
      for (Value v : consumed) {
        auto cst = dyn_cast<llvm::ConstantAggregate>(lookupValue(v));
        if (!cst)
          continue;
        auto iter = constantAggregateUseMap.find(cst);
        assert(iter != constantAggregateUseMap.end() && "constant not found");
        iter->second--;
        if (iter->second == 0) {
          // NOTE: cannot call removeDeadConstantUsers() here because it
          // may remove the constant which has uses not be converted yet.
          if (cst->user_empty()) {
            cst->destroyConstant();
            numConstantsErased++;
          }
          constantAggregateUseMap.erase(iter);
        }
      }
    };
    auto convert = [&](Operation &op) -> LogicalResult {
      if (failed(convertOperation(op, builder)))
        return emitError(op.getLoc(), "fail to convert global initializer");
      if (!isa<llvm::Constant>(lookupValue(op.getResult(0))))
        return emitError(op.getLoc(), "unemittable constant value");
      track(op.getResult(0), op.getOperands());
      return success();
    };

    // An insertvalue whose aggregate only the next insertvalue of a chain
    // uses is not converted on its own: the chain's last one folds them all.
    auto continuesChain = [](Operation &op) {
      auto insert = dyn_cast<InsertValueOp>(op);
      if (!insert || !insert.getResult().hasOneUse())
        return false;
      auto next = dyn_cast<InsertValueOp>(*insert.getResult().user_begin());
      return next && next.getContainer() == insert.getResult();
    };

    for (auto &op : initializer->without_terminator()) {
      if (continuesChain(op))
        continue;
      auto insert = dyn_cast<InsertValueOp>(op);
      Operation *previous =
          insert ? insert.getContainer().getDefiningOp() : nullptr;
      if (!previous || !continuesChain(*previous)) {
        if (failed(convert(op)))
          return failure();
        continue;
      }
      SmallVector<InsertValueOp> chain = {insert};
      Value base = insert.getContainer();
      while (Operation *def = base.getDefiningOp()) {
        if (!continuesChain(*def))
          break;
        chain.push_back(cast<InsertValueOp>(def));
        base = chain.back().getContainer();
      }
      std::reverse(chain.begin(), chain.end());
      SmallVector<std::pair<ArrayRef<int64_t>, llvm::Constant *>> inserts;
      SmallVector<Value> consumed = {base};
      auto *folded = dyn_cast<llvm::Constant>(lookupValue(base));
      for (InsertValueOp link : chain) {
        auto *value = dyn_cast<llvm::Constant>(lookupValue(link.getValue()));
        if (!value)
          folded = nullptr;
        inserts.push_back({link.getPosition(), value});
        consumed.push_back(link.getValue());
      }
      if (folded)
        folded = foldInsertValues(folded, inserts);
      if (!folded) {
        // Convert the chain one insertvalue at a time after all.
        for (InsertValueOp link : chain)
          if (failed(convert(*link)))
            return failure();
        continue;
      }
      mapValue(insert.getResult(), folded);
      track(insert.getResult(), consumed);
    }

    ReturnOp ret = cast<ReturnOp>(initializer->getTerminator());
    llvm::Constant *cst = cast<llvm::Constant>(lookupValue(ret.getOperand(0)));
    auto *global = cast<llvm::GlobalVariable>(lookupGlobal(op));
    if (!shouldDropGlobalInitializer(global->getLinkage(), cst))
      global->setInitializer(cst);

    // Try to remove the dangling constants again after all operations are
    // converted.
    for (auto it : constantAggregateUseMap) {
      auto cst = it.first;
      cst->removeDeadConstantUsers();
      if (cst->user_empty()) {
        cst->destroyConstant();
        numConstantsErased++;
      }
    }

    LLVM_DEBUG(
        llvm::dbgs() << "Convert initializer for " << op.getName() << "\n";
        llvm::dbgs() << numConstantsHit << " new constants hit\n";
        llvm::dbgs() << numConstantsErased << " dangling constants erased\n";);
    return success();
  };

  for (auto op : getModuleBody(mlirModule).getOps<LLVM::GlobalOp>()) {
    if (Block *initializer = op.getInitializerBlock()) {
      // As written, the constants as the initializer holds them, as for a
      // function's constants: the DataLayout-aware folder would rewrite them
      // (infer `inbounds nuw` on a GEP of a global that the module leaves
      // without flags, as a link's GlobalOpt writes it).
      if (movedPassTranslation) {
        llvm::IRBuilder<llvm::ConstantFolder> builder(llvmModule->getContext());
        if (failed(convertOneInitializer(op, initializer, builder)))
          return failure();
        continue;
      }
      if (useStrictGEPFolderForGlobals) {
        llvm::IRBuilder<StrictGEPTargetFolder> builder(
            llvmModule->getContext(),
            StrictGEPTargetFolder(llvmModule->getDataLayout()));
        if (failed(convertOneInitializer(op, initializer, builder)))
          return failure();
      } else {
        llvm::IRBuilder<llvm::TargetFolder> builder(
            llvmModule->getContext(),
            llvm::TargetFolder(llvmModule->getDataLayout()));
        if (failed(convertOneInitializer(op, initializer, builder)))
          return failure();
      }
    }
  }

  // Convert llvm.mlir.global_ctors and dtors.
  for (Operation &op : getModuleBody(mlirModule)) {
    auto ctorOp = dyn_cast<GlobalCtorsOp>(op);
    auto dtorOp = dyn_cast<GlobalDtorsOp>(op);
    if (!ctorOp && !dtorOp)
      continue;

    // The empty / zero initialized version of llvm.global_(c|d)tors cannot be
    // handled by appendGlobalFn logic below, which just ignores empty (c|d)tor
    // lists. Make sure it gets emitted.
    if ((ctorOp && ctorOp.getCtors().empty()) ||
        (dtorOp && dtorOp.getDtors().empty())) {
      llvm::IRBuilder<llvm::TargetFolder> builder(
          llvmModule->getContext(),
          llvm::TargetFolder(llvmModule->getDataLayout()));
      llvm::Type *eltTy = llvm::StructType::get(
          builder.getInt32Ty(), builder.getPtrTy(), builder.getPtrTy());
      llvm::ArrayType *at = llvm::ArrayType::get(eltTy, 0);
      llvm::Constant *zeroInit = llvm::Constant::getNullValue(at);
      (void)new llvm::GlobalVariable(
          *llvmModule, zeroInit->getType(), false,
          llvm::GlobalValue::AppendingLinkage, zeroInit,
          ctorOp ? "llvm.global_ctors" : "llvm.global_dtors");
    } else {
      auto range = ctorOp ? llvm::zip(ctorOp.getCtors(), ctorOp.getPriorities(),
                                      ctorOp.getData())
                          : llvm::zip(dtorOp.getDtors(), dtorOp.getPriorities(),
                                      dtorOp.getData());
      auto appendGlobalFn =
          ctorOp ? llvm::appendToGlobalCtors : llvm::appendToGlobalDtors;
      for (const auto &[sym, prio, data] : range) {
        llvm::Function *f =
            lookupFunction(cast<FlatSymbolRefAttr>(sym).getValue());
        // An entry keyed to a global runs only if that global is kept: code
        // generation puts the entry in the global's comdat group.
        llvm::Constant *key = nullptr;
        if (auto keySymbol = dyn_cast<FlatSymbolRefAttr>(data))
          key = llvmModule->getNamedValue(keySymbol.getValue());
        appendGlobalFn(*llvmModule, f, cast<IntegerAttr>(prio).getInt(), key);
      }
    }
    // With movedPassTranslation, the array keeps its place among the globals
    // (the importer put the op where the variable was): LLVM's call graph and
    // the passes that walk the module's globals see them in this order.
    // Without it the array stays after every other global.
    if (llvm::GlobalVariable *structors =
            movedPassTranslation
                ? llvmModule->getNamedGlobal(ctorOp ? "llvm.global_ctors"
                                                    : "llvm.global_dtors")
                : nullptr) {
      for (Operation *next = op.getNextNode(); next;
           next = next->getNextNode()) {
        auto nextGlobal = dyn_cast<GlobalOp>(next);
        if (!nextGlobal)
          continue;
        auto *nextVar =
            dyn_cast_or_null<llvm::GlobalVariable>(lookupGlobal(nextGlobal));
        if (!nextVar || nextVar == structors)
          break;
        structors->removeFromParent();
        llvmModule->insertGlobalVariable(nextVar->getIterator(), structors);
        break;
      }
    }
  }

  // `!associated` names another symbol, so it is written only once every
  // global and function exists -- function signatures are converted before
  // this, and the globals above are all created by now.
  auto setAssociated = [&](auto op, llvm::GlobalObject *go) {
    FlatSymbolRefAttr associated = op.getAssociatedAttr();
    if (!associated)
      return;
    llvm::GlobalValue *target =
        llvmModule->getNamedValue(associated.getValue());
    if (!target) {
      // A symbol that no longer resolves is reported rather than written as a
      // dangling reference, which would not verify.
      op.emitWarning() << "dropped !associated: no symbol named "
                       << associated.getValue();
      return;
    }
    go->setMetadata(llvm::LLVMContext::MD_associated,
                    llvm::MDNode::get(getLLVMContext(),
                                      {llvm::ValueAsMetadata::get(target)}));
  };
  for (auto op : getModuleBody(mlirModule).getOps<LLVM::GlobalOp>())
    if (auto *go = dyn_cast_if_present<llvm::GlobalObject>(lookupGlobal(op)))
      setAssociated(op, go);
  for (auto op : getModuleBody(mlirModule).getOps<LLVM::LLVMFuncOp>())
    if (llvm::Function *fn = lookupFunction(op.getName()))
      setAssociated(op, fn);

  for (auto op : getModuleBody(mlirModule).getOps<LLVM::GlobalOp>())
    if (failed(convertDialectAttributes(op, {})))
      return failure();

  // Finally, update the compile units their respective sets of global variables
  // created earlier.
  for (const auto &[compileUnit, globals] : allGVars) {
    compileUnit->replaceGlobalVariables(
        llvm::MDTuple::get(getLLVMContext(), globals));
  }

  // Convert global alias bodies.
  for (auto op : getModuleBody(mlirModule).getOps<LLVM::AliasOp>()) {
    Block &initializer = op.getInitializerBlock();
    llvm::IRBuilder<llvm::TargetFolder> targetBuilder(
        llvmModule->getContext(),
        llvm::TargetFolder(llvmModule->getDataLayout()));
    // As a global's initializer.
    llvm::IRBuilder<llvm::ConstantFolder> asWrittenBuilder(
        llvmModule->getContext());
    llvm::IRBuilderBase &builder =
        movedPassTranslation
            ? static_cast<llvm::IRBuilderBase &>(asWrittenBuilder)
            : targetBuilder;

    for (mlir::Operation &op : initializer.without_terminator()) {
      if (failed(convertOperation(op, builder)))
        return emitError(op.getLoc(), "fail to convert alias initializer");
      if (!isa<llvm::Constant>(lookupValue(op.getResult(0))))
        return emitError(op.getLoc(), "unemittable constant value");
    }

    auto ret = cast<ReturnOp>(initializer.getTerminator());
    auto *cst = cast<llvm::Constant>(lookupValue(ret.getOperand(0)));
    assert(aliasesMapping.count(op));
    auto *alias = cast<llvm::GlobalAlias>(aliasesMapping[op]);
    alias->setAliasee(cst);
  }

  for (auto op : getModuleBody(mlirModule).getOps<LLVM::AliasOp>())
    if (failed(convertDialectAttributes(op, {})))
      return failure();

  return success();
}

/// Return a representation of `value` as metadata.
static llvm::Metadata *convertIntegerToMetadata(llvm::LLVMContext &context,
                                                const llvm::APInt &value) {
  llvm::Constant *constant = llvm::ConstantInt::get(context, value);
  return llvm::ConstantAsMetadata::get(constant);
}

/// Return a representation of `value` as an MDNode.
static llvm::MDNode *convertIntegerToMDNode(llvm::LLVMContext &context,
                                            const llvm::APInt &value) {
  return llvm::MDNode::get(context, convertIntegerToMetadata(context, value));
}

/// Return an MDNode encoding `vec_type_hint` metadata.
static llvm::MDNode *convertVecTypeHintToMDNode(llvm::LLVMContext &context,
                                                llvm::Type *type,
                                                bool isSigned) {
  llvm::Metadata *typeMD =
      llvm::ConstantAsMetadata::get(llvm::UndefValue::get(type));
  llvm::Metadata *isSignedMD =
      convertIntegerToMetadata(context, llvm::APInt(32, isSigned ? 1 : 0));
  return llvm::MDNode::get(context, {typeMD, isSignedMD});
}

/// Return an MDNode with a tuple given by the values in `values`.
static llvm::MDNode *convertIntegerArrayToMDNode(llvm::LLVMContext &context,
                                                 ArrayRef<int32_t> values) {
  SmallVector<llvm::Metadata *> mdValues;
  llvm::transform(
      values, std::back_inserter(mdValues), [&context](int32_t value) {
        return convertIntegerToMetadata(context, llvm::APInt(32, value));
      });
  return llvm::MDNode::get(context, mdValues);
}

/// Rebuilds a `!pcsections` node: each section name followed by its auxiliary
/// constants, flattened back into the single list LLVM expects. Shared because
/// the metadata is legal on a function as well as an instruction, and the two
/// export paths are separate.
llvm::MDNode *ModuleTranslation::getPCSectionsNode(ArrayAttr sections) {
  llvm::LLVMContext &ctx = llvmModule->getContext();
  SmallVector<llvm::Metadata *> operands;
  llvm::Type *i32 = llvm::Type::getInt32Ty(ctx);
  for (Attribute sectionAttr : sections) {
    auto section = dyn_cast<ArrayAttr>(sectionAttr);
    if (!section || section.size() != 2)
      return nullptr;
    auto name = dyn_cast<StringAttr>(section[0]);
    auto aux = dyn_cast<DenseI32ArrayAttr>(section[1]);
    if (!name || !aux)
      return nullptr;
    operands.push_back(llvm::MDString::get(ctx, name.getValue()));
    // An empty aux list is written as no node at all, which is how a section
    // with no auxiliary data came in.
    if (aux.empty())
      continue;
    SmallVector<llvm::Metadata *> auxOperands;
    for (int32_t value : aux.asArrayRef())
      auxOperands.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(i32, static_cast<uint32_t>(value))));
    operands.push_back(llvm::MDNode::get(ctx, auxOperands));
  }
  return llvm::MDNode::get(ctx, operands);
}

/// Rebuilds a `!callback` node: the argument indices then the varargs flag,
/// which is an `i1` where the indices are `i64`.
llvm::MDNode *ModuleTranslation::getCallbackNode(ArrayAttr encodings) {
  llvm::LLVMContext &ctx = llvmModule->getContext();
  SmallVector<llvm::Metadata *> nodes;
  llvm::Type *i64 = llvm::Type::getInt64Ty(ctx);
  llvm::Type *i1 = llvm::Type::getInt1Ty(ctx);
  for (Attribute encodingAttr : encodings) {
    auto encoding = dyn_cast<ArrayAttr>(encodingAttr);
    if (!encoding || encoding.size() != 2)
      return nullptr;
    auto indices = dyn_cast<DenseI64ArrayAttr>(encoding[0]);
    auto varargs = dyn_cast<BoolAttr>(encoding[1]);
    if (!indices || !varargs)
      return nullptr;
    SmallVector<llvm::Metadata *> operands;
    for (int64_t index : indices.asArrayRef())
      operands.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(i64, static_cast<uint64_t>(index))));
    operands.push_back(llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(i1, varargs.getValue())));
    nodes.push_back(llvm::MDNode::get(ctx, operands));
  }
  return llvm::MDNode::get(ctx, nodes);
}

llvm::MDNode *ModuleTranslation::getPreserveAccessIndexNode(DITypeAttr type) {
  return cast<llvm::MDNode>(translateDebugInfo(type));
}

LogicalResult ModuleTranslation::convertOneFunction(LLVMFuncOp func) {
  // Clear the block, branch value mappings, they are only relevant within one
  // function.
  blockMapping.clear();
  valueMapping.clear();
  branchMapping.clear();
  llvm::Function *llvmFunc = lookupFunction(func.getName());

  // Add function arguments to the value remapping table.
  for (auto [mlirArg, llvmArg] :
       llvm::zip(func.getArguments(), llvmFunc->args()))
    mapValue(mlirArg, &llvmArg);

  // Check the personality and set it.
  if (func.getPersonality()) {
    StringRef personalityName =
        cast<FlatSymbolRefAttr>(func.getPersonalityAttr()).getValue();
    // Try looking up as a function first, then fall back to any named value
    // (e.g. aliases like .cfi_jt entries from CFI jump tables).
    if (llvm::Constant *pfunc = lookupFunction(personalityName))
      llvmFunc->setPersonalityFn(pfunc);
    else if (auto *gv = llvmModule->getNamedValue(personalityName))
      llvmFunc->setPersonalityFn(gv);
  }

  // Prefix and prologue data. The attribute carries its own type, so the
  // constant can be rebuilt without the function signature having to describe
  // it.
  for (auto [attr, set] :
       {std::pair{func.getPrefixDataAttr(), &llvm::Function::setPrefixData},
        std::pair{func.getPrologueDataAttr(),
                  &llvm::Function::setPrologueData}}) {
    if (!attr)
      continue;
    auto typedAttr = dyn_cast<TypedAttr>(attr);
    if (!typedAttr)
      return func.emitError("expected a typed attribute for prefix or "
                            "prologue data");
    llvm::Constant *constant = LLVM::detail::getLLVMConstant(
        convertType(typedAttr.getType()), typedAttr, func.getLoc(), *this);
    if (!constant)
      return failure();
    (llvmFunc->*set)(constant);
  }

  if (std::optional<StringRef> section = func.getSection())
    llvmFunc->setSection(*section);

  if (func.getArmStreaming())
    llvmFunc->addFnAttr("aarch64_pstate_sm_enabled");
  else if (func.getArmLocallyStreaming())
    llvmFunc->addFnAttr("aarch64_pstate_sm_body");
  else if (func.getArmStreamingCompatible())
    llvmFunc->addFnAttr("aarch64_pstate_sm_compatible");

  if (func.getArmNewZa())
    llvmFunc->addFnAttr("aarch64_new_za");
  else if (func.getArmInZa())
    llvmFunc->addFnAttr("aarch64_in_za");
  else if (func.getArmOutZa())
    llvmFunc->addFnAttr("aarch64_out_za");
  else if (func.getArmInoutZa())
    llvmFunc->addFnAttr("aarch64_inout_za");
  else if (func.getArmPreservesZa())
    llvmFunc->addFnAttr("aarch64_preserves_za");

  if (auto targetCpu = func.getTargetCpu())
    llvmFunc->addFnAttr("target-cpu", *targetCpu);

  if (auto tuneCpu = func.getTuneCpu())
    llvmFunc->addFnAttr("tune-cpu", *tuneCpu);

  if (auto reciprocalEstimates = func.getReciprocalEstimates())
    llvmFunc->addFnAttr("reciprocal-estimates", *reciprocalEstimates);

  if (auto preferVectorWidth = func.getPreferVectorWidth())
    llvmFunc->addFnAttr("prefer-vector-width", *preferVectorWidth);

  if (auto attr = func.getVscaleRange())
    llvmFunc->addFnAttr(llvm::Attribute::getWithVScaleRangeArgs(
        getLLVMContext(), attr->getMinRange().getInt(),
        attr->getMaxRange().getInt()));

  if (auto noInfsFpMath = func.getNoInfsFpMath())
    llvmFunc->addFnAttr("no-infs-fp-math", llvm::toStringRef(*noInfsFpMath));

  if (auto noNansFpMath = func.getNoNansFpMath())
    llvmFunc->addFnAttr("no-nans-fp-math", llvm::toStringRef(*noNansFpMath));

  if (auto noSignedZerosFpMath = func.getNoSignedZerosFpMath())
    llvmFunc->addFnAttr("no-signed-zeros-fp-math",
                        llvm::toStringRef(*noSignedZerosFpMath));

  if (auto denormalFpMath = func.getDenormalFpMath())
    llvmFunc->addFnAttr("denormal-fp-math", *denormalFpMath);

  if (auto denormalFpMathF32 = func.getDenormalFpMathF32())
    llvmFunc->addFnAttr("denormal-fp-math-f32", *denormalFpMathF32);

  if (auto fpContract = func.getFpContract())
    llvmFunc->addFnAttr("fp-contract", *fpContract);

  if (auto instrumentFunctionEntry = func.getInstrumentFunctionEntry())
    llvmFunc->addFnAttr("instrument-function-entry", *instrumentFunctionEntry);

  if (auto instrumentFunctionExit = func.getInstrumentFunctionExit())
    llvmFunc->addFnAttr("instrument-function-exit", *instrumentFunctionExit);

  // First, create all blocks so we can jump to them.
  llvm::LLVMContext &llvmContext = llvmFunc->getContext();
  for (auto &bb : func) {
    auto *llvmBB = llvm::BasicBlock::Create(llvmContext);
    llvmBB->insertInto(llvmFunc);
    mapBlock(&bb, llvmBB);
  }

  // Then, convert blocks one by one in topological order to ensure defs are
  // converted before uses.
  auto blocks = getBlocksSortedByDominance(func.getBody());
  // In unreachable code an operand may be defined later than its use (in a
  // block translated later, later in its block, or by the operation itself:
  // LLVM's verifier allows it there, and passes such as JumpThreading leave
  // such code): its first lookup, which finds nothing, makes a placeholder
  // (forwardPlaceholder), replaced once the function is translated. Code
  // without such operands does no extra work.
  forwardBody = &func.getBody();
  auto forwardDone = llvm::make_scope_exit([&] {
    forwardBody = nullptr;
    placeholders.clear();
    forwardPlaceholders.clear();
  });
  for (Block *bb : blocks) {
    CapturingIRBuilder builder(
        llvmContext, MovedPassFolder(llvmModule->getDataLayout(),
                                     movedPassTranslation || bodiesAsWritten));
    if (failed(convertBlockImpl(*bb, bb->isEntryBlock(), builder,
                                /*recordInsertions=*/true)))
      return failure();
  }
  forwardBody = nullptr;
  for (auto &[value, placeholder] : placeholders) {
    // A value whose definition made none (its translation failed and
    // reported it) was a null lookup before: poison stands for it.
    llvm::Value *defined = lookupValue(value);
    if (defined == placeholder) {
      defined = llvm::PoisonValue::get(placeholder->getType());
      valueMapping.erase(value);
    }
    placeholder->replaceAllUsesWith(defined);
    delete placeholder;
  }
  placeholders.clear();
  forwardPlaceholders.clear();

  // After all blocks have been traversed and values mapped, connect the PHI
  // nodes to the results of preceding blocks.
  detail::connectPHINodes(func.getBody(), *this);

  if (failed(resolveDebugLocationRefs(func)))
    return failure();
  auto recorded = recordedUseListOrders.find(func);
  // The orders of the function's uses of globals; their times, by name: what
  // orders them across functions (`llvm::applyFunctionUseListOrders`). The
  // same for constant expressions, by value: the function's value count, then
  // a value, its uses' count and their ranks, for each. Only the moved passes
  // write them (as `llvm.use_list_orders`, read with the module).
  ArrayAttr globalOrders, globalTimes;
  DenseI32ArrayAttr constTimes;
  if (movedPassTranslation) {
    globalOrders = func->getAttrOfType<ArrayAttr>(
        LLVMDialect::getGlobalUseListOrdersAttrName());
    globalTimes = func->getAttrOfType<ArrayAttr>("llvm.global_use_times");
    constTimes =
        func->getAttrOfType<DenseI32ArrayAttr>("llvm.const_use_times_by_value");
  }
  if (recorded != recordedUseListOrders.end() || globalOrders || globalTimes ||
      constTimes) {
    // A constant's order is the function's uses' among themselves; the final
    // link's IR mover drops what the bitcode says of it, so it goes into
    // metadata LTO applies (`llvm::applyFunctionUseListOrders`). A constant
    // two values translate to has no order of its own.
    llvm::MapVector<llvm::Constant *, SmallVector<unsigned>> constantOrders;
    llvm::SmallPtrSet<llvm::Constant *, 4> repeated;
    // Constants whose whole order the producer gave with their times.
    llvm::SmallPtrSet<llvm::Constant *, 4> constOrdersByValue;
    // The global a name stands for in the function.
    auto globalNamed = [&](StringRef name) -> llvm::GlobalValue * {
      llvm::GlobalValue *global = llvmFunc->getParent()->getNamedValue(name);
      // An intrinsic named without its overload suffix: the one overload
      // the function calls.
      if (!global && name.starts_with("llvm.")) {
        llvm::SmallPtrSet<llvm::Function *, 2> overloads;
        for (llvm::Instruction &inst : llvm::instructions(llvmFunc))
          if (auto *call = dyn_cast<llvm::CallBase>(&inst))
            if (llvm::Function *callee = call->getCalledFunction();
                callee && callee->isIntrinsic() &&
                llvm::Intrinsic::getBaseName(callee->getIntrinsicID()) == name)
              overloads.insert(callee);
        if (overloads.size() == 1)
          global = *overloads.begin();
      }
      return global;
    };
    llvm::SmallVector<llvm::Metadata *> timeOperands;
    for (size_t i = 0; globalTimes && i + 1 < globalTimes.size(); i += 2) {
      auto name = dyn_cast<FlatSymbolRefAttr>(globalTimes[i]);
      if (!name)
        continue;
      // 32-bit ranks (a producer may rank its 64-bit times); 64-bit
      // times only if they fit.
      SmallVector<uint32_t> values;
      if (auto times = dyn_cast<DenseI32ArrayAttr>(globalTimes[i + 1])) {
        values.assign(times.asArrayRef().begin(), times.asArrayRef().end());
      } else if (auto times = dyn_cast<DenseI64ArrayAttr>(globalTimes[i + 1])) {
        if (llvm::any_of(times.asArrayRef(), [](int64_t t) {
              return t < 0 || t > int64_t(UINT32_MAX);
            }))
          continue;
        values.assign(times.asArrayRef().begin(), times.asArrayRef().end());
      } else {
        continue;
      }
      llvm::GlobalValue *global = globalNamed(name.getValue());
      if (!global)
        continue;
      timeOperands.push_back(llvm::ValueAsMetadata::get(global));
      timeOperands.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantDataArray::get(llvmFunc->getContext(), values)));
    }
    if (constTimes && !constTimes.empty()) {
      // The function's values, numbered as `llvm.use_list_orders` numbers
      // them.
      auto numberedIt = constTimesNumbering.find(func);
      ArrayRef<Value> numbered;
      if (numberedIt != constTimesNumbering.end())
        numbered = numberedIt->second;
      ArrayRef<int32_t> data = constTimes.asArrayRef();
      llvm::SmallPtrSet<llvm::Constant *, 8> timed;
      if ((size_t)data.front() == numbered.size())
        for (size_t i = 1; i + 2 <= data.size();) {
          int32_t index = data[i];
          size_t count = data[i + 1];
          if (index < 0 || (size_t)index >= numbered.size() ||
              i + 3 + count > data.size())
            break;
          ArrayRef<int32_t> ranks = data.slice(i + 2, count);
          size_t placeCount = data[i + 2 + count];
          if (i + 3 + count + placeCount > data.size())
            break;
          ArrayRef<int32_t> places = data.slice(i + 3 + count, placeCount);
          i += 3 + count + placeCount;
          Value value = numbered[index];
          auto *constant =
              value ? dyn_cast_or_null<llvm::Constant>(lookupValue(value))
                    : nullptr;
          if (!constant ||
              isa<llvm::ConstantData, llvm::GlobalValue>(constant) ||
              !timed.insert(constant).second ||
              llvm::any_of(ranks, [](int32_t r) { return r < 0; }))
            continue;
          // The whole list's order, which the values' orders cannot give a
          // constant two values are: it stands for theirs.
          if (!places.empty()) {
            constantOrders[constant] =
                SmallVector<unsigned>(places.begin(), places.end());
            repeated.erase(constant);
            constOrdersByValue.insert(constant);
          }
          if (ranks.empty())
            continue;
          SmallVector<uint32_t> values(ranks.begin(), ranks.end());
          timeOperands.push_back(llvm::ValueAsMetadata::get(constant));
          timeOperands.push_back(llvm::ConstantAsMetadata::get(
              llvm::ConstantDataArray::get(llvmFunc->getContext(), values)));
        }
    }
    if (!timeOperands.empty())
      llvmFunc->setMetadata(
          "mlir.use_list_times",
          llvm::MDTuple::get(llvmFunc->getContext(), timeOperands));
    // The globals' orders, by name, with their calls.
    for (size_t i = 0; globalOrders && i + 1 < globalOrders.size(); i += 2) {
      auto name = dyn_cast<FlatSymbolRefAttr>(globalOrders[i]);
      auto places = dyn_cast<DenseI32ArrayAttr>(globalOrders[i + 1]);
      if (!name || !places)
        continue;
      llvm::GlobalValue *global =
          llvmFunc->getParent()->getNamedValue(name.getValue());
      // An intrinsic named without its overload suffix: the one overload
      // the function calls.
      if (!global && name.getValue().starts_with("llvm.")) {
        llvm::SmallPtrSet<llvm::Function *, 2> overloads;
        for (llvm::Instruction &inst : llvm::instructions(llvmFunc))
          if (auto *call = dyn_cast<llvm::CallBase>(&inst))
            if (llvm::Function *callee = call->getCalledFunction();
                callee && callee->isIntrinsic() &&
                llvm::Intrinsic::getBaseName(callee->getIntrinsicID()) ==
                    name.getValue())
              overloads.insert(callee);
        if (overloads.size() == 1)
          global = *overloads.begin();
      }
      if (!global)
        continue;
      if (!constantOrders
               .insert({global, SmallVector<unsigned>(places.asArrayRef())})
               .second)
        repeated.insert(global);
    }
    for (RecordedUseListOrder &order :
         recorded != recordedUseListOrders.end()
             ? llvm::MutableArrayRef<RecordedUseListOrder>(recorded->second)
             : llvm::MutableArrayRef<RecordedUseListOrder>()) {
      llvm::Value *value =
          order.block ? lookupBlock(order.block) : lookupValue(order.value);
      if (!value)
        continue;
      if (isa<llvm::Argument, llvm::Instruction, llvm::BasicBlock>(value)) {
        useListOrders.push_back({value, std::move(order.order)});
        continue;
      }
      auto *constant = dyn_cast<llvm::Constant>(value);
      if (!constant || isa<llvm::ConstantData>(constant) ||
          constOrdersByValue.contains(constant))
        continue;
      if (!constantOrders.insert({constant, SmallVector<unsigned>(order.order)})
               .second)
        repeated.insert(constant);
    }
    llvm::SmallVector<llvm::Metadata *> operands;
    for (auto &[constant, order] : constantOrders) {
      if (repeated.contains(constant))
        continue;
      SmallVector<uint32_t> places(order.begin(), order.end());
      operands.push_back(llvm::ValueAsMetadata::get(constant));
      operands.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantDataArray::get(llvmFunc->getContext(), places)));
    }
    if (!operands.empty())
      llvmFunc->setMetadata(
          "mlir.use_list_orders",
          llvm::MDTuple::get(llvmFunc->getContext(), operands));
    if (recorded != recordedUseListOrders.end())
      recordedUseListOrders.erase(recorded);
  }

  // Finally, convert dialect attributes attached to the function.
  return convertDialectAttributes(func, {});
}

LogicalResult ModuleTranslation::resolveDebugLocationRefs(LLVMFuncOp func) {
  if (debugLocationRefs.empty())
    return success();
  auto refs = std::move(debugLocationRefs);
  debugLocationRefs.clear();
  DenseMap<int64_t, Value> defs;
  func.walk([&](Operation *op) {
    if (auto id = op->getAttrOfType<IntegerAttr>(
            LLVMDialect::getDbgLocationDefAttrName());
        id && op->getNumResults() == 1)
      defs[id.getInt()] = op->getResult(0);
    if (auto pairs = op->getAttrOfType<DenseI64ArrayAttr>(
            LLVMDialect::getDbgLocationArgDefsAttrName()))
      for (unsigned i = 0; i + 1 < pairs.size(); i += 2)
        if (pairs[i + 1] >= 0 && static_cast<unsigned>(pairs[i + 1]) <
                                     op->getBlock()->getNumArguments())
          defs[pairs[i]] = op->getBlock()->getArgument(pairs[i + 1]);
  });
  for (auto [op, record] : refs) {
    auto ids = op->getAttrOfType<DenseI64ArrayAttr>(
        LLVMDialect::getDbgLocationRefsAttrName());
    llvm::LLVMContext &ctx = getLLVMContext();
    SmallVector<llvm::ValueAsMetadata *> values;
    for (auto [i, operand] : llvm::enumerate(op->getOperands())) {
      Value value = operand;
      if (ids && i < ids.size() && ids[i] >= 0) {
        auto it = defs.find(ids[i]);
        if (it == defs.end())
          return op->emitError()
                 << "no value with debug location id " << ids[i];
        value = it->second;
      }
      llvm::Value *llvmValue = lookupValue(value);
      if (!llvmValue)
        return op->emitError() << "debug location value not translated";
      values.push_back(llvm::ValueAsMetadata::get(llvmValue));
    }
    if (values.empty())
      continue;
    bool argList = isa<DbgValueOp>(op) && cast<DbgValueOp>(op).hasArgList();
    llvm::Metadata *location =
        argList
            ? static_cast<llvm::Metadata *>(llvm::DIArgList::get(ctx, values))
            : values.front();
    record->setRawLocation(location);
  }
  return success();
}

LogicalResult ModuleTranslation::convertDialectAttributes(
    Operation *op, ArrayRef<llvm::Instruction *> instructions) {
  // The attributes `op->getDialectAttrs()` visits, in its order, without the
  // dictionary it builds for an op that keeps inherent attributes in
  // properties, which the context would keep for good, one per distinct op.
  NamedAttrList attrs(op->getRawDictionaryAttrs());
  op->getName().populateInherentAttrs(op, attrs);
  SmallVector<NamedAttribute> dialectAttrs;
  for (NamedAttribute attr : attrs)
    if (attr.getName().strref().contains('.'))
      dialectAttrs.push_back(attr);
  llvm::sort(dialectAttrs);
  for (NamedAttribute attribute : dialectAttrs)
    if (failed(iface.amendOperation(op, instructions, attribute, *this)))
      return failure();
  return success();
}

/// Converts memory effect attributes from `func` and attaches them to
/// `llvmFunc`.
static void convertFunctionMemoryAttributes(LLVMFuncOp func,
                                            llvm::Function *llvmFunc) {
  if (!func.getMemoryEffects())
    return;

  MemoryEffectsAttr memEffects = func.getMemoryEffectsAttr();

  // Add memory effects incrementally.
  llvm::MemoryEffects newMemEffects =
      llvm::MemoryEffects(llvm::MemoryEffects::Location::ArgMem,
                          convertModRefInfoToLLVM(memEffects.getArgMem()));
  newMemEffects |= llvm::MemoryEffects(
      llvm::MemoryEffects::Location::InaccessibleMem,
      convertModRefInfoToLLVM(memEffects.getInaccessibleMem()));
  newMemEffects |=
      llvm::MemoryEffects(llvm::MemoryEffects::Location::Other,
                          convertModRefInfoToLLVM(memEffects.getOther()));
  newMemEffects |=
      llvm::MemoryEffects(llvm::MemoryEffects::Location::ErrnoMem,
                          convertModRefInfoToLLVM(memEffects.getErrnoMem()));
  newMemEffects |=
      llvm::MemoryEffects(llvm::MemoryEffects::Location::TargetMem0,
                          convertModRefInfoToLLVM(memEffects.getTargetMem0()));
  newMemEffects |=
      llvm::MemoryEffects(llvm::MemoryEffects::Location::TargetMem1,
                          convertModRefInfoToLLVM(memEffects.getTargetMem1()));
  llvmFunc->setMemoryEffects(newMemEffects);
}

/// Converts function attributes from `func` and attaches them to `llvmFunc`.
static void convertFunctionAttributes(LLVMFuncOp func,
                                      llvm::Function *llvmFunc) {
  if (func.getNoInlineAttr())
    llvmFunc->addFnAttr(llvm::Attribute::NoInline);
  if (func.getAlwaysInlineAttr())
    llvmFunc->addFnAttr(llvm::Attribute::AlwaysInline);
  if (func.getInlineHintAttr())
    llvmFunc->addFnAttr(llvm::Attribute::InlineHint);
  if (func.getOptimizeNoneAttr())
    llvmFunc->addFnAttr(llvm::Attribute::OptimizeNone);
  if (func.getConvergentAttr())
    llvmFunc->addFnAttr(llvm::Attribute::Convergent);
  if (func.getNoUnwindAttr())
    llvmFunc->addFnAttr(llvm::Attribute::NoUnwind);
  if (func.getWillReturnAttr())
    llvmFunc->addFnAttr(llvm::Attribute::WillReturn);
  if (TargetFeaturesAttr targetFeatAttr = func.getTargetFeaturesAttr())
    llvmFunc->addFnAttr("target-features", targetFeatAttr.getFeaturesString());
  if (FramePointerKindAttr fpAttr = func.getFramePointerAttr())
    llvmFunc->addFnAttr("frame-pointer", stringifyFramePointerKind(
                                             fpAttr.getFramePointerKind()));
  if (UWTableKindAttr uwTableKindAttr = func.getUwtableKindAttr())
    llvmFunc->setUWTableKind(
        convertUWTableKindToLLVM(uwTableKindAttr.getUwtableKind()));
  convertFunctionMemoryAttributes(func, llvmFunc);
}

/// Converts function attributes from `func` and attaches them to `llvmFunc`.
static void convertFunctionKernelAttributes(LLVMFuncOp func,
                                            llvm::Function *llvmFunc,
                                            ModuleTranslation &translation) {
  llvm::LLVMContext &llvmContext = llvmFunc->getContext();

  setGlobalObjectMetadata(func, llvmFunc);

  // `!annotation` on a function is written to the GlobalObject rather than to
  // an instruction: `convertDialectAttributes` hands functions an empty
  // instruction list, so the instruction path never sees them.
  if (llvm::MDNode *annotations =
          translation.getAnnotationNode(func.getAnnotationsAttr()))
    llvmFunc->setMetadata(llvm::LLVMContext::MD_annotation, annotations);

  // `!pcsections` and `!callback`, for the same reason. `!pcsections` is legal
  // on an instruction too, so the instruction path writes it as well; this is
  // the function half.
  if (auto sections = func->getAttrOfType<ArrayAttr>(
          LLVM::LLVMDialect::getPCSectionsAttrName())) {
    // This runs from a void helper, so a malformed attribute is reported and
    // skipped rather than failing the translation.
    if (llvm::MDNode *node = translation.getPCSectionsNode(sections))
      llvmFunc->setMetadata(llvm::LLVMContext::MD_pcsections, node);
    else
      func.emitError("expected (section, aux) pairs in ")
          << LLVM::LLVMDialect::getPCSectionsAttrName();
  }
  if (auto encodings = func->getAttrOfType<ArrayAttr>(
          LLVM::LLVMDialect::getCallbackAttrName())) {
    if (llvm::MDNode *node = translation.getCallbackNode(encodings))
      llvmFunc->setMetadata(llvm::LLVMContext::MD_callback, node);
    else
      func.emitError("expected (indices, varargs) pairs in ")
          << LLVM::LLVMDialect::getCallbackAttrName();
  }

  // `!func_sanitize`, for the same reason: it lives on the function, so the
  // instruction path never sees it.
  //
  // The op verifier pins the array at two elements, but this iterates rather
  // than indexing both words, so an unverified path cannot read
  // out of bounds. `convertIntegerArrayToMDNode`, which the work-group
  // attributes below use, is not usable here: it builds an `APInt(32, value)`
  // from an `int32_t`, and the sign-extension asserts for any word with the
  // top bit set -- which the first sanitizer word routinely has.
  if (std::optional<ArrayRef<int32_t>> funcSanitize = func.getFuncSanitize()) {
    llvm::Type *i32Ty = llvm::Type::getInt32Ty(llvmContext);
    SmallVector<llvm::Metadata *> words;
    for (int32_t word : *funcSanitize)
      words.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(i32Ty, static_cast<uint32_t>(word))));
    llvmFunc->setMetadata(llvm::LLVMContext::MD_func_sanitize,
                          llvm::MDNode::get(llvmContext, words));
  }

  if (VecTypeHintAttr vecTypeHint = func.getVecTypeHintAttr()) {
    Type type = vecTypeHint.getHint().getValue();
    llvm::Type *llvmType = translation.convertType(type);
    bool isSigned = vecTypeHint.getIsSigned();
    llvmFunc->setMetadata(
        func.getVecTypeHintAttrName(),
        convertVecTypeHintToMDNode(llvmContext, llvmType, isSigned));
  }

  if (std::optional<ArrayRef<int32_t>> workGroupSizeHint =
          func.getWorkGroupSizeHint()) {
    llvmFunc->setMetadata(
        func.getWorkGroupSizeHintAttrName(),
        convertIntegerArrayToMDNode(llvmContext, *workGroupSizeHint));
  }

  if (std::optional<ArrayRef<int32_t>> reqdWorkGroupSize =
          func.getReqdWorkGroupSize()) {
    llvmFunc->setMetadata(
        func.getReqdWorkGroupSizeAttrName(),
        convertIntegerArrayToMDNode(llvmContext, *reqdWorkGroupSize));
  }

  if (std::optional<uint32_t> intelReqdSubGroupSize =
          func.getIntelReqdSubGroupSize()) {
    llvmFunc->setMetadata(
        func.getIntelReqdSubGroupSizeAttrName(),
        convertIntegerToMDNode(llvmContext,
                               llvm::APInt(32, *intelReqdSubGroupSize)));
  }

  if (auto name = func->getAttrOfType<StringAttr>(
          LLVM::LLVMDialect::getPGOFuncNameAttrName()))
    llvmFunc->setMetadata(
        "PGOFuncName",
        llvm::MDNode::get(llvmContext,
                          llvm::MDString::get(llvmContext, name.getValue())));
  if (func->hasAttr(LLVM::LLVMDialect::getLTOInternalizedAttrName()))
    llvmFunc->setMetadata("lto.internalized",
                          llvm::MDNode::get(llvmContext, {}));
}

static LogicalResult convertParameterAttr(llvm::AttrBuilder &attrBuilder,
                                          llvm::Attribute::AttrKind llvmKind,
                                          NamedAttribute namedAttr,
                                          ModuleTranslation &moduleTranslation,
                                          Location loc) {
  return llvm::TypeSwitch<Attribute, LogicalResult>(namedAttr.getValue())
      .Case<TypeAttr>([&](auto typeAttr) {
        attrBuilder.addTypeAttr(
            llvmKind, moduleTranslation.convertType(typeAttr.getValue()));
        return success();
      })
      .Case<IntegerAttr>([&](auto intAttr) {
        attrBuilder.addRawIntAttr(llvmKind, intAttr.getInt());
        return success();
      })
      .Case<UnitAttr>([&](auto) {
        attrBuilder.addAttribute(llvmKind);
        return success();
      })
      .Case<LLVM::ConstantRangeAttr>([&](auto rangeAttr) {
        attrBuilder.addConstantRangeAttr(
            llvmKind,
            llvm::ConstantRange(rangeAttr.getLower(), rangeAttr.getUpper()));
        return success();
      })
      .Case<ArrayAttr>([&](auto arrayAttr) -> LogicalResult {
        // The array form of a range attribute: `initializes` holds a list of
        // disjoint ranges rather than a single one.
        SmallVector<llvm::ConstantRange> ranges;
        for (Attribute element : arrayAttr) {
          auto rangeAttr = dyn_cast<LLVM::ConstantRangeAttr>(element);
          if (!rangeAttr)
            return emitError(loc, "expected a range in ")
                   << namedAttr.getName();
          ranges.emplace_back(rangeAttr.getLower(), rangeAttr.getUpper());
        }
        attrBuilder.addConstantRangeListAttr(llvmKind, ranges);
        return success();
      })
      .Default([loc](auto) {
        return emitError(loc, "unsupported parameter attribute type");
      });
}

FailureOr<llvm::AttrBuilder>
ModuleTranslation::convertParameterAttrs(LLVMFuncOp func, int argIdx,
                                         DictionaryAttr paramAttrs) {
  llvm::AttrBuilder attrBuilder(llvmModule->getContext());
  auto attrNameToKindMapping = getAttrNameToKindMapping();
  Location loc = func.getLoc();

  for (auto namedAttr : paramAttrs) {
    auto it = attrNameToKindMapping.find(namedAttr.getName());
    if (it != attrNameToKindMapping.end()) {
      llvm::Attribute::AttrKind llvmKind = it->second;
      if (failed(convertParameterAttr(attrBuilder, llvmKind, namedAttr, *this,
                                      loc)))
        return failure();
    } else if (namedAttr.getNameDialect()) {
      if (failed(iface.convertParameterAttr(func, argIdx, namedAttr, *this)))
        return failure();
    }
  }

  return attrBuilder;
}

LogicalResult ModuleTranslation::convertArgAndResultAttrs(
    ArgAndResultAttrsOpInterface attrsOp, llvm::CallBase *call,
    ArrayRef<unsigned> immArgPositions) {
  // Convert the argument attributes.
  if (ArrayAttr argAttrsArray = attrsOp.getArgAttrsAttr()) {
    unsigned argAttrIdx = 0;
    llvm::SmallDenseSet<unsigned> immArgPositionsSet(immArgPositions.begin(),
                                                     immArgPositions.end());
    for (unsigned argIdx : llvm::seq<unsigned>(call->arg_size())) {
      if (argAttrIdx >= argAttrsArray.size())
        break;
      // Skip immediate arguments (they have no entries in argAttrsArray).
      if (immArgPositionsSet.contains(argIdx))
        continue;
      // Skip empty argument attributes.
      auto argAttrs = cast<DictionaryAttr>(argAttrsArray[argAttrIdx++]);
      if (argAttrs.empty())
        continue;
      // Convert and add attributes to the call instruction.
      FailureOr<llvm::AttrBuilder> attrBuilder =
          convertParameterAttrs(attrsOp->getLoc(), argAttrs);
      if (failed(attrBuilder))
        return failure();
      call->addParamAttrs(argIdx, *attrBuilder);
    }
  }

  // Convert the result attributes.
  if (ArrayAttr resAttrsArray = attrsOp.getResAttrsAttr()) {
    if (!resAttrsArray.empty()) {
      auto resAttrs = cast<DictionaryAttr>(resAttrsArray[0]);
      FailureOr<llvm::AttrBuilder> attrBuilder =
          convertParameterAttrs(attrsOp->getLoc(), resAttrs);
      if (failed(attrBuilder))
        return failure();
      call->addRetAttrs(*attrBuilder);
    }
  }

  return success();
}

FailureOr<llvm::AttrBuilder>
ModuleTranslation::convertParameterAttrs(Location loc,
                                         DictionaryAttr paramAttrs) {
  llvm::AttrBuilder attrBuilder(llvmModule->getContext());
  auto attrNameToKindMapping = getAttrNameToKindMapping();

  for (auto namedAttr : paramAttrs) {
    auto it = attrNameToKindMapping.find(namedAttr.getName());
    if (it != attrNameToKindMapping.end()) {
      llvm::Attribute::AttrKind llvmKind = it->second;
      if (failed(convertParameterAttr(attrBuilder, llvmKind, namedAttr, *this,
                                      loc)))
        return failure();
    }
  }

  return attrBuilder;
}

LogicalResult ModuleTranslation::convertFunctionSignatures() {
  // Declare all functions first because there may be function calls that form a
  // call graph with cycles, or global initializers that reference functions.
  for (auto function : getModuleBody(mlirModule).getOps<LLVMFuncOp>()) {
    llvm::FunctionCallee llvmFuncCst = llvmModule->getOrInsertFunction(
        function.getName(),
        cast<llvm::FunctionType>(convertType(function.getFunctionType())));
    llvm::Function *llvmFunc = cast<llvm::Function>(llvmFuncCst.getCallee());
    llvmFunc->setLinkage(convertLinkageToLLVM(function.getLinkage()));
    llvmFunc->setCallingConv(convertCConvToLLVM(function.getCConv()));
    mapFunction(function.getName(), llvmFunc);
    addRuntimePreemptionSpecifier(function.getDsoLocal(), llvmFunc);

    // Convert function attributes.
    convertFunctionAttributes(function, llvmFunc);

    // Convert function kernel attributes to metadata.
    convertFunctionKernelAttributes(function, llvmFunc, *this);

    // Convert function_entry_count attribute to metadata.
    if (std::optional<uint64_t> entryCount = function.getFunctionEntryCount()) {
      llvmFunc->setEntryCount(entryCount.value());
    } else if (auto pass = function->getAttrOfType<StringAttr>(
                   LLVMDialect::getUnknownProfileAttrName())) {
      // LLVM 22's explicitly unknown entry count.
      llvm::LLVMContext &context = getLLVMContext();
      llvmFunc->setMetadata(
          llvm::LLVMContext::MD_prof,
          llvm::MDNode::get(
              context,
              {llvm::MDString::get(
                   context, llvm::MDProfLabels::UnknownBranchWeightsMarker),
               llvm::MDString::get(context, pass.getValue())}));
    }

    // Convert result attributes.
    if (ArrayAttr allResultAttrs = function.getAllResultAttrs()) {
      DictionaryAttr resultAttrs = cast<DictionaryAttr>(allResultAttrs[0]);
      FailureOr<llvm::AttrBuilder> attrBuilder =
          convertParameterAttrs(function, -1, resultAttrs);
      if (failed(attrBuilder))
        return failure();
      llvmFunc->addRetAttrs(*attrBuilder);
    }

    // Convert argument attributes.
    for (auto [argIdx, llvmArg] : llvm::enumerate(llvmFunc->args())) {
      if (DictionaryAttr argAttrs = function.getArgAttrDict(argIdx)) {
        FailureOr<llvm::AttrBuilder> attrBuilder =
            convertParameterAttrs(function, argIdx, argAttrs);
        if (failed(attrBuilder))
          return failure();
        llvmArg.addAttrs(*attrBuilder);
      }
    }

    // Forward the pass-through attributes to LLVM.
    FailureOr<llvm::AttrBuilder> convertedPassthroughAttrs =
        convertMLIRAttributesToLLVM(function.getLoc(), llvmFunc->getContext(),
                                    function.getPassthroughAttr(),
                                    function.getPassthroughAttrName());
    if (failed(convertedPassthroughAttrs))
      return failure();
    llvmFunc->addFnAttrs(*convertedPassthroughAttrs);

    // Convert visibility attribute.
    llvmFunc->setVisibility(convertVisibilityToLLVM(function.getVisibility_()));

    // Convert the comdat attribute.
    if (std::optional<mlir::SymbolRefAttr> comdat = function.getComdat()) {
      auto selectorOp = cast<ComdatSelectorOp>(
          symbolTable().lookupNearestSymbolFrom(function, *comdat));
      llvmFunc->setComdat(comdatMapping.lookup(selectorOp));
    }

    if (auto gc = function.getGarbageCollector())
      llvmFunc->setGC(gc->str());

    if (auto unnamedAddr = function.getUnnamedAddr())
      llvmFunc->setUnnamedAddr(convertUnnamedAddrToLLVM(*unnamedAddr));

    if (auto alignment = function.getAlignment())
      llvmFunc->setAlignment(llvm::MaybeAlign(*alignment));

    // Translate the debug information for this function.
    debugTranslation->translate(function, *llvmFunc);
  }

  return success();
}

LogicalResult ModuleTranslation::convertFunctions() {
  // Convert functions.
  for (auto function : getModuleBody(mlirModule).getOps<LLVMFuncOp>()) {
    // Do not convert external functions, but do process dialect attributes
    // attached to them.
    if (function.isExternal()) {
      if (failed(convertDialectAttributes(function, {})))
        return failure();
      continue;
    }

    if (failed(convertOneFunction(function)))
      return failure();
  }

  return success();
}

llvm::GlobalValue *ModuleTranslation::lookupOrConvertIFunc(Operation *op) {
  if (!ifuncMapping.count(op))
    (void)convertIFuncs();
  return ifuncMapping.lookup(op);
}

LogicalResult ModuleTranslation::convertIFuncs() {
  for (auto op : getModuleBody(mlirModule).getOps<IFuncOp>()) {
    // Converted already, all of them in order, for a global initializer
    // that took an ifunc's address (lookupOrConvertIFunc).
    if (ifuncMapping.count(op))
      continue;
    llvm::Type *type = convertType(op.getIFuncType());
    llvm::GlobalValue::LinkageTypes linkage =
        convertLinkageToLLVM(op.getLinkage());
    llvm::Constant *resolver;
    if (auto *resolverFn = lookupFunction(op.getResolver())) {
      resolver = cast<llvm::Constant>(resolverFn);
    } else {
      Operation *aliasOp = symbolTable().lookupSymbolIn(parentLLVMModule(op),
                                                        op.getResolverAttr());
      resolver = cast<llvm::Constant>(lookupAlias(aliasOp));
    }

    auto *ifunc =
        llvm::GlobalIFunc::create(type, op.getAddressSpace(), linkage,
                                  op.getSymName(), resolver, llvmModule.get());
    addRuntimePreemptionSpecifier(op.getDsoLocal(), ifunc);
    ifunc->setUnnamedAddr(convertUnnamedAddrToLLVM(op.getUnnamedAddr()));
    ifunc->setVisibility(convertVisibilityToLLVM(op.getVisibility_()));

    ifuncMapping.try_emplace(op, ifunc);
  }

  return success();
}

LogicalResult ModuleTranslation::convertComdats() {
  for (auto comdatOp : getModuleBody(mlirModule).getOps<ComdatOp>()) {
    for (auto selectorOp : comdatOp.getOps<ComdatSelectorOp>()) {
      llvm::Module *module = getLLVMModule();
      if (module->getComdatSymbolTable().contains(selectorOp.getSymName()))
        return emitError(selectorOp.getLoc())
               << "comdat selection symbols must be unique even in different "
                  "comdat regions";
      llvm::Comdat *comdat = module->getOrInsertComdat(selectorOp.getSymName());
      comdat->setSelectionKind(convertComdatToLLVM(selectorOp.getComdat()));
      comdatMapping.try_emplace(selectorOp, comdat);
    }
  }
  return success();
}

LogicalResult ModuleTranslation::convertUnresolvedBlockAddress() {
  for (auto &[blockAddressOp, llvmCst] : unresolvedBlockAddressMapping) {
    BlockAddressAttr blockAddressAttr = blockAddressOp.getBlockAddr();
    llvm::BasicBlock *llvmBlock = lookupBlockAddress(blockAddressAttr);
    llvm::Constant *llvmBlockAddr;
    if (llvmBlock) {
      // Update mapping with new block address constant.
      llvmBlockAddr = llvm::BlockAddress::get(
          lookupFunction(blockAddressAttr.getFunction().getValue()), llvmBlock);
    } else {
      // A deleted block (`llvm.deleted_block_tags`): LLVM replaces its
      // address with `inttoptr (i32 1 to ptr)`.
      if (!blockAddressOp.isDeletedBlock())
        return blockAddressOp.emitOpError("no block for the block address");
      llvmBlockAddr = llvm::ConstantExpr::getIntToPtr(
          llvm::ConstantInt::get(llvm::Type::getInt32Ty(getLLVMContext()), 1),
          llvmCst->getType());
    }
    llvmCst->replaceAllUsesWith(llvmBlockAddr);
    assert(llvmCst->use_empty() && "expected all uses to be replaced");
    cast<llvm::GlobalVariable>(llvmCst)->eraseFromParent();
  }
  unresolvedBlockAddressMapping.clear();
  return success();
}

llvm::MDNode *ModuleTranslation::getAnnotationNode(ArrayAttr annotations) {
  if (!annotations)
    return nullptr;

  llvm::LLVMContext &ctx = getLLVMContext();
  SmallVector<llvm::Metadata *> entries;
  entries.reserve(annotations.size());
  for (Attribute entry : annotations) {
    if (auto str = dyn_cast<StringAttr>(entry)) {
      entries.push_back(llvm::MDString::get(ctx, str.getValue()));
      continue;
    }
    // An entry may itself be a tuple of strings; the verifier guarantees the
    // shape, so anything else here is a bug rather than bad input.
    auto nestedAttr = cast<ArrayAttr>(entry);
    SmallVector<llvm::Metadata *> nested;
    nested.reserve(nestedAttr.size());
    for (Attribute inner : nestedAttr)
      nested.push_back(
          llvm::MDString::get(ctx, cast<StringAttr>(inner).getValue()));
    entries.push_back(llvm::MDTuple::get(ctx, nested));
  }

  return llvm::MDTuple::get(ctx, entries);
}

void ModuleTranslation::setAnnotationMetadata(
    AnnotationOpInterface op, ArrayRef<llvm::Instruction *> instructions) {
  llvm::MDNode *node = getAnnotationNode(op.getAnnotationsOrNull());
  if (!node)
    return;
  for (llvm::Instruction *inst : instructions)
    inst->setMetadata(llvm::LLVMContext::MD_annotation, node);
}

void ModuleTranslation::setAccessGroupsMetadata(AccessGroupOpInterface op,
                                                llvm::Instruction *inst) {
  if (llvm::MDNode *node = loopAnnotationTranslation->getAccessGroups(op))
    inst->setMetadata(llvm::LLVMContext::MD_access_group, node);
}

llvm::MDNode *
ModuleTranslation::getOrCreateAliasScope(AliasScopeAttr aliasScopeAttr) {
  auto [scopeIt, scopeInserted] =
      aliasScopeMetadataMapping.try_emplace(aliasScopeAttr, nullptr);
  if (!scopeInserted)
    return scopeIt->second;
  llvm::LLVMContext &ctx = llvmModule->getContext();
  auto dummy = llvm::MDNode::getTemporary(ctx, {});
  // Convert the domain metadata node if necessary.
  auto [domainIt, insertedDomain] = aliasDomainMetadataMapping.try_emplace(
      aliasScopeAttr.getDomain(), nullptr);
  if (insertedDomain) {
    llvm::SmallVector<llvm::Metadata *, 2> operands;
    // Placeholder for potential self-reference.
    operands.push_back(dummy.get());
    if (StringAttr description = aliasScopeAttr.getDomain().getDescription())
      operands.push_back(llvm::MDString::get(ctx, description));
    domainIt->second = llvm::MDNode::get(ctx, operands);
    // Self-reference for uniqueness.
    llvm::Metadata *replacement;
    if (auto stringAttr =
            dyn_cast<StringAttr>(aliasScopeAttr.getDomain().getId()))
      replacement = llvm::MDString::get(ctx, stringAttr.getValue());
    else
      replacement = domainIt->second;
    domainIt->second->replaceOperandWith(0, replacement);
  }
  // Convert the scope metadata node.
  assert(domainIt->second && "Scope's domain should already be valid");
  llvm::SmallVector<llvm::Metadata *, 3> operands;
  // Placeholder for potential self-reference.
  operands.push_back(dummy.get());
  operands.push_back(domainIt->second);
  if (StringAttr description = aliasScopeAttr.getDescription())
    operands.push_back(llvm::MDString::get(ctx, description));
  scopeIt->second = llvm::MDNode::get(ctx, operands);
  // Self-reference for uniqueness.
  llvm::Metadata *replacement;
  if (auto stringAttr = dyn_cast<StringAttr>(aliasScopeAttr.getId()))
    replacement = llvm::MDString::get(ctx, stringAttr.getValue());
  else
    replacement = scopeIt->second;
  scopeIt->second->replaceOperandWith(0, replacement);
  return scopeIt->second;
}

llvm::Metadata *ModuleTranslation::getTypeIdMetadata(Attribute typeId,
                                                     bool isConstant) {
  if (auto string = dyn_cast<StringAttr>(typeId))
    return llvm::MDString::get(getLLVMContext(), string.getValue());
  if (auto integer = dyn_cast<IntegerAttr>(typeId); integer && isConstant)
    return llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(getLLVMContext(), integer.getValue()));
  auto distinct = dyn_cast<DistinctAttr>(typeId);
  if (!distinct)
    return nullptr;
  llvm::MDNode *&node = distinctTypeIdNodes[distinct];
  if (!node)
    node = llvm::MDNode::getDistinct(getLLVMContext(), {});
  return node;
}

llvm::MDNode *ModuleTranslation::getOrCreateAliasScopes(
    ArrayRef<AliasScopeAttr> aliasScopeAttrs) {
  SmallVector<llvm::Metadata *> nodes;
  nodes.reserve(aliasScopeAttrs.size());
  for (AliasScopeAttr aliasScopeAttr : aliasScopeAttrs)
    nodes.push_back(getOrCreateAliasScope(aliasScopeAttr));
  return llvm::MDNode::get(getLLVMContext(), nodes);
}

void ModuleTranslation::setAliasScopeMetadata(AliasAnalysisOpInterface op,
                                              llvm::Instruction *inst) {
  auto populateScopeMetadata = [&](ArrayAttr aliasScopeAttrs, unsigned kind) {
    // With -mlir-llvm-export-empty-alias-scopes, an empty list is an empty
    // node (`!noalias !{}`, which the import reads as an empty list and
    // LLVM's MDNode::intersect makes), not no metadata.
    if (!aliasScopeAttrs ||
        (!exportEmptyAliasScopes && aliasScopeAttrs.empty()))
      return;
    llvm::MDNode *node = getOrCreateAliasScopes(
        llvm::to_vector(aliasScopeAttrs.getAsRange<AliasScopeAttr>()));
    inst->setMetadata(kind, node);
  };

  populateScopeMetadata(op.getAliasScopesOrNull(),
                        llvm::LLVMContext::MD_alias_scope);
  populateScopeMetadata(op.getNoAliasScopesOrNull(),
                        llvm::LLVMContext::MD_noalias);
}

llvm::MDNode *ModuleTranslation::getTBAANode(TBAATagAttr tbaaAttr) const {
  return tbaaMetadataMapping.lookup(tbaaAttr);
}

void ModuleTranslation::setTBAAMetadata(AliasAnalysisOpInterface op,
                                        llvm::Instruction *inst) {
  ArrayAttr tagRefs = op.getTBAATagsOrNull();
  if (!tagRefs || tagRefs.empty())
    return;

  // LLVM IR currently does not support attaching more than one TBAA access tag
  // to a memory accessing instruction. It may be useful to support this in
  // future, but for the time being just ignore the metadata if MLIR operation
  // has multiple access tags.
  if (tagRefs.size() > 1) {
    op.emitWarning() << "TBAA access tags were not translated, because LLVM "
                        "IR only supports a single tag per instruction";
    return;
  }

  llvm::MDNode *node = getTBAANode(cast<TBAATagAttr>(tagRefs[0]));
  inst->setMetadata(llvm::LLVMContext::MD_tbaa, node);
}

void ModuleTranslation::setTBAAStructMetadata(ArrayAttr fields,
                                              llvm::Instruction *inst) {
  // An empty list is an empty node (`!{}`: the copy touches no field), as
  // LLVM's TBAA struct shifting leaves it.
  if (!fields)
    return;

  // The node is a flat list of (offset, size, tag) triples, not a list of
  // per-field nodes.
  llvm::LLVMContext &ctx = getLLVMContext();
  llvm::Type *i64 = llvm::Type::getInt64Ty(ctx);
  SmallVector<llvm::Metadata *> operands;
  operands.reserve(fields.size() * 3);
  for (Attribute field : fields) {
    auto fieldAttr = cast<TBAAStructFieldAttr>(field);
    operands.push_back(llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::getSigned(i64, fieldAttr.getOffset())));
    operands.push_back(llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::getSigned(i64, fieldAttr.getSize())));
    operands.push_back(getTBAANode(fieldAttr.getTag()));
  }
  inst->setMetadata(llvm::LLVMContext::MD_tbaa_struct,
                    llvm::MDNode::get(ctx, operands));
}

void ModuleTranslation::setHeapAllocSiteMetadata(DITypeAttr attr,
                                                 llvm::Instruction *inst) {
  if (!attr)
    return;

  // A DINullTypeAttr stands for the empty node clang emits when the allocated
  // type is void. Translating it the usual way would yield a null operand
  // rather than an empty node, which is a different thing on the read side.
  llvm::MDNode *node;
  if (isa<DINullTypeAttr>(attr))
    node = llvm::MDNode::get(getLLVMContext(), {});
  else
    node = cast<llvm::MDNode>(translateDebugInfo(attr));

  inst->setMetadata("heapallocsite", node);
}

void ModuleTranslation::setDereferenceableMetadata(
    DereferenceableOpInterface op, llvm::Instruction *inst) {
  DereferenceableAttr derefAttr = op.getDereferenceableOrNull();
  if (!derefAttr)
    return;

  llvm::MDNode *derefSizeNode = llvm::MDNode::get(
      getLLVMContext(),
      llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
          llvm::IntegerType::get(getLLVMContext(), 64), derefAttr.getBytes())));
  unsigned kindId = derefAttr.getMayBeNull()
                        ? llvm::LLVMContext::MD_dereferenceable_or_null
                        : llvm::LLVMContext::MD_dereferenceable;
  inst->setMetadata(kindId, derefSizeNode);
}

void ModuleTranslation::setBranchWeightsMetadata(WeightedBranchOpInterface op) {
  SmallVector<uint32_t> weights;
  llvm::transform(op.getWeights(), std::back_inserter(weights),
                  [](int32_t value) { return static_cast<uint32_t>(value); });
  if (weights.empty())
    return;

  llvm::Instruction *inst = isa<CallOp>(op) ? lookupCall(op) : lookupBranch(op);
  assert(inst && "expected the operation to have a mapping to an instruction");
  llvm::MDBuilder mdb(getLLVMContext());
  inst->setMetadata(llvm::LLVMContext::MD_prof,
                    mdb.createBranchWeights(weights));
}

LogicalResult ModuleTranslation::createTBAAMetadata() {
  llvm::LLVMContext &ctx = llvmModule->getContext();
  llvm::IntegerType *offsetTy = llvm::IntegerType::get(ctx, 64);

  // Walk the entire module and create all metadata nodes for the TBAA
  // attributes. The code below relies on two invariants of the
  // `AttrTypeWalker`:
  // 1. Attributes are visited in post-order: Since the attributes create a DAG,
  //    this ensures that any lookups into `tbaaMetadataMapping` for child
  //    attributes succeed.
  // 2. Attributes are only ever visited once: This way we don't leak any
  //    LLVM metadata instances.
  AttrTypeWalker walker;
  walker.addWalk([&](TBAARootAttr root) {
    llvm::MDNode *node;
    if (StringAttr id = root.getId()) {
      node = llvm::MDNode::get(ctx, llvm::MDString::get(ctx, id));
    } else {
      // Anonymous root nodes are self-referencing.
      auto selfRef = llvm::MDNode::getTemporary(ctx, {});
      node = llvm::MDNode::get(ctx, {selfRef.get()});
      node->replaceOperandWith(0, node);
    }
    tbaaMetadataMapping.insert({root, node});
  });

  walker.addWalk([&](TBAATypeDescriptorAttr descriptor) {
    SmallVector<llvm::Metadata *> operands;
    if (descriptor.getParent()) {
      // New struct-path TBAA format:
      //   scalar: {parent, size, id}
      //   struct: {parent, size, id, member_type, offset, size, ...}
      operands.push_back(tbaaMetadataMapping.lookup(descriptor.getParent()));
      operands.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(offsetTy, descriptor.getSize())));
      operands.push_back(llvm::MDString::get(ctx, descriptor.getId()));
      for (TBAAMemberAttr member : descriptor.getMembers()) {
        operands.push_back(tbaaMetadataMapping.lookup(member.getTypeDesc()));
        operands.push_back(llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(offsetTy, member.getOffset())));
        operands.push_back(llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(offsetTy, member.getSize())));
      }
    } else {
      // Old format: {id, member_type, offset, ...}
      operands.push_back(llvm::MDString::get(ctx, descriptor.getId()));
      for (TBAAMemberAttr member : descriptor.getMembers()) {
        operands.push_back(tbaaMetadataMapping.lookup(member.getTypeDesc()));
        operands.push_back(llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(offsetTy, member.getOffset())));
      }
    }

    tbaaMetadataMapping.insert({descriptor, llvm::MDNode::get(ctx, operands)});
  });

  walker.addWalk([&](TBAATagAttr tag) {
    SmallVector<llvm::Metadata *> operands;

    operands.push_back(tbaaMetadataMapping.lookup(tag.getBaseType()));
    operands.push_back(tbaaMetadataMapping.lookup(tag.getAccessType()));

    operands.push_back(llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(offsetTy, tag.getOffset())));
    if (tag.getSize())
      operands.push_back(llvm::ConstantAsMetadata::get(
          llvm::ConstantInt::get(offsetTy, tag.getSize())));
    if (tag.getConstant())
      operands.push_back(
          llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(offsetTy, 1)));

    tbaaMetadataMapping.insert({tag, llvm::MDNode::get(ctx, operands)});
  });

  mlirModule->walk([&](AliasAnalysisOpInterface analysisOpInterface) {
    if (auto attr = analysisOpInterface.getTBAATagsOrNull())
      walker.walk(attr);
  });

  // The tags inside a `tbaa_struct` are reachable from nowhere else, so without
  // this walk they never get an MDNode and the exported node has null tags.
  auto walkStructFields = [&](ArrayAttr fields) {
    if (fields)
      walker.walk(fields);
  };
  mlirModule->walk([&](Operation *op) {
    if (auto copyOp = dyn_cast<LLVM::MemcpyOp>(op))
      walkStructFields(copyOp.getTbaaStructAttr());
    else if (auto copyOp = dyn_cast<LLVM::MemcpyInlineOp>(op))
      walkStructFields(copyOp.getTbaaStructAttr());
    else if (auto copyOp = dyn_cast<LLVM::MemmoveOp>(op))
      walkStructFields(copyOp.getTbaaStructAttr());
  });

  return success();
}

LogicalResult ModuleTranslation::createIdentMetadata() {
  Attribute attr = mlirModule->getAttr(LLVMDialect::getIdentAttrName());
  if (!attr)
    return success();

  // The importer writes a list, because `!llvm.ident` is one. A single
  // `StringAttr` is still accepted: that is what hand-written MLIR and every
  // in-tree producer set, and rejecting it would break them for no gain.
  SmallVector<StringRef> idents;
  if (auto single = dyn_cast<StringAttr>(attr)) {
    idents.push_back(single.getValue());
  } else if (auto many = dyn_cast<ArrayAttr>(attr)) {
    for (Attribute entry : many) {
      auto ident = dyn_cast<StringAttr>(entry);
      if (!ident)
        return mlirModule->emitError("expected a string in ")
               << LLVMDialect::getIdentAttrName();
      idents.push_back(ident.getValue());
    }
  } else {
    return mlirModule->emitError("expected a string or array for ")
           << LLVMDialect::getIdentAttrName();
  }

  // An empty array asks for no idents, which is not the same as an empty
  // `!llvm.ident` list -- `getOrInsertNamedMetadata` would create the node
  // whether or not anything went into it.
  if (idents.empty())
    return success();

  llvm::LLVMContext &ctx = llvmModule->getContext();
  llvm::NamedMDNode *namedMd =
      llvmModule->getOrInsertNamedMetadata(LLVMDialect::getIdentAttrName());
  for (StringRef ident : idents)
    namedMd->addOperand(
        llvm::MDNode::get(ctx, llvm::MDString::get(ctx, ident)));

  return success();
}

LogicalResult ModuleTranslation::createRoAfterInitMetadata() {
  if (!mlirModule->hasAttr(LLVM::LLVMDialect::getRoAfterInitAttrName()))
    return success();
  llvm::LLVMContext &ctx = llvmModule->getContext();
  // Written exactly as `checkAndInsertMetadata` writes it: one empty node.
  // The pass only tests for the named metadata's presence, but matching its
  // shape keeps the module identical to one the pass produced itself.
  llvm::NamedMDNode *named = llvmModule->getOrInsertNamedMetadata(
      StringRef(LLVM::LLVMDialect::getRoAfterInitAttrName()).drop_front(5));
  named->addOperand(llvm::MDNode::get(ctx, {}));
  return success();
}

LogicalResult ModuleTranslation::createPseudoProbeDescMetadata() {
  Attribute attr =
      mlirModule->getAttr(LLVM::LLVMDialect::getPseudoProbeDescAttrName());
  if (!attr)
    return success();
  auto descs = dyn_cast<ArrayAttr>(attr);
  if (!descs)
    return mlirModule->emitError("expected an array for ")
           << LLVM::LLVMDialect::getPseudoProbeDescAttrName();
  llvm::LLVMContext &ctx = llvmModule->getContext();
  llvm::NamedMDNode *named = llvmModule->getOrInsertNamedMetadata(
      LLVM::LLVMDialect::getPseudoProbeDescAttrName());
  auto *i64Ty = llvm::Type::getInt64Ty(ctx);
  for (Attribute entryAttr : descs) {
    auto entry = dyn_cast<ArrayAttr>(entryAttr);
    if (!entry || entry.size() != 3)
      return mlirModule->emitError("expected 3-element array entry in ")
             << LLVM::LLVMDialect::getPseudoProbeDescAttrName();
    auto guidAttr = dyn_cast<IntegerAttr>(entry[0]);
    auto hashAttr = dyn_cast<IntegerAttr>(entry[1]);
    auto nameAttr = dyn_cast<StringAttr>(entry[2]);
    if (!guidAttr || !hashAttr || !nameAttr)
      return mlirModule->emitError("expected [i64, i64, string] entry in ")
             << LLVM::LLVMDialect::getPseudoProbeDescAttrName();
    llvm::Metadata *ops[3] = {
        llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(i64Ty, guidAttr.getValue().getZExtValue())),
        llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(i64Ty, hashAttr.getValue().getZExtValue())),
        llvm::MDString::get(ctx, nameAttr.getValue()),
    };
    named->addOperand(llvm::MDNode::get(ctx, ops));
  }
  return success();
}

LogicalResult ModuleTranslation::createCommandlineMetadata() {
  if (auto attr = mlirModule->getAttrOfType<StringAttr>(
          LLVMDialect::getCommandlineAttrName())) {
    StringRef cmdLine = attr;
    llvm::LLVMContext &ctx = llvmModule->getContext();
    llvm::NamedMDNode *nmd = llvmModule->getOrInsertNamedMetadata(
        LLVMDialect::getCommandlineAttrName());
    llvm::MDNode *md =
        llvm::MDNode::get(ctx, llvm::MDString::get(ctx, cmdLine));
    nmd->addOperand(md);
  }

  return success();
}

LogicalResult ModuleTranslation::createDependentLibrariesMetadata() {
  if (auto dependentLibrariesAttr = mlirModule->getDiscardableAttr(
          LLVM::LLVMDialect::getDependentLibrariesAttrName())) {
    auto *nmd =
        llvmModule->getOrInsertNamedMetadata("llvm.dependent-libraries");
    llvm::LLVMContext &ctx = llvmModule->getContext();
    for (auto libAttr :
         cast<ArrayAttr>(dependentLibrariesAttr).getAsRange<StringAttr>()) {
      auto *md =
          llvm::MDNode::get(ctx, llvm::MDString::get(ctx, libAttr.getValue()));
      nmd->addOperand(md);
    }
  }
  return success();
}

llvm::MDNode *ModuleTranslation::getLoopMetadataNode(LoopAnnotationAttr attr,
                                                     Operation *op) {
  if (!attr)
    return nullptr;
  return loopAnnotationTranslation->translateLoopAnnotation(attr, op);
}

LogicalResult ModuleTranslation::createCfiExportsMetadata() {
  if (auto cfiExportsAttr = mlirModule->getDiscardableAttr(
          LLVM::LLVMDialect::getCfiExportsAttrName())) {
    auto *nmd = llvmModule->getOrInsertNamedMetadata("llvm.cfi_exports");
    for (auto pairAttr : cast<ArrayAttr>(cfiExportsAttr)) {
      auto pair = cast<ArrayAttr>(pairAttr);
      if (pair.size() != 2)
        continue;
      auto funcRef = cast<FlatSymbolRefAttr>(pair[0]);
      auto thunkRef = cast<FlatSymbolRefAttr>(pair[1]);
      llvm::GlobalValue *funcGV = llvmModule->getNamedValue(funcRef.getValue());
      llvm::GlobalValue *thunkGV =
          llvmModule->getNamedValue(thunkRef.getValue());
      if (!funcGV || !thunkGV) {
        LLVM_DEBUG(llvm::dbgs()
                   << "Warning: skipping cfi_exports entry for "
                   << funcRef.getValue() << " / " << thunkRef.getValue()
                   << ": symbol not found in LLVM module\n");
        continue;
      }
      llvm::Metadata *mds[] = {llvm::ConstantAsMetadata::get(funcGV),
                               llvm::ConstantAsMetadata::get(thunkGV)};
      nmd->addOperand(llvm::MDNode::get(llvmModule->getContext(), mds));
    }
  }
  return success();
}

void ModuleTranslation::setLoopMetadata(Operation *op,
                                        llvm::Instruction *inst) {
  LoopAnnotationAttr attr =
      TypeSwitch<Operation *, LoopAnnotationAttr>(op)
          .Case<LLVM::BrOp, LLVM::CondBrOp, LLVM::SwitchOp, LLVM::InvokeOp>(
              [](auto branchOp) { return branchOp.getLoopAnnotationAttr(); })
          .Default([](auto) { return LoopAnnotationAttr(); });
  llvm::MDNode *loopMD = getLoopMetadataNode(attr, op);
  if (!loopMD)
    return;
  inst->setMetadata(llvm::LLVMContext::MD_loop, loopMD);
}

void ModuleTranslation::setDisjointFlag(Operation *op, llvm::Value *value) {
  auto iface = cast<DisjointFlagInterface>(op);
  // We do a dyn_cast here in case the value got folded into a constant.
  if (auto disjointInst = dyn_cast<llvm::PossiblyDisjointInst>(value))
    disjointInst->setIsDisjoint(iface.getIsDisjoint());
}

llvm::Type *ModuleTranslation::convertType(Type type) {
  return typeTranslator.translateType(type);
}

llvm::Value *ModuleTranslation::forwardPlaceholder(Value value) {
  if (!forwardBody || !value || value.getParentRegion() != forwardBody)
    return nullptr;
  auto *placeholder = new llvm::Argument(convertType(value.getType()));
  placeholders[value] = placeholder;
  valueMapping[value] = placeholder;
  forwardPlaceholders.insert(value);
  return placeholder;
}

/// A helper to look up remapped operands in the value remapping table.
SmallVector<llvm::Value *> ModuleTranslation::lookupValues(ValueRange values) {
  SmallVector<llvm::Value *> remapped;
  remapped.reserve(values.size());
  for (Value v : values)
    remapped.push_back(lookupValue(v));
  return remapped;
}

llvm::OpenMPIRBuilder *ModuleTranslation::getOpenMPBuilder() {
  if (!ompBuilder) {
    ompBuilder = std::make_unique<llvm::OpenMPIRBuilder>(*llvmModule);

    // Flags represented as top-level OpenMP dialect attributes are set in
    // `OpenMPDialectLLVMIRTranslationInterface::amendOperation()`. Here we set
    // the default configuration.
    llvm::OpenMPIRBuilderConfig config(
        /* IsTargetDevice = */ false, /* IsGPU = */ false,
        /* OpenMPOffloadMandatory = */ false,
        /* HasRequiresReverseOffload = */ false,
        /* HasRequiresUnifiedAddress = */ false,
        /* HasRequiresUnifiedSharedMemory = */ false,
        /* HasRequiresDynamicAllocators = */ false);
    unsigned int defaultAS =
        llvmModule->getDataLayout().getProgramAddressSpace();
    config.setDefaultTargetAS(defaultAS);
    config.setRuntimeCC(llvmModule->getTargetTriple().isSPIRV()
                            ? llvm::CallingConv::SPIR_FUNC
                            : llvm::CallingConv::C);
    ompBuilder->setConfig(std::move(config));
    ompBuilder->initialize();
  }
  return ompBuilder.get();
}

llvm::DILocation *ModuleTranslation::translateLoc(Location loc,
                                                  llvm::DILocalScope *scope) {
  return debugTranslation->translateLoc(loc, scope);
}

llvm::DIExpression *
ModuleTranslation::translateExpression(LLVM::DIExpressionAttr attr) {
  return debugTranslation->translateExpression(attr);
}

llvm::DIGlobalVariableExpression *
ModuleTranslation::translateGlobalVariableExpression(
    LLVM::DIGlobalVariableExpressionAttr attr) {
  return debugTranslation->translateGlobalVariableExpression(attr);
}

llvm::Metadata *ModuleTranslation::translateDebugInfo(LLVM::DINodeAttr attr) {
  return debugTranslation->translate(attr);
}

llvm::MDNode *
ModuleTranslation::translateDIAssignID(LLVM::DIAssignIDAttr attr) {
  return debugTranslation->translate(attr);
}

llvm::RoundingMode
ModuleTranslation::translateRoundingMode(LLVM::RoundingMode rounding) {
  return convertRoundingModeToLLVM(rounding);
}

llvm::fp::ExceptionBehavior ModuleTranslation::translateFPExceptionBehavior(
    LLVM::FPExceptionBehavior exceptionBehavior) {
  return convertFPExceptionBehaviorToLLVM(exceptionBehavior);
}

llvm::NamedMDNode *
ModuleTranslation::getOrInsertNamedModuleMetadata(StringRef name) {
  return llvmModule->getOrInsertNamedMetadata(name);
}

static std::unique_ptr<llvm::Module>
prepareLLVMModule(Operation *m, llvm::LLVMContext &llvmContext,
                  StringRef name) {
  m->getContext()->getOrLoadDialect<LLVM::LLVMDialect>();
  auto llvmModule = std::make_unique<llvm::Module>(name, llvmContext);
  if (auto dataLayoutAttr =
          m->getDiscardableAttr(LLVM::LLVMDialect::getDataLayoutAttrName())) {
    llvmModule->setDataLayout(cast<StringAttr>(dataLayoutAttr).getValue());
  } else {
    FailureOr<llvm::DataLayout> llvmDataLayout(llvm::DataLayout(""));
    if (auto iface = dyn_cast<DataLayoutOpInterface>(m)) {
      if (DataLayoutSpecInterface spec = iface.getDataLayoutSpec()) {
        llvmDataLayout =
            translateDataLayout(spec, DataLayout(iface), m->getLoc());
      }
    } else if (auto mod = dyn_cast<ModuleOp>(m)) {
      if (DataLayoutSpecInterface spec = mod.getDataLayoutSpec()) {
        llvmDataLayout =
            translateDataLayout(spec, DataLayout(mod), m->getLoc());
      }
    }
    if (failed(llvmDataLayout))
      return nullptr;
    llvmModule->setDataLayout(*llvmDataLayout);
  }
  if (auto targetTripleAttr =
          m->getDiscardableAttr(LLVM::LLVMDialect::getTargetTripleAttrName()))
    llvmModule->setTargetTriple(
        llvm::Triple(cast<StringAttr>(targetTripleAttr).getValue()));

  if (auto asmAttr = m->getDiscardableAttr(
          LLVM::LLVMDialect::getModuleLevelAsmAttrName())) {
    auto asmArrayAttr = dyn_cast<ArrayAttr>(asmAttr);
    if (!asmArrayAttr) {
      m->emitError("expected an array attribute for a module level asm");
      return nullptr;
    }

    for (Attribute elt : asmArrayAttr) {
      auto asmStrAttr = dyn_cast<StringAttr>(elt);
      if (!asmStrAttr) {
        m->emitError(
            "expected a string attribute for each entry of a module level asm");
        return nullptr;
      }
      llvmModule->appendModuleInlineAsm(asmStrAttr.getValue());
    }
  }

  return llvmModule;
}

/// Appends a compile unit's recorded lists to what the translation already put
/// in it: the globals of the module's variables, and any lists another record
/// of the same unit added. An element already there is not added again. With
/// `globalsFirst` (`llvm.dbg.cu_in_order`), the recorded globals come before
/// those of the module's variables: the record gives their order.
static void addCompileUnitLists(DebugTranslation &debugTranslation,
                                llvm::DICompileUnit *unit,
                                LLVM::DICompileUnitListsAttr lists,
                                bool globalsFirst) {
  llvm::LLVMContext &context = unit->getContext();
  auto merge = [&](auto existing, auto translated) {
    llvm::SetVector<llvm::Metadata *> elements;
    for (auto *element : existing)
      elements.insert(element);
    for (llvm::Metadata *element : translated)
      if (element)
        elements.insert(element);
    return llvm::MDTuple::get(context, elements.getArrayRef());
  };
  auto translate = [&](ArrayRef<LLVM::DINodeAttr> attrs) {
    SmallVector<llvm::Metadata *> nodes;
    for (LLVM::DINodeAttr attr : attrs)
      nodes.push_back(debugTranslation.translate(attr));
    return nodes;
  };
  if (!lists.getImportedEntities().empty())
    unit->replaceImportedEntities(merge(
        unit->getImportedEntities(), translate(lists.getImportedEntities())));
  if (!lists.getEnums().empty())
    unit->replaceEnumTypes(
        merge(unit->getEnumTypes(), translate(lists.getEnums())));
  if (!lists.getRetainedTypes().empty())
    unit->replaceRetainedTypes(
        merge(unit->getRetainedTypes(), translate(lists.getRetainedTypes())));
  // With movedPassTranslation: LLVM keeps a unit's globals as the front end
  // listed them, also those of variables a pass deleted, and never lists a
  // variable's expression that a pass made (GlobalOpt's fragments of a split
  // variable): the recorded list, in its order, is the list. The first record
  // of the unit replaces what the translation made of the module's variables
  // (`globalsRecorded` holds the units it did). It keeps a repeated
  // expression: two variables' expressions a pass made equal are one uniqued
  // node twice in it. Another record of the same unit adds what this one
  // lacks.
  if (debugTranslation.movedPassTranslation) {
    bool first = debugTranslation.globalsRecorded.insert(unit).second;
    if (!first && lists.getGlobals().empty())
      return;
    SmallVector<llvm::Metadata *> globals;
    llvm::SmallPtrSet<llvm::Metadata *, 16> listed;
    if (!first)
      for (llvm::Metadata *node : unit->getGlobalVariables())
        if (node && listed.insert(node).second)
          globals.push_back(node);
    bool added = first;
    for (LLVM::DIGlobalVariableExpressionAttr global : lists.getGlobals())
      if (llvm::Metadata *node =
              debugTranslation.translateGlobalVariableExpression(global)) {
        if (!first && listed.contains(node))
          continue;
        globals.push_back(node);
        added = true;
      }
    if (added)
      unit->replaceGlobalVariables(llvm::MDTuple::get(context, globals));
    return;
  }
  if (!lists.getGlobals().empty()) {
    SmallVector<llvm::Metadata *> globals;
    for (LLVM::DIGlobalVariableExpressionAttr global : lists.getGlobals())
      globals.push_back(
          debugTranslation.translateGlobalVariableExpression(global));
    if (globalsFirst) {
      SmallVector<llvm::Metadata *> existing(unit->getGlobalVariables().begin(),
                                             unit->getGlobalVariables().end());
      unit->replaceGlobalVariables(merge(globals, existing));
    } else {
      unit->replaceGlobalVariables(merge(unit->getGlobalVariables(), globals));
    }
  }
}

/// Reads the use-list orders the functions of `module` record
/// (`llvm.use_list_orders`) onto their values.
static LogicalResult readUseListOrders(
    Operation *module,
    DenseMap<Operation *, SmallVector<RecordedUseListOrder, 0>> &orders) {
  StringRef name = LLVMDialect::getUseListOrdersAttrName();
  for (auto func : getModuleBody(module).getOps<LLVMFuncOp>()) {
    Attribute raw = func->getDiscardableAttr(name);
    if (!raw)
      continue;
    auto entries = dyn_cast<DenseI32ArrayAttr>(raw);
    if (!entries)
      return func.emitOpError("expected a dense i32 array for ") << name;
    // The function's values, numbered as the attribute numbers them.
    SmallVector<RecordedUseListOrder> numbered;
    for (BlockArgument arg : func.getArguments())
      numbered.push_back({arg, nullptr, {}});
    for (Block &block : func.getBody()) {
      numbered.push_back({Value(), &block, {}});
      if (!block.isEntryBlock())
        for (BlockArgument arg : block.getArguments())
          numbered.push_back({arg, nullptr, {}});
      for (Operation &op : block)
        for (Value result : op.getResults())
          numbered.push_back({result, nullptr, {}});
    }
    ArrayRef<int32_t> data = entries.asArrayRef();
    if (data.empty())
      return func.emitOpError("malformed ") << name;
    if ((size_t)data.front() != numbered.size())
      continue;
    auto &list = orders[func];
    for (size_t i = 1; i < data.size();) {
      if (i + 2 > data.size() || data[i] < 0 ||
          (size_t)data[i] >= numbered.size() || data[i + 1] < 0 ||
          i + 2 + data[i + 1] > data.size())
        return func.emitOpError("malformed ") << name;
      RecordedUseListOrder order = numbered[data[i]];
      unsigned count = data[i + 1];
      llvm::SmallBitVector seen(count);
      for (int32_t place : data.slice(i + 2, count)) {
        if (place < 0 || (unsigned)place >= count || seen.test(place))
          return func.emitOpError("expected a permutation in ") << name;
        seen.set(place);
        order.order.push_back(place);
      }
      list.push_back(std::move(order));
      i += 2 + count;
    }
  }
  return success();
}

size_t mlir::applyUseListOrders(llvm::Module &module,
                                ArrayRef<LLVMUseListOrder> orders) {
  llvm::sortUseListsAsBitcodeReaderWould(module);
  size_t skipped = 0;
  for (const LLVMUseListOrder &order : orders) {
    llvm::Value *value = order.value;
    if (!value) {
      ++skipped;
      continue;
    }
    SmallVector<const llvm::Use *, 8> uses;
    SmallVector<const llvm::Use *, 1> byConstants;
    for (const llvm::Use &use : value->uses()) {
      if (isa<llvm::Instruction>(use.getUser()))
        uses.push_back(&use);
      else
        byConstants.push_back(&use);
    }
    // A block's order of one more place than its uses by instructions places
    // its use by a constant (its BlockAddress) too, as the reader's last.
    if (isa<llvm::BasicBlock>(value) && byConstants.size() == 1 &&
        order.order.size() == uses.size() + 1)
      uses.push_back(byConstants.front());
    if (uses.size() != order.order.size()) {
      ++skipped;
      continue;
    }
    DenseMap<const llvm::Use *, unsigned> key;
    for (auto [i, place] : llvm::enumerate(order.order))
      key[uses[place]] = i;
    // Uses by constants (block addresses) go last, in their order.
    unsigned next = uses.size();
    for (const llvm::Use &use : value->uses())
      key.try_emplace(&use, next++);
    value->sortUseList([&](const llvm::Use &l, const llvm::Use &r) {
      return key.lookup(&l) < key.lookup(&r);
    });
  }
  return skipped;
}

bool mlir::useListOrdersForWriting(llvm::Module &module,
                                   ArrayRef<LLVMUseListOrder> orders,
                                   std::vector<llvm::UseListOrder> &records,
                                   size_t &skipped) {
  skipped = 0;
  records.clear();
  // The order each value ends with: applyUseListOrders applies them in turn.
  DenseMap<const llvm::Value *, const LLVMUseListOrder *> last;
  for (const LLVMUseListOrder &order : orders) {
    llvm::Value *value = order.value;
    if (!value) {
      ++skipped;
      continue;
    }
    unsigned byInstructions = 0, others = 0;
    for (const llvm::Use &use : value->uses())
      ++(isa<llvm::Instruction>(use.getUser()) ? byInstructions : others);
    // A block's order that places its BlockAddress's use too
    // (applyUseListOrders): apply the orders.
    if (isa<llvm::BasicBlock>(value) && others == 1 &&
        order.order.size() == byInstructions + 1)
      return false;
    if (byInstructions != order.order.size()) {
      ++skipped;
      continue;
    }
    // Where uses by constants go among the others is the writer's to work
    // out from the sorted use list.
    if (others)
      return false;
    last[value] = &order;
  }
  if (last.empty())
    return true;
  // The writer's records, in the order its prediction (predictUseListOrder)
  // makes them: functions last to first, each value where the prediction
  // first visits it. A value whose order is the reader's has none.
  llvm::SmallPtrSet<const llvm::Value *, 16> visited;
  auto visit = [&](const llvm::Value *value, const llvm::Function &func) {
    auto it = last.find(value);
    if (it == last.end() || !visited.insert(value).second)
      return;
    ArrayRef<unsigned> order = it->second->order;
    bool identity = true;
    for (auto [place, readerIndex] : llvm::enumerate(order))
      identity &= place == readerIndex;
    if (identity || order.size() < 2)
      return;
    llvm::UseListOrder record(value, &func, order.size());
    for (auto [place, readerIndex] : llvm::enumerate(order))
      record.Shuffle[readerIndex] = place;
    records.push_back(std::move(record));
  };
  for (const llvm::Function &func : llvm::reverse(module)) {
    if (func.isDeclaration())
      continue;
    auto visitMetadata = [&](llvm::Metadata *md) {
      if (auto *vam = dyn_cast_or_null<llvm::ValueAsMetadata>(md))
        visit(vam->getValue(), func);
      else if (auto *list = dyn_cast_or_null<llvm::DIArgList>(md))
        for (llvm::ValueAsMetadata *vam : list->getArgs())
          visit(vam->getValue(), func);
    };
    for (const llvm::BasicBlock &block : func)
      visit(&block, func);
    for (const llvm::Argument &arg : func.args())
      visit(&arg, func);
    for (const llvm::BasicBlock &block : func)
      for (const llvm::Instruction &inst : block) {
        for (llvm::DbgVariableRecord &record :
             llvm::filterDbgVars(inst.getDbgRecordRange())) {
          visitMetadata(record.getRawLocation());
          if (record.isDbgAssign())
            visitMetadata(record.getRawAddress());
        }
        for (const llvm::Value *operand : inst.operands()) {
          if (isa<llvm::Constant>(operand))
            visit(operand, func);
          if (auto *mav = dyn_cast<llvm::MetadataAsValue>(operand))
            visitMetadata(mav->getMetadata());
        }
        visit(&inst, func);
      }
  }
  // The writer takes a function's records from the back as it writes the
  // function, the first function's first: the prediction's own order.
  return true;
}

std::unique_ptr<llvm::Module>
mlir::translateModuleToLLVMIR(Operation *module, llvm::LLVMContext &llvmContext,
                              StringRef name, bool disableVerification,
                              bool useStrictGEPFolderForGlobals) {
  std::vector<LLVMUseListOrder> useListOrders;
  std::unique_ptr<llvm::Module> llvmModule = translateModuleToLLVMIR(
      module, llvmContext, name, disableVerification, &useListOrders,
      /*movedPassTranslation=*/false, useStrictGEPFolderForGlobals);
  if (llvmModule && !useListOrders.empty())
    applyUseListOrders(*llvmModule, useListOrders);
  return llvmModule;
}

std::unique_ptr<llvm::Module> mlir::translateModuleToLLVMIR(
    Operation *module, llvm::LLVMContext &llvmContext, StringRef name,
    bool disableVerification, std::vector<LLVMUseListOrder> *useListOrders,
    bool movedPassTranslation, bool useStrictGEPFolderForGlobals,
    bool bodiesAsWritten) {
  if (!satisfiesLLVMModule(module)) {
    module->emitOpError("can not be translated to an LLVMIR module");
    return nullptr;
  }

  std::unique_ptr<llvm::Module> llvmModule =
      prepareLLVMModule(module, llvmContext, name);
  if (!llvmModule)
    return nullptr;

  DenseMap<Operation *, SmallVector<RecordedUseListOrder, 0>>
      recordedUseListOrders;
  if (movedPassTranslation &&
      failed(readUseListOrders(module, recordedUseListOrders)))
    return nullptr;

  // The functions' values the constants' use times name, before the
  // legalization adds blocks. Only the moved passes write the times.
  DenseMap<Operation *, SmallVector<Value, 0>> constTimesNumbering;
  if (movedPassTranslation)
    module->walk([&](LLVM::LLVMFuncOp func) {
      auto constTimes = func->getAttrOfType<DenseI32ArrayAttr>(
          "llvm.const_use_times_by_value");
      if (!constTimes || constTimes.empty())
        return;
      SmallVector<Value, 0> &numbered = constTimesNumbering[func];
      for (BlockArgument arg : func.getArguments())
        numbered.push_back(arg);
      for (Block &block : func.getBody()) {
        numbered.push_back(Value());
        if (!block.isEntryBlock())
          for (BlockArgument arg : block.getArguments())
            numbered.push_back(arg);
        for (Operation &op : block)
          for (Value result : op.getResults())
            numbered.push_back(result);
      }
    });

  LLVM::ensureDistinctSuccessors(module, movedPassTranslation);
  // A producer that knows the module's debug expressions are all legal (as
  // LLVM IR's verifier accepts them: DW_OP_LLVM_fragment only last) says so
  // (`llvm.di_expressions_legal`); the legalization, which would leave them
  // as they are, is skipped.
  if (!module->removeAttr("llvm.di_expressions_legal"))
    LLVM::legalizeDIExpressionsRecursively(module);

  ModuleTranslation translator(module, std::move(llvmModule));
  translator.useStrictGEPFolderForGlobals = useStrictGEPFolderForGlobals;
  translator.recordedUseListOrders = std::move(recordedUseListOrders);
  translator.constTimesNumbering = std::move(constTimesNumbering);
  translator.movedPassTranslation = movedPassTranslation;
  translator.bodiesAsWritten = bodiesAsWritten;
  translator.debugTranslation->movedPassTranslation = movedPassTranslation;
  // A producer that asks (`llvm.di_record_odr_members`) gets the ODR types'
  // member declarations in the order their nodes were made
  // (`llvm.di_odr_members`).
  std::vector<Attribute> odrMembersMade;
  bool recordODRMembers =
      module->removeAttr("llvm.di_record_odr_members") != nullptr;
  if (recordODRMembers)
    translator.debugTranslation->odrMembersMade = &odrMembersMade;
  llvm::IRBuilder<llvm::TargetFolder> llvmBuilder(
      llvmContext,
      llvm::TargetFolder(translator.getLLVMModule()->getDataLayout()));

  // Convert module before functions and operations inside, so dialect
  // attributes can be used to change dialect-specific global configurations via
  // `amendOperation()`. These configurations can then influence the translation
  // of operations afterwards.
  if (failed(translator.convertOperation(*module, llvmBuilder)))
    return nullptr;

  // Debug attributes to translate first (`llvm.di_translate_first`): when the
  // LLVM context unifies ODR types, the first definition translated stands
  // for every form of its type, so a producer that translates one module as
  // several has each keep the same one.
  if (auto first = module->getAttrOfType<ArrayAttr>("llvm.di_translate_first"))
    for (Attribute attr : first)
      if (auto node = dyn_cast<LLVM::DINodeAttr>(attr))
        (void)translator.debugTranslation->translate(node);
  // Of those, the ones the module keeps though nothing else names them
  // (`llvm.di_pin_first`), listed in `!mlir.odr_first` for the final
  // link, which drops the list once it has read the module.
  if (auto pin = module->getAttrOfType<ArrayAttr>("llvm.di_pin_first")) {
    llvm::NamedMDNode *list =
        translator.llvmModule->getOrInsertNamedMetadata("mlir.odr_first");
    for (Attribute attr : pin)
      if (auto node = dyn_cast<LLVM::DINodeAttr>(attr))
        if (llvm::MDNode *md = translator.debugTranslation->translate(node))
          list->addOperand(md);
    module->removeAttr("llvm.di_pin_first");
  }

  if (failed(translator.convertComdats()))
    return nullptr;
  if (failed(translator.convertFunctionSignatures()))
    return nullptr;
  if (failed(translator.convertGlobalsAndAliases()))
    return nullptr;
  if (failed(translator.createTBAAMetadata()))
    return nullptr;
  if (failed(translator.createIdentMetadata()))
    return nullptr;
  if (failed(translator.createRoAfterInitMetadata()))
    return nullptr;
  if (failed(translator.createPseudoProbeDescMetadata()))
    return nullptr;
  if (failed(translator.createCommandlineMetadata()))
    return nullptr;
  if (failed(translator.createDependentLibrariesMetadata()))
    return nullptr;
  // With movedPassTranslation, llvm.cfi_exports follows the module flags, as
  // lowertypetests (which makes it) leaves it.
  if (!movedPassTranslation)
    if (failed(translator.createCfiExportsMetadata()))
      return nullptr;

  // Convert other top-level operations if possible.
  for (Operation &o : getModuleBody(module).getOperations()) {
    if (!isa<LLVM::LLVMFuncOp, LLVM::AliasOp, LLVM::GlobalOp,
             LLVM::GlobalCtorsOp, LLVM::GlobalDtorsOp, LLVM::ComdatOp,
             LLVM::IFuncOp>(&o) &&
        !o.hasTrait<OpTrait::IsTerminator>() &&
        failed(translator.convertOperation(o, llvmBuilder))) {
      return nullptr;
    }
  }
  if (movedPassTranslation && failed(translator.createCfiExportsMetadata()))
    return nullptr;

  // Operations in function bodies with symbolic references must be converted
  // after the top-level operations they refer to are declared, so we do it
  // last.
  if (failed(translator.convertFunctions()))
    return nullptr;

  // Now that all MLIR blocks are resolved into LLVM ones, patch block address
  // constants to point to the correct blocks.
  if (failed(translator.convertUnresolvedBlockAddress()))
    return nullptr;

  // Add the necessary debug info module flags, if they were not encoded in MLIR
  // beforehand.
  translator.debugTranslation->addModuleFlagsIfNotPresent();

  // Call the OpenMP IR Builder callbacks prior to verifying the module
  if (auto *ompBuilder = translator.getOpenMPBuilder())
    ompBuilder->finalize();

  // Compile units that nothing in the module points at, and units with lists.
  // Translating one registers it in `!llvm.dbg.cu`, and the translation is
  // memoised, so a unit that some subprogram also reached is not listed twice.
  // This runs after the functions so that the reachable units keep their
  // original position in the list and these are appended.
  //
  // Not gated on `debugEmissionIsEnabled`: that asks whether any op carries a
  // real location, and this attribute exists for the case where none does.
  llvm::SetVector<llvm::MDNode *> listedUnits;
  if (Attribute rawCompileUnits =
          module->getAttr(LLVM::LLVMDialect::getDebugCompileUnitsAttrName())) {
    // An error, not a warning: the export's job is to produce correct IR or
    // say why it cannot, and `getAttrOfType` would have silently handed back
    // null for a single `#llvm.di_compile_unit` written without brackets.
    auto compileUnits = dyn_cast<ArrayAttr>(rawCompileUnits);
    if (!compileUnits) {
      module->emitError("expected an array for ")
          << LLVM::LLVMDialect::getDebugCompileUnitsAttrName();
      return nullptr;
    }
    // Both diagnostics name the element, so the bad one can be found.
    for (auto [index, attr] : llvm::enumerate(compileUnits)) {
      // `dyn_cast_if_present` rather than `dyn_cast`: the array comes from the
      // module being translated, so a null element is possible and belongs on
      // the error path below rather than in an assertion.
      auto lists = dyn_cast_if_present<LLVM::DICompileUnitListsAttr>(attr);
      auto compileUnit =
          lists ? lists.getCompileUnit()
                : dyn_cast_if_present<LLVM::DICompileUnitAttr>(attr);
      if (!compileUnit) {
        module->emitError("expected element ")
            << index << " of "
            << LLVM::LLVMDialect::getDebugCompileUnitsAttrName()
            << " to be a di_compile_unit or a di_compile_unit_lists, got "
            << attr;
        return nullptr;
      }
      // Dropping it silently would undo the point of recording it.
      llvm::DICompileUnit *unit =
          translator.debugTranslation->translate(compileUnit);
      if (!unit) {
        module->emitError("failed to translate element ")
            << index << " of "
            << LLVM::LLVMDialect::getDebugCompileUnitsAttrName() << ": "
            << compileUnit;
        return nullptr;
      }
      if (lists)
        addCompileUnitLists(
            *translator.debugTranslation, unit, lists,
            module->hasAttr(
                LLVM::LLVMDialect::getDebugCompileUnitsInOrderAttrName()));
      listedUnits.insert(unit);
    }
  }
  if (module->hasAttr(LLVM::LLVMDialect::getDebugCompileUnitsInOrderAttrName()))
    if (llvm::NamedMDNode *units = translator.llvmModule->getNamedMetadata(
            LLVM::LLVMDialect::getDebugCompileUnitsAttrName())) {
      llvm::SetVector<llvm::MDNode *> order = listedUnits;
      for (llvm::MDNode *unit : units->operands())
        order.insert(unit);
      units->clearOperands();
      for (llvm::MDNode *unit : order)
        units->addOperand(unit);
    }

  // After the compile units' lists, which can hold template parameters too.
  translator.debugTranslation->resolveTemplateValues();

  // A function whose signature an interprocedural pass changed (LLVM's
  // DeadArgumentElimination) has a subprogram whose type is called with
  // DW_CC_nocall. LLVM mutates the subprogram in place, so every reference to
  // it sees the change; the translation does the same once all references
  // exist. Only a moved dead-argument-elimination pass marks a function so.
  // The module lists the subprograms so marked too (its attribute of the same
  // name): a function the inliner later inlined everywhere and deleted leaves
  // inlined scopes that name its subprogram, whose type LLVM changed as well.
  // This runs after the compile units' lists: a subprogram that only a list
  // names (the scope of a retained type) is translated there.
  if (movedPassTranslation) {
    auto noCall = [](llvm::DISubprogram *sp) {
      if (!sp || !sp->getType() ||
          sp->getType()->getCC() == llvm::dwarf::DW_CC_nocall)
        return;
      auto temp = sp->getType()->cloneWithCC(llvm::dwarf::DW_CC_nocall);
      sp->replaceType(llvm::MDNode::replaceWithPermanent(std::move(temp)));
    };
    for (auto func : getModuleBody(module).getOps<LLVM::LLVMFuncOp>()) {
      if (!func->hasAttr(LLVM::LLVMDialect::getSubprogramNoCallAttrName()))
        continue;
      if (llvm::Function *llvmFunc = translator.lookupFunction(func.getName()))
        noCall(llvmFunc->getSubprogram());
    }
    if (auto list = module->getAttrOfType<ArrayAttr>(
            LLVM::LLVMDialect::getSubprogramNoCallAttrName()))
      for (Attribute attr : list)
        if (auto sp = dyn_cast<LLVM::DISubprogramAttr>(attr)) {
          // Only a subprogram something translated names: one that nothing
          // names any more is not made for the mark.
          llvm::MDNode *node = translator.debugTranslation->lookupNode(sp);
          if (!node && sp.getId())
            node = translator.debugTranslation->lookupNode(sp.getId());
          noCall(dyn_cast_or_null<llvm::DISubprogram>(node));
        }
  }

  // The distinct nodes translated for the distinct IDs (of debug attributes
  // and type identifiers) and debug attributes the module numbers
  // (`llvm.di_distinct_ids`, with `llvm.di_distinct_numbers`), as pairs of a
  // number and a node, written as two operands of `!llvm.di_distinct_ids`: a
  // tuple holding the numbers as one i64 array and a tuple of the nodes, in the
  // same order. A producer that splits one module into several, each translated
  // with its own copies of the nodes their code shares, says so which nodes are
  // copies of one, for the link that joins them to merge.
  if (auto ids = module->getAttrOfType<ArrayAttr>("llvm.di_distinct_ids"))
    if (auto numbers = module->getAttrOfType<DenseI64ArrayAttr>(
            "llvm.di_distinct_numbers");
        numbers && numbers.size() == ids.size()) {
      llvm::LLVMContext &llvmContext = translator.llvmModule->getContext();
      llvm::NamedMDNode *named =
          translator.llvmModule->getOrInsertNamedMetadata(
              "llvm.di_distinct_ids");
      // With `llvm.di_number_uniqued`, the uniqued composite types too: a
      // recursive one is a cycle of uniqued nodes, which the link's context
      // does not unify with its copy from another module.
      bool uniqued = module->hasAttr("llvm.di_number_uniqued");
      llvm::SmallVector<uint64_t> pairNumbers;
      llvm::SmallVector<llvm::Metadata *> pairNodes;
      for (auto [id, number] : llvm::zip(ids, numbers.asArrayRef())) {
        llvm::MDNode *node = translator.debugTranslation->lookupNode(id);
        if (auto distinct = dyn_cast<DistinctAttr>(id); !node && distinct)
          node = translator.distinctTypeIdNodes.lookup(distinct);
        if (node && (node->isDistinct() ||
                     (uniqued && isa<llvm::DICompositeType>(node)))) {
          pairNumbers.push_back(number);
          pairNodes.push_back(node);
        }
      }
      if (!pairNodes.empty()) {
        named->addOperand(llvm::MDTuple::get(
            llvmContext,
            {llvm::ConstantAsMetadata::get(
                llvm::ConstantDataArray::get(llvmContext, pairNumbers))}));
        named->addOperand(llvm::MDTuple::get(llvmContext, pairNodes));
      }
    }
  // LLVM's nameless functions (MergeFunctions leaves one when it merges two
  // interposable functions), which an MLIR symbol cannot be, carry the
  // import's prefix for nameless globals: with movedPassTranslation they are
  // written nameless.
  // Only a local definition: one another module of a split library refers to
  // is external there, and keeps its name to link by.
  if (movedPassTranslation)
    for (auto function : getModuleBody(module).getOps<LLVMFuncOp>())
      if (function.getName().starts_with("mlir.llvm.nameless_global"))
        if (llvm::Function *llvmFunc =
                translator.lookupFunction(function.getName());
            llvmFunc && llvmFunc->hasLocalLinkage())
          llvmFunc->setName("");
  // A variable a pass made that LLVM's pass leaves nameless (the vtable with
  // the bytes of WholeProgramDevirt's virtual constant propagation) carries
  // a prefix of its own: the import's nameless variables keep their names.
  if (movedPassTranslation)
    for (auto global : getModuleBody(module).getOps<GlobalOp>())
      if (global.getSymName().starts_with("mlir.llvm.nameless_variable"))
        if (llvm::GlobalValue *gv = translator.lookupGlobal(global);
            gv && gv->hasLocalLinkage())
          gv->setName("");

  if (!disableVerification &&
      llvm::verifyModule(*translator.llvmModule, &llvm::errs()))
    return nullptr;

  if (useListOrders)
    *useListOrders = std::move(translator.useListOrders);
  if (recordODRMembers)
    module->setAttr("llvm.di_odr_members",
                    ArrayAttr::get(module->getContext(), odrMembersMade));
  return std::move(translator.llvmModule);
}
