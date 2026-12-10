//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements lowering of CIR attributes and operations directly to
// LLVMIR.
//
//===----------------------------------------------------------------------===//

#include "CIROpenMPHelpers.h"
#include "mlir/Analysis/TopologicalSortUtils.h"
#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/Dialect/OpenMP/OpenMPDialect.h"
#include "mlir/IR/DialectRegistry.h"
#include "mlir/Target/LLVMIR/Dialect/OpenMP/OpenMPToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/LLVMTranslationInterface.h"
#include "mlir/Target/LLVMIR/ModuleTranslation.h"
#include "clang/AST/Decl.h"
#include "clang/Basic/SourceManager.h"
#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/OpenMP/RegisterOpenMPExtensions.h"
#include "clang/CIR/MissingFeatures.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Analysis/ObjCARCUtil.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/Frontend/OpenMP/OMPIRBuilder.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constant.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Metadata.h"
#include "llvm/ProfileData/InstrProf.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/VirtualFileSystem.h"

using namespace llvm;

namespace cir {
namespace direct {

namespace {
struct GlobalConstantPtrAuthFixup {
  uint64_t ByteOffset;
  uint32_t Key;
  uint64_t Discriminator;
  bool AddressDiscriminated;
};

static const clang::FunctionDecl *
getFunctionDeclFromASTAttr(mlir::Attribute astAttr) {
  if (auto fnAST = mlir::dyn_cast_or_null<cir::ASTFunctionDeclAttr>(astAttr))
    return fnAST.getAst();
  if (auto methodAST =
          mlir::dyn_cast_or_null<cir::ASTCXXMethodDeclAttr>(astAttr))
    return methodAST.getAst();
  return nullptr;
}

static constexpr llvm::StringLiteral kPreserveAccessIndexDITypeAttrName =
    "cir.preserve_access_index.di_type";

static llvm::DINodeArray
collectLLVMBTFDeclTagAnnotations(LLVMContext &llvmCtx,
                                 mlir::ArrayAttr annotations) {
  llvm::SmallVector<llvm::Metadata *> result;
  if (annotations) {
    result.reserve(annotations.size());
    for (mlir::Attribute annot : annotations) {
      auto value = mlir::dyn_cast<mlir::StringAttr>(annot);
      if (!value)
        continue;
      result.push_back(llvm::MDTuple::get(
          llvmCtx, {llvm::MDString::get(llvmCtx, "btf_decl_tag"),
                    llvm::MDString::get(llvmCtx, value.getValue())}));
    }
  }
  return llvm::DINodeArray(
      result.empty() ? nullptr : llvm::MDTuple::get(llvmCtx, result));
}

static llvm::DINodeArray
collectLLVMBTFTypeTagAnnotations(LLVMContext &llvmCtx,
                                 llvm::ArrayRef<std::string> annotations) {
  llvm::SmallVector<llvm::Metadata *> result;
  result.reserve(annotations.size());
  for (llvm::StringRef value : annotations) {
    result.push_back(llvm::MDTuple::get(
        llvmCtx, {llvm::MDString::get(llvmCtx, "btf_type_tag"),
                  llvm::MDString::get(llvmCtx, value)}));
  }
  return llvm::DINodeArray(
      result.empty() ? nullptr : llvm::MDTuple::get(llvmCtx, result));
}

static llvm::DIDerivedType *rebuildDIDerivedTypePreservingAttrs(
    llvm::LLVMContext &llvmCtx, const llvm::DIDerivedType *derived,
    llvm::DIType *newBase, llvm::DINodeArray annotations = nullptr) {
  if (!annotations)
    annotations = derived->getAnnotations();
  return llvm::DIDerivedType::get(
      llvmCtx, derived->getTag(), derived->getName(), derived->getFile(),
      derived->getLine(), derived->getScope(), newBase,
      derived->getRawSizeInBits(), derived->getAlignInBits(),
      derived->getRawOffsetInBits(), derived->getDWARFAddressSpace(),
      derived->getPtrAuthData(), derived->getFlags(), derived->getExtraData(),
      annotations);
}

static bool hasPreserveAccessIndexQualifierTag(llvm::DIType *type,
                                               unsigned tag) {
  auto *derived = llvm::dyn_cast_or_null<llvm::DIDerivedType>(type);
  return derived && derived->getTag() == tag;
}

static llvm::DIType *
wrapPreserveAccessIndexQualifier(llvm::LLVMContext &llvmCtx, llvm::DIType *base,
                                 unsigned tag) {
  if (!base || hasPreserveAccessIndexQualifierTag(base, tag))
    return base;
  return llvm::DIDerivedType::get(
      llvmCtx, tag, "", /*File=*/nullptr, /*Line=*/0, /*Scope=*/nullptr, base,
      static_cast<uint64_t>(0), static_cast<uint32_t>(0),
      static_cast<uint64_t>(0), /*DWARFAddressSpace=*/std::nullopt,
      /*PtrAuthData=*/std::nullopt, llvm::DINode::FlagZero,
      /*ExtraData=*/nullptr);
}

static bool getPreserveAccessIndexBoolAt(mlir::ArrayAttr values, size_t index) {
  if (!values || index >= values.size())
    return false;
  if (auto value = mlir::dyn_cast<mlir::BoolAttr>(values[index]))
    return value.getValue();
  return false;
}

static llvm::DIType *
rebuildPreserveAccessIndexDIType(llvm::LLVMContext &llvmCtx,
                                 mlir::Operation *op, llvm::DIType *seedType) {
  if (!seedType)
    return nullptr;

  auto pointerTagLevels = op->getAttrOfType<mlir::ArrayAttr>(
      "cir.debug.pointer_chain_btf_type_tags");
  auto pointeeConstLevels = op->getAttrOfType<mlir::ArrayAttr>(
      "cir.debug.pointer_chain_pointee_const");
  auto pointeeVolatileLevels = op->getAttrOfType<mlir::ArrayAttr>(
      "cir.debug.pointer_chain_pointee_volatile");
  auto pointeeRestrictLevels = op->getAttrOfType<mlir::ArrayAttr>(
      "cir.debug.pointer_chain_pointee_restrict");

  auto rebuildPointerChain = [&](auto &&self, llvm::DIType *type,
                                 size_t level) -> llvm::DIType * {
    auto *derived = llvm::dyn_cast_or_null<llvm::DIDerivedType>(type);
    if (!derived || derived->getTag() != llvm::dwarf::DW_TAG_pointer_type)
      return type;

    llvm::DIType *newBase = self(self, derived->getBaseType(), level + 1);
    if (getPreserveAccessIndexBoolAt(pointeeRestrictLevels, level))
      newBase = wrapPreserveAccessIndexQualifier(
          llvmCtx, newBase, llvm::dwarf::DW_TAG_restrict_type);
    if (getPreserveAccessIndexBoolAt(pointeeVolatileLevels, level))
      newBase = wrapPreserveAccessIndexQualifier(
          llvmCtx, newBase, llvm::dwarf::DW_TAG_volatile_type);
    if (getPreserveAccessIndexBoolAt(pointeeConstLevels, level))
      newBase = wrapPreserveAccessIndexQualifier(
          llvmCtx, newBase, llvm::dwarf::DW_TAG_const_type);

    llvm::DINodeArray annotations = derived->getAnnotations();
    if (pointerTagLevels && level < pointerTagLevels.size()) {
      if (auto tagGroup =
              mlir::dyn_cast<mlir::ArrayAttr>(pointerTagLevels[level])) {
        llvm::SmallVector<std::string, 2> tags;
        tags.reserve(tagGroup.size());
        for (mlir::Attribute attr : tagGroup)
          if (auto value = mlir::dyn_cast<mlir::StringAttr>(attr))
            tags.push_back(value.getValue().str());
        if (!tags.empty())
          annotations = collectLLVMBTFTypeTagAnnotations(llvmCtx, tags);
      }
    }

    if (newBase == derived->getBaseType() &&
        annotations.get() == derived->getAnnotations().get())
      return type;
    return rebuildDIDerivedTypePreservingAttrs(llvmCtx, derived, newBase,
                                               annotations);
  };

  llvm::DIType *newType = rebuildPointerChain(rebuildPointerChain, seedType, 0);
  if (op->hasAttr("cir.debug.typedef_const"))
    newType = wrapPreserveAccessIndexQualifier(llvmCtx, newType,
                                               llvm::dwarf::DW_TAG_const_type);
  if (op->hasAttr("cir.debug.typedef_volatile"))
    newType = wrapPreserveAccessIndexQualifier(
        llvmCtx, newType, llvm::dwarf::DW_TAG_volatile_type);
  if (op->hasAttr("cir.debug.typedef_restrict"))
    newType = wrapPreserveAccessIndexQualifier(
        llvmCtx, newType, llvm::dwarf::DW_TAG_restrict_type);

  if (auto typedefNameAttr =
          op->getAttrOfType<mlir::StringAttr>("cir.debug.typedef_name")) {
    llvm::DIFile *typedefFile = nullptr;
    if (auto typedefFileAttr =
            op->getAttrOfType<mlir::StringAttr>("cir.debug.typedef_file")) {
      llvm::StringRef typedefPath = typedefFileAttr.getValue();
      if (!typedefPath.empty())
        typedefFile = llvm::DIFile::get(llvmCtx, typedefPath, "");
    }
    unsigned typedefLine = 0;
    if (auto typedefLineAttr =
            op->getAttrOfType<mlir::IntegerAttr>("cir.debug.typedef_line"))
      typedefLine = static_cast<unsigned>(typedefLineAttr.getInt());
    llvm::DINodeArray typedefAnnotations = collectLLVMBTFDeclTagAnnotations(
        llvmCtx,
        op->getAttrOfType<mlir::ArrayAttr>("cir.debug.typedef_btf_decl_tag"));
    newType = llvm::DIDerivedType::get(
        llvmCtx, llvm::dwarf::DW_TAG_typedef, typedefNameAttr.getValue(),
        typedefFile, typedefLine, /*Scope=*/nullptr, newType,
        static_cast<uint64_t>(0), static_cast<uint32_t>(0),
        static_cast<uint64_t>(0), /*DWARFAddressSpace=*/std::nullopt,
        /*PtrAuthData=*/std::nullopt, llvm::DINode::FlagZero,
        /*ExtraData=*/nullptr, typedefAnnotations);
  }

  if (op->hasAttr("cir.debug.qual_const"))
    newType = wrapPreserveAccessIndexQualifier(llvmCtx, newType,
                                               llvm::dwarf::DW_TAG_const_type);
  if (op->hasAttr("cir.debug.qual_volatile"))
    newType = wrapPreserveAccessIndexQualifier(
        llvmCtx, newType, llvm::dwarf::DW_TAG_volatile_type);
  if (op->hasAttr("cir.debug.qual_restrict"))
    newType = wrapPreserveAccessIndexQualifier(
        llvmCtx, newType, llvm::dwarf::DW_TAG_restrict_type);
  return newType;
}

static void clearPreserveAccessIndexDebugAttrs(mlir::Operation *op) {
  op->removeAttr(kPreserveAccessIndexDITypeAttrName);
  op->removeAttr("cir.debug.qual_const");
  op->removeAttr("cir.debug.qual_volatile");
  op->removeAttr("cir.debug.qual_restrict");
  op->removeAttr("cir.debug.typedef_name");
  op->removeAttr("cir.debug.typedef_btf_decl_tag");
  op->removeAttr("cir.debug.typedef_file");
  op->removeAttr("cir.debug.typedef_line");
  op->removeAttr("cir.debug.typedef_const");
  op->removeAttr("cir.debug.typedef_volatile");
  op->removeAttr("cir.debug.typedef_restrict");
  op->removeAttr("cir.debug.pointer_chain_btf_type_tags");
  op->removeAttr("cir.debug.pointer_chain_pointee_const");
  op->removeAttr("cir.debug.pointer_chain_pointee_volatile");
  op->removeAttr("cir.debug.pointer_chain_pointee_restrict");
}

static void emitOpenMPDeclareTargetIndirectFunction(
    mlir::LLVM::LLVMFuncOp funcOp, llvm::Function *llvmFunc,
    mlir::LLVM::ModuleTranslation &moduleTranslation) {
  llvm::OpenMPIRBuilder *ompBuilder = moduleTranslation.getOpenMPBuilder();
  if (!ompBuilder || !llvmFunc || llvmFunc->isDeclaration())
    return;

  const clang::FunctionDecl *funcDecl =
      getFunctionDeclFromASTAttr(funcOp->getAttr("ast"));
  if (!funcDecl)
    return;

  std::optional<clang::OMPDeclareTargetDeclAttr *> activeAttr =
      clang::OMPDeclareTargetDeclAttr::getActiveAttr(funcDecl);
  if (!activeAttr || !(*activeAttr)->getIndirect())
    return;

  if (ompBuilder->Config.isTargetDevice()) {
    if (auto declareTargetAttr = mlir::dyn_cast<mlir::omp::DeclareTargetAttr>(
            funcOp->getAttr("omp.declare_target"))) {
      if (auto deviceType = declareTargetAttr.getDeviceType();
          deviceType &&
          deviceType.getValue() == mlir::omp::DeclareTargetDeviceType::host)
        return;
    }
  }

  llvm::Module *llvmModule = moduleTranslation.getLLVMModule();
  auto vfs = llvm::vfs::getRealFileSystem();
  clang::SourceManager &sm = funcDecl->getASTContext().getSourceManager();
  clang::SourceLocation beginLoc = funcDecl->getCanonicalDecl()->getBeginLoc();
  auto fileInfoCallBack = [&]() -> std::tuple<std::string, uint64_t> {
    clang::PresumedLoc pLoc = sm.getPresumedLoc(beginLoc);
    if (!pLoc.isValid())
      return {"", 0};
    if (!vfs->exists(pLoc.getFilename()))
      pLoc = sm.getPresumedLoc(beginLoc, /*UseLineDirectives=*/false);
    if (!pLoc.isValid())
      return {"", 0};
    return {std::string(pLoc.getFilename()), pLoc.getLine()};
  };

  llvm::TargetRegionEntryInfo entryInfo = ompBuilder->getTargetEntryUniqueInfo(
      fileInfoCallBack, *vfs, funcDecl->getName());
  llvm::SmallString<128> entryName;
  ompBuilder->OffloadInfoManager.getTargetRegionEntryFnName(entryName,
                                                            entryInfo);

  llvm::GlobalValue *addr = llvmFunc;
  if (ompBuilder->Config.isTargetDevice()) {
    llvm::LLVMContext &llvmCtx = llvmModule->getContext();
    const llvm::DataLayout &dl = llvmModule->getDataLayout();
    llvm::PointerType *fnPtrTy =
        llvm::PointerType::get(llvmCtx, dl.getProgramAddressSpace());
    addr = new llvm::GlobalVariable(
        *llvmModule, fnPtrTy,
        /*isConstant=*/true, llvm::GlobalValue::ExternalLinkage, llvmFunc,
        entryName, /*InsertBefore=*/nullptr, llvm::GlobalValue::NotThreadLocal,
        dl.getDefaultGlobalsAddressSpace());
    addr->setVisibility(llvm::GlobalValue::ProtectedVisibility);
  }

  ompBuilder->OffloadInfoManager.registerDeviceGlobalVarEntryInfo(
      entryName, addr, llvmModule->getDataLayout().getPointerSize(),
      llvm::OffloadEntriesInfoManager::OMPTargetGlobalVarEntryIndirect,
      llvm::GlobalValue::WeakODRLinkage);
}

static llvm::MDNode *buildAllocTokenMetadata(mlir::ArrayAttr payload,
                                             llvm::LLVMContext &llvmCtx) {
  if (payload.empty())
    return llvm::MDNode::get(llvmCtx, {});
  if (payload.size() != 2)
    return nullptr;

  auto typeNameAttr = mlir::dyn_cast<mlir::StringAttr>(payload[0]);
  if (!typeNameAttr)
    return nullptr;

  bool containsPointer = false;
  if (auto boolAttr = mlir::dyn_cast<mlir::BoolAttr>(payload[1])) {
    containsPointer = boolAttr.getValue();
  } else if (auto intAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[1])) {
    containsPointer = intAttr.getInt() != 0;
  } else {
    return nullptr;
  }

  llvm::Metadata *metadata[] = {
      llvm::MDString::get(llvmCtx, typeNameAttr.getValue()),
      llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
          llvm::Type::getInt1Ty(llvmCtx), containsPointer))};
  return llvm::MDNode::get(llvmCtx, metadata);
}

static llvm::Constant *getNestedStorageAddress(llvm::Constant *baseAddress,
                                               llvm::Type *baseType,
                                               uint64_t index) {
  llvm::LLVMContext &ctx = baseAddress->getContext();
  llvm::Constant *zero = llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), 0);
  llvm::Constant *idx =
      llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), index);
  llvm::Constant *indices[] = {zero, idx};
  return llvm::ConstantExpr::getInBoundsGetElementPtr(baseType, baseAddress,
                                                      indices);
}

static llvm::Constant *applyGlobalConstantPtrAuthFixup(
    llvm::Constant *constant, llvm::Constant *storageAddress,
    const llvm::DataLayout &dataLayout, const GlobalConstantPtrAuthFixup &fixup,
    uint64_t byteOffset = 0) {
  if (byteOffset == fixup.ByteOffset && constant->getType()->isPointerTy()) {
    llvm::LLVMContext &ctx = constant->getContext();
    llvm::Constant *addressDiscriminator =
        fixup.AddressDiscriminated
            ? storageAddress
            : llvm::Constant::getNullValue(storageAddress->getType());
    return llvm::ConstantPtrAuth::get(
        constant,
        llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), fixup.Key),
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx),
                               fixup.Discriminator),
        addressDiscriminator,
        llvm::Constant::getNullValue(storageAddress->getType()));
  }

  if (byteOffset == fixup.ByteOffset) {
    auto *ptrToInt = llvm::dyn_cast<llvm::ConstantExpr>(constant);
    if (ptrToInt && ptrToInt->getOpcode() == llvm::Instruction::PtrToInt &&
        ptrToInt->getOperand(0)->getType()->isPointerTy()) {
      llvm::LLVMContext &ctx = constant->getContext();
      llvm::Constant *ptrValue =
          llvm::cast<llvm::Constant>(ptrToInt->getOperand(0));
      llvm::Constant *addressDiscriminator =
          fixup.AddressDiscriminated
              ? storageAddress
              : llvm::Constant::getNullValue(storageAddress->getType());
      llvm::Constant *signedPtr = llvm::ConstantPtrAuth::get(
          ptrValue,
          llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), fixup.Key),
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx),
                                 fixup.Discriminator),
          addressDiscriminator,
          llvm::Constant::getNullValue(storageAddress->getType()));
      return llvm::ConstantExpr::getPtrToInt(signedPtr, constant->getType());
    }
  }

  if (auto *structTy = llvm::dyn_cast<llvm::StructType>(constant->getType())) {
    auto *layout = dataLayout.getStructLayout(structTy);
    SmallVector<llvm::Constant *, 8> fields;
    bool changed = false;
    fields.reserve(constant->getNumOperands());
    for (auto [index, operand] : llvm::enumerate(constant->operands())) {
      llvm::Constant *field = llvm::cast<llvm::Constant>(operand);
      uint64_t fieldOffset = byteOffset + layout->getElementOffset(index);
      uint64_t fieldSize = dataLayout.getTypeAllocSize(field->getType());
      if (fixup.ByteOffset >= fieldOffset &&
          fixup.ByteOffset < fieldOffset + fieldSize) {
        llvm::Constant *fieldAddr =
            getNestedStorageAddress(storageAddress, structTy, index);
        field = applyGlobalConstantPtrAuthFixup(field, fieldAddr, dataLayout,
                                                fixup, fieldOffset);
        changed = true;
      }
      fields.push_back(field);
    }
    return changed ? llvm::ConstantStruct::get(structTy, fields) : constant;
  }

  if (auto *arrayTy = llvm::dyn_cast<llvm::ArrayType>(constant->getType())) {
    uint64_t elementSize =
        dataLayout.getTypeAllocSize(arrayTy->getElementType());
    if (elementSize == 0 || fixup.ByteOffset < byteOffset)
      return constant;
    uint64_t elementIndex = (fixup.ByteOffset - byteOffset) / elementSize;
    if (elementIndex >= constant->getNumOperands())
      return constant;

    SmallVector<llvm::Constant *, 8> elements;
    elements.reserve(constant->getNumOperands());
    for (auto [index, operand] : llvm::enumerate(constant->operands())) {
      llvm::Constant *elt = llvm::cast<llvm::Constant>(operand);
      if (index == elementIndex) {
        llvm::Constant *eltAddr =
            getNestedStorageAddress(storageAddress, arrayTy, index);
        elt = applyGlobalConstantPtrAuthFixup(elt, eltAddr, dataLayout, fixup,
                                              byteOffset + index * elementSize);
      }
      elements.push_back(elt);
    }
    return llvm::ConstantArray::get(arrayTy, elements);
  }

  return constant;
}
} // namespace

static llvm::Constant *applyMemberFunctionPtrPtrauthAtPath(
    llvm::Constant *constant, llvm::ArrayRef<unsigned> path, uint64_t disc) {
  if (!constant)
    return nullptr;
  if (path.empty()) {
    if (auto *structC = llvm::dyn_cast<llvm::ConstantStruct>(constant)) {
      if (structC->getNumOperands() >= 1) {
        llvm::SmallVector<llvm::Constant *, 8> fields;
        fields.reserve(structC->getNumOperands());
        for (llvm::Value *operand : structC->operands())
          fields.push_back(llvm::cast<llvm::Constant>(operand));
        llvm::Constant *rewrittenPtr =
            applyMemberFunctionPtrPtrauthAtPath(fields[0], {}, disc);
        if (!rewrittenPtr)
          return nullptr;
        fields[0] = rewrittenPtr;
        return llvm::ConstantStruct::get(structC->getType(), fields);
      }
      return nullptr;
    }
    if (auto *arrayC = llvm::dyn_cast<llvm::ConstantArray>(constant)) {
      if (arrayC->getNumOperands() != 1)
        return nullptr;
      llvm::SmallVector<llvm::Constant *, 1> elts;
      elts.push_back(llvm::cast<llvm::Constant>(arrayC->getOperand(0)));
      llvm::Constant *rewrittenElt =
          applyMemberFunctionPtrPtrauthAtPath(elts[0], {}, disc);
      if (!rewrittenElt)
        return nullptr;
      elts[0] = rewrittenElt;
      return llvm::ConstantArray::get(arrayC->getType(), elts);
    }
  }
  if (path.empty()) {
    auto *ptrToInt = llvm::dyn_cast<llvm::ConstantExpr>(constant);
    if (!ptrToInt || ptrToInt->getOpcode() != llvm::Instruction::PtrToInt)
      return nullptr;

    llvm::Constant *ptrValue = ptrToInt->getOperand(0);
    auto *intToPtr = llvm::dyn_cast<llvm::ConstantExpr>(ptrValue);
    if (intToPtr && intToPtr->getOpcode() == llvm::Instruction::IntToPtr) {
      auto *addExpr =
          llvm::dyn_cast<llvm::ConstantExpr>(intToPtr->getOperand(0));
      if (!addExpr || addExpr->getOpcode() != llvm::Instruction::Add)
        return nullptr;
      auto *rhsDisc = llvm::dyn_cast<llvm::ConstantInt>(addExpr->getOperand(1));
      auto *nestedPtrToInt =
          llvm::dyn_cast<llvm::ConstantExpr>(addExpr->getOperand(0));
      if (!rhsDisc || !nestedPtrToInt ||
          nestedPtrToInt->getOpcode() != llvm::Instruction::PtrToInt)
        return nullptr;
      if (rhsDisc->getZExtValue() != disc)
        return nullptr;
      ptrValue = nestedPtrToInt->getOperand(0);
    }

    llvm::Type *ptrTy = ptrValue->getType();
    llvm::LLVMContext &ctx = constant->getContext();
    llvm::Constant *signedPtr = llvm::ConstantPtrAuth::get(
        ptrValue, llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), 0),
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx), disc),
        llvm::Constant::getNullValue(ptrTy),
        llvm::Constant::getNullValue(ptrTy));
    return llvm::ConstantExpr::getPtrToInt(signedPtr, constant->getType());
  }

  unsigned index = path.front();
  auto *agg = llvm::dyn_cast<llvm::ConstantAggregate>(constant);
  if (!agg || index >= agg->getNumOperands())
    return nullptr;

  llvm::SmallVector<llvm::Constant *, 8> fields;
  fields.reserve(agg->getNumOperands());
  for (llvm::Value *operand : agg->operands())
    fields.push_back(llvm::cast<llvm::Constant>(operand));

  llvm::Constant *rewritten = applyMemberFunctionPtrPtrauthAtPath(
      fields[index], path.drop_front(), disc);
  if (!rewritten)
    return nullptr;
  fields[index] = rewritten;

  if (auto *structTy = llvm::dyn_cast<llvm::StructType>(constant->getType()))
    return llvm::ConstantStruct::get(structTy, fields);
  if (auto *arrayTy = llvm::dyn_cast<llvm::ArrayType>(constant->getType()))
    return llvm::ConstantArray::get(arrayTy, fields);
  return nullptr;
}

static llvm::Constant *applyNoCFIAtPath(llvm::Constant *constant,
                                        llvm::ArrayRef<unsigned> path) {
  if (!constant)
    return nullptr;

  if (path.empty()) {
    if (auto *gv = llvm::dyn_cast<llvm::GlobalValue>(constant))
      return llvm::NoCFIValue::get(gv);

    if (auto *ce = llvm::dyn_cast<llvm::ConstantExpr>(constant)) {
      llvm::Constant *operand =
          llvm::dyn_cast<llvm::Constant>(ce->getOperand(0));
      if (!operand)
        return nullptr;
      llvm::Constant *rewritten = applyNoCFIAtPath(operand, {});
      if (!rewritten)
        return nullptr;

      switch (ce->getOpcode()) {
      case llvm::Instruction::BitCast:
        return llvm::ConstantExpr::getBitCast(rewritten, ce->getType());
      case llvm::Instruction::AddrSpaceCast:
        return llvm::ConstantExpr::getAddrSpaceCast(rewritten, ce->getType());
      case llvm::Instruction::PtrToInt:
        return llvm::ConstantExpr::getPtrToInt(rewritten, ce->getType());
      default:
        return nullptr;
      }
    }
    return nullptr;
  }

  unsigned index = path.front();
  auto *agg = llvm::dyn_cast<llvm::ConstantAggregate>(constant);
  if (!agg || index >= agg->getNumOperands())
    return nullptr;

  llvm::SmallVector<llvm::Constant *, 8> fields;
  fields.reserve(agg->getNumOperands());
  for (llvm::Value *operand : agg->operands())
    fields.push_back(llvm::cast<llvm::Constant>(operand));

  llvm::Constant *rewritten =
      applyNoCFIAtPath(fields[index], path.drop_front());
  if (!rewritten)
    return nullptr;
  fields[index] = rewritten;

  if (auto *structTy = llvm::dyn_cast<llvm::StructType>(constant->getType()))
    return llvm::ConstantStruct::get(structTy, fields);
  if (auto *arrayTy = llvm::dyn_cast<llvm::ArrayType>(constant->getType()))
    return llvm::ConstantArray::get(arrayTy, fields);
  return nullptr;
}

namespace {
/// What the translation interface below remembers while it translates one
/// module. The values are LLVM metadata and globals of that module, so they
/// must not outlive its translation, and the interface is one object per
/// MLIRContext, shared by every module translated in it -- the pieces of a
/// partitioned lowering are translated at the same time, each on one thread
/// with its own LLVMContext. So the caches are per thread, and cleared before
/// each module (resetTranslationCaches).
struct TranslationCaches {
  llvm::DenseMap<mlir::LLVM::TBAATagAttr, llvm::MDNode *> tbaaTagCache;
  llvm::DenseMap<mlir::LLVM::TBAATypeDescriptorAttr, llvm::MDNode *>
      tbaaTypeCache;
  llvm::DenseMap<mlir::LLVM::TBAARootAttr, llvm::MDNode *> tbaaRootCache;
  llvm::StringMap<llvm::MDNode *> hiddenTypeIdCache;
  /// `cir.llvm_order` of the instructions of ops that carry it.
  llvm::DenseMap<llvm::Instruction *, int64_t> llvmOrder;
  /// When a rewrite LLVM IR did after the module's translation made each
  /// instruction, global and declaration of the module (`cir.llvm_late*`).
  llvm::DenseMap<llvm::Instruction *, int64_t> lateInsts;
  llvm::SmallVector<std::tuple<int64_t, llvm::GlobalVariable *, std::string>>
      lateGlobals;
  llvm::SmallVector<std::pair<int64_t, llvm::Function *>> lateFunctions;
  /// The intrinsics a late rewrite's call declared, and, for each, the last
  /// function of the module when the translation first reached another call
  /// of it (`cir.llvm_late_probe`), where LLVM IR declared it.
  llvm::SetVector<llvm::Function *> lateDeclared;
  llvm::DenseMap<llvm::Function *, std::pair<int64_t, llvm::Function *>>
      lateDeclaredAfter;
  /// The declarations rewrites made that LLVM IR did not have yet when the
  /// translation reaches a probe: the late rewrites' ones, and those a
  /// rewrite's call made (`cir.llvm_made_functions`) until the translation
  /// reaches that call (madeFunctionsMoved).
  std::optional<llvm::StringSet<>> lateFunctionNames;
  /// For a terminator a merge moved to another block, the successors moved,
  /// with the order of the merge (`cir.llvm_redirected`).
  llvm::DenseMap<llvm::Instruction *,
                 llvm::SmallVector<std::pair<unsigned, int64_t>>>
      redirected;
  /// The calls of named register ops a late rewrite made, and the late
  /// values that replaced another (`cir.llvm_late_rauw`).
  llvm::SmallVector<llvm::CallInst *> namedRegisterCalls;
  llvm::SmallVector<llvm::Value *> lateReplacements;
  /// The locations of the CFI traps merged into each trap.
  llvm::SmallVector<
      std::pair<llvm::CallInst *, llvm::SmallVector<llvm::DILocation *, 2>>>
      mergedTrapLocs;
  llvm::StringSet<> madeFunctionsMoved;
  /// Intrinsics a call a rewrite made declared, in the function being
  /// translated, and for each, the function last in the module when the
  /// translation first reached one of its other calls (null when that was the
  /// intrinsic itself).
  llvm::SetVector<llvm::Function *> rewriteDeclared;
  llvm::DenseMap<llvm::Function *, llvm::Function *> declaredAfter;
  /// `cir.llvm_after` of the instructions of ops that carry it: the anchor's
  /// id and the order within its rewrite.
  llvm::DenseMap<llvm::Instruction *, std::pair<int64_t, int64_t>> madeAfter;
  /// The instruction of each anchor op, by id.
  llvm::DenseMap<int64_t, llvm::Instruction *> anchors;
  /// Intrinsics the calls a rewrite made at an anchor declared, by its id.
  llvm::DenseMap<int64_t, llvm::SmallVector<llvm::Function *, 2>>
      anchorDeclared;
};

TranslationCaches &translationCaches() {
  static thread_local TranslationCaches caches;
  return caches;
}
} // namespace

void resetTranslationCaches() { translationCaches() = TranslationCaches(); }

llvm::SmallVector<llvm::CallInst *> takeNamedRegisterCalls() {
  return std::move(translationCaches().namedRegisterCalls);
}

llvm::SmallVector<
    std::pair<llvm::CallInst *, llvm::SmallVector<llvm::DILocation *, 2>>>
takeMergedTrapLocations() {
  return std::move(translationCaches().mergedTrapLocs);
}

void finishLateRewrites(llvm::Module &module) {
  auto &caches = translationCaches();
  // The globals, made at the end of the list and named then.
  llvm::stable_sort(caches.lateGlobals, [](const auto &a, const auto &b) {
    return std::get<0>(a) < std::get<0>(b);
  });
  for (auto &[when, gv, name] : caches.lateGlobals) {
    gv->removeFromParent();
    module.insertGlobalVariable(gv);
    gv->setName(name);
  }
  // The declarations: those the rewrites made, at the end; an intrinsic a
  // rewrite's call declared, where the translation first reached another
  // call of it, or, without one, at the end, at the first of the rewrites'
  // calls.
  llvm::SmallVector<std::pair<int64_t, llvm::Function *>> functions(
      caches.lateFunctions);
  // Those that follow the same function go in the order the translation
  // reached them, so the latest goes in first.
  llvm::SmallVector<std::tuple<int64_t, llvm::Function *, llvm::Function *>>
      probed;
  for (auto &[intrinsic, after] : caches.lateDeclaredAfter)
    probed.emplace_back(after.first, intrinsic, after.second);
  llvm::sort(probed, [](const auto &a, const auto &b) {
    return std::get<0>(a) > std::get<0>(b);
  });
  for (auto &[order, intrinsic, after] : probed) {
    intrinsic->removeFromParent();
    if (after)
      module.getFunctionList().insertAfter(after->getIterator(), intrinsic);
    else
      module.getFunctionList().push_front(intrinsic);
  }
  for (llvm::Function *intrinsic : caches.lateDeclared) {
    if (caches.lateDeclaredAfter.count(intrinsic))
      continue;
    int64_t first = std::numeric_limits<int64_t>::max();
    for (llvm::User *user : intrinsic->users())
      if (auto *inst = llvm::dyn_cast<llvm::Instruction>(user))
        if (auto it = caches.lateInsts.find(inst); it != caches.lateInsts.end())
          first = std::min(first, it->second);
    functions.emplace_back(first, intrinsic);
  }
  llvm::stable_sort(functions, [](const auto &a, const auto &b) {
    return a.first < b.first;
  });
  for (auto &[when, fn] : functions) {
    fn->removeFromParent();
    module.getFunctionList().push_back(fn);
  }
  // The uses: a use joins the front of its value's list when it is made, so
  // the late ones come first, the latest first; the others keep their order.
  llvm::SetVector<llvm::Value *> values;
  for (llvm::Function &fn : module)
    for (llvm::BasicBlock &bb : fn)
      for (llvm::Instruction &inst : bb)
        if (caches.lateInsts.count(&inst))
          for (llvm::Value *operand : inst.operands())
            if (llvm::isa<llvm::Instruction, llvm::Argument, llvm::BasicBlock,
                          llvm::GlobalValue>(operand))
              values.insert(operand);
  for (llvm::Value *value : values) {
    llvm::DenseMap<const llvm::Use *, std::pair<int64_t, size_t>> rank;
    size_t index = 0;
    for (const llvm::Use &use : value->uses()) {
      auto *inst = llvm::dyn_cast<llvm::Instruction>(use.getUser());
      auto it = inst ? caches.lateInsts.find(inst) : caches.lateInsts.end();
      int64_t when = it == caches.lateInsts.end() ? -1 : it->second;
      rank[&use] = {when, index++};
    }
    value->sortUseList([&](const llvm::Use &a, const llvm::Use &b) {
      auto ra = rank.lookup(&a), rb = rank.lookup(&b);
      if (ra.first != rb.first)
        return ra.first > rb.first;
      return ra.second < rb.second;
    });
  }
  // A late value that replaced another took its uses one at a time from the
  // front of the other's list, which reverses them.
  for (llvm::Value *value : caches.lateReplacements) {
    llvm::DenseMap<const llvm::Use *, size_t> position;
    size_t index = 0;
    for (const llvm::Use &use : value->uses())
      position[&use] = index++;
    value->sortUseList([&](const llvm::Use &a, const llvm::Use &b) {
      return position.lookup(&a) > position.lookup(&b);
    });
  }
  // The successors a merge moved to a block: replaceAllUsesWith moved each
  // merged block's uses to the front of the block's list, one merged block
  // after another, so the last merged come first.
  llvm::SetVector<llvm::BasicBlock *> targets;
  llvm::DenseMap<const llvm::Use *, int64_t> mergeOf;
  for (auto &[inst, records] : caches.redirected)
    for (auto [successor, order] : records) {
      unsigned numSuccessors = inst->getNumSuccessors();
      if (successor >= numSuccessors)
        continue;
      llvm::BasicBlock *target = inst->getSuccessor(successor);
      targets.insert(target);
      for (llvm::Use &use : inst->operands())
        if (use.get() == target)
          mergeOf[&use] = order;
    }
  for (llvm::BasicBlock *target : targets) {
    llvm::DenseMap<const llvm::Use *, std::pair<int64_t, size_t>> rank;
    size_t index = 0;
    for (const llvm::Use &use : target->uses()) {
      auto it = mergeOf.find(&use);
      rank[&use] = {it == mergeOf.end() ? -1 : it->second, index++};
    }
    target->sortUseList([&](const llvm::Use &a, const llvm::Use &b) {
      auto ra = rank.lookup(&a), rb = rank.lookup(&b);
      if (ra.first != rb.first)
        return ra.first > rb.first;
      // Uses from one merged block went over from its list's front.
      return ra.first >= 0 ? ra.second > rb.second : ra.second < rb.second;
    });
  }
}

/// Implementation of the dialect interface that converts CIR attributes to LLVM
/// IR metadata.
class CIRDialectLLVMIRTranslationInterface
    : public mlir::LLVMTranslationDialectInterface {
public:
  using LLVMTranslationDialectInterface::LLVMTranslationDialectInterface;

private:
  llvm::MDNode *getOrCreateTBAAMetadataNode(mlir::LLVM::TBAANodeAttr attr,
                                            llvm::LLVMContext &ctx) const {
    if (auto root = mlir::dyn_cast<mlir::LLVM::TBAARootAttr>(attr)) {
      if (auto it = translationCaches().tbaaRootCache.find(root);
          it != translationCaches().tbaaRootCache.end())
        return it->second;
      llvm::MDNode *node = nullptr;
      if (auto id = root.getId()) {
        node = llvm::MDNode::get(ctx, llvm::MDString::get(ctx, id));
      } else {
        auto selfRef = llvm::MDNode::getTemporary(ctx, {});
        node = llvm::MDNode::get(ctx, {selfRef.get()});
        node->replaceOperandWith(0, node);
      }
      translationCaches().tbaaRootCache[root] = node;
      return node;
    }
    if (auto type = mlir::dyn_cast<mlir::LLVM::TBAATypeDescriptorAttr>(attr)) {
      if (auto it = translationCaches().tbaaTypeCache.find(type);
          it != translationCaches().tbaaTypeCache.end())
        return it->second;
      llvm::SmallVector<llvm::Metadata *, 8> ops;
      ops.push_back(llvm::MDString::get(ctx, type.getId()));
      auto *i64Ty = llvm::Type::getInt64Ty(ctx);
      for (auto member : type.getMembers()) {
        if (auto *child =
                getOrCreateTBAAMetadataNode(member.getTypeDesc(), ctx))
          ops.push_back(child);
        else
          return nullptr;
        ops.push_back(llvm::ConstantAsMetadata::get(
            llvm::ConstantInt::get(i64Ty, member.getOffset())));
      }
      auto *node = llvm::MDNode::get(ctx, ops);
      translationCaches().tbaaTypeCache[type] = node;
      return node;
    }
    return nullptr;
  }

  llvm::MDNode *getOrCreateTBAATagMetadataNode(mlir::LLVM::TBAATagAttr tag,
                                               llvm::LLVMContext &ctx) const {
    if (auto it = translationCaches().tbaaTagCache.find(tag);
        it != translationCaches().tbaaTagCache.end())
      return it->second;
    llvm::SmallVector<llvm::Metadata *, 4> ops;
    auto *base = getOrCreateTBAAMetadataNode(tag.getBaseType(), ctx);
    auto *access = getOrCreateTBAAMetadataNode(tag.getAccessType(), ctx);
    if (!base || !access)
      return nullptr;
    ops.push_back(base);
    ops.push_back(access);
    auto *i64Ty = llvm::Type::getInt64Ty(ctx);
    ops.push_back(llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(i64Ty, tag.getOffset())));
    if (tag.getConstant())
      ops.push_back(
          llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(i64Ty, 1)));
    auto *node = llvm::MDNode::get(ctx, ops);
    translationCaches().tbaaTagCache[tag] = node;
    return node;
  }

  static llvm::MDNode *getAsmSrcLocMD(mlir::ArrayAttr locsAttr,
                                      llvm::LLVMContext &ctx) {
    SmallVector<llvm::Metadata *, 8> locMDs;
    for (mlir::Attribute a : locsAttr) {
      auto intAttr = mlir::dyn_cast<mlir::IntegerAttr>(a);
      if (!intAttr)
        continue;
      auto *loc =
          llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx), intAttr.getInt());
      locMDs.push_back(llvm::ConstantAsMetadata::get(loc));
    }
    if (locMDs.empty())
      return nullptr;
    return llvm::MDNode::get(ctx, locMDs);
  }

  static mlir::LogicalResult
  amendFPConstraintAttrs(mlir::Operation *op,
                         llvm::ArrayRef<llvm::Instruction *> instructions,
                         mlir::LLVM::ModuleTranslation &moduleTranslation) {
    auto fpExceptAttr =
        op->getAttrOfType<cir::FPExceptionBehaviorAttr>("cir.fp_exception");
    if (!fpExceptAttr)
      return mlir::success();

    llvm::fp::ExceptionBehavior eb;
    switch (fpExceptAttr.getValue()) {
    case cir::FPExceptionBehavior::Ignore:
      eb = llvm::fp::ebIgnore;
      break;
    case cir::FPExceptionBehavior::MayTrap:
      eb = llvm::fp::ebMayTrap;
      break;
    case cir::FPExceptionBehavior::Strict:
      eb = llvm::fp::ebStrict;
      break;
    }

    llvm::RoundingMode rm = llvm::RoundingMode::NearestTiesToEven;
    if (auto rmAttr =
            op->getAttrOfType<cir::RoundingModeAttr>("cir.rounding_mode")) {
      switch (rmAttr.getValue()) {
      case cir::RoundingMode::TowardZero:
        rm = llvm::RoundingMode::TowardZero;
        break;
      case cir::RoundingMode::NearestTiesToEven:
        rm = llvm::RoundingMode::NearestTiesToEven;
        break;
      case cir::RoundingMode::TowardPositive:
        rm = llvm::RoundingMode::TowardPositive;
        break;
      case cir::RoundingMode::TowardNegative:
        rm = llvm::RoundingMode::TowardNegative;
        break;
      case cir::RoundingMode::NearestTiesToAway:
        rm = llvm::RoundingMode::NearestTiesToAway;
        break;
      case cir::RoundingMode::Dynamic:
        rm = llvm::RoundingMode::Dynamic;
        break;
      }
    }

    llvm::SmallVector<llvm::Instruction *, 4> toErase;
    llvm::SmallPtrSet<llvm::Function *, 8> maybeDeadDecls;
    auto maybeSetNoSanitize = [&](llvm::Instruction *inst) {
      if (op->hasAttr("cir.nosanitize"))
        inst->setNoSanitizeMetadata();
    };
    for (auto *inst : instructions) {
      if (auto *binOp = llvm::dyn_cast<llvm::BinaryOperator>(inst)) {
        llvm::Intrinsic::ID iid;
        switch (binOp->getOpcode()) {
        case llvm::Instruction::FAdd:
          iid = llvm::Intrinsic::experimental_constrained_fadd;
          break;
        case llvm::Instruction::FSub:
          iid = llvm::Intrinsic::experimental_constrained_fsub;
          break;
        case llvm::Instruction::FMul:
          iid = llvm::Intrinsic::experimental_constrained_fmul;
          break;
        case llvm::Instruction::FDiv:
          iid = llvm::Intrinsic::experimental_constrained_fdiv;
          break;
        case llvm::Instruction::FRem:
          iid = llvm::Intrinsic::experimental_constrained_frem;
          break;
        default:
          continue;
        }

        llvm::IRBuilder<> irb(binOp);
        irb.setDefaultConstrainedExcept(eb);
        irb.setDefaultConstrainedRounding(rm);
        auto *constrained = irb.CreateConstrainedFPBinOp(
            iid, binOp->getOperand(0), binOp->getOperand(1));
        constrained->copyFastMathFlags(binOp);
        maybeSetNoSanitize(constrained);
        binOp->replaceAllUsesWith(constrained);
        if (op->getNumResults() > 0)
          moduleTranslation.remapValue(op->getResult(0), constrained);
        toErase.push_back(binOp);
        continue;
      }

      if (auto *callInst = llvm::dyn_cast<llvm::CallInst>(inst)) {
        auto *calledFn = callInst->getCalledFunction();
        if (calledFn) {
          llvm::Intrinsic::ID constrainedIID = llvm::Intrinsic::not_intrinsic;
          switch (calledFn->getIntrinsicID()) {
          case llvm::Intrinsic::fmuladd:
            constrainedIID = llvm::Intrinsic::experimental_constrained_fmuladd;
            break;
          case llvm::Intrinsic::sqrt:
            constrainedIID = llvm::Intrinsic::experimental_constrained_sqrt;
            break;
          case llvm::Intrinsic::pow:
            constrainedIID = llvm::Intrinsic::experimental_constrained_pow;
            break;
          case llvm::Intrinsic::sin:
            constrainedIID = llvm::Intrinsic::experimental_constrained_sin;
            break;
          case llvm::Intrinsic::cos:
            constrainedIID = llvm::Intrinsic::experimental_constrained_cos;
            break;
          case llvm::Intrinsic::tan:
            constrainedIID = llvm::Intrinsic::experimental_constrained_tan;
            break;
          case llvm::Intrinsic::exp:
            constrainedIID = llvm::Intrinsic::experimental_constrained_exp;
            break;
          case llvm::Intrinsic::exp2:
            constrainedIID = llvm::Intrinsic::experimental_constrained_exp2;
            break;
          case llvm::Intrinsic::log:
            constrainedIID = llvm::Intrinsic::experimental_constrained_log;
            break;
          case llvm::Intrinsic::log2:
            constrainedIID = llvm::Intrinsic::experimental_constrained_log2;
            break;
          case llvm::Intrinsic::log10:
            constrainedIID = llvm::Intrinsic::experimental_constrained_log10;
            break;
          case llvm::Intrinsic::rint:
            constrainedIID = llvm::Intrinsic::experimental_constrained_rint;
            break;
          case llvm::Intrinsic::nearbyint:
            constrainedIID =
                llvm::Intrinsic::experimental_constrained_nearbyint;
            break;
          case llvm::Intrinsic::ceil:
            constrainedIID = llvm::Intrinsic::experimental_constrained_ceil;
            break;
          case llvm::Intrinsic::floor:
            constrainedIID = llvm::Intrinsic::experimental_constrained_floor;
            break;
          case llvm::Intrinsic::round:
            constrainedIID = llvm::Intrinsic::experimental_constrained_round;
            break;
          case llvm::Intrinsic::roundeven:
            constrainedIID =
                llvm::Intrinsic::experimental_constrained_roundeven;
            break;
          case llvm::Intrinsic::trunc:
            constrainedIID = llvm::Intrinsic::experimental_constrained_trunc;
            break;
          case llvm::Intrinsic::fma:
            constrainedIID = llvm::Intrinsic::experimental_constrained_fma;
            break;
          case llvm::Intrinsic::maxnum:
            constrainedIID = llvm::Intrinsic::experimental_constrained_maxnum;
            break;
          case llvm::Intrinsic::minnum:
            constrainedIID = llvm::Intrinsic::experimental_constrained_minnum;
            break;
          case llvm::Intrinsic::acos:
            constrainedIID = llvm::Intrinsic::experimental_constrained_acos;
            break;
          case llvm::Intrinsic::asin:
            constrainedIID = llvm::Intrinsic::experimental_constrained_asin;
            break;
          case llvm::Intrinsic::atan:
            constrainedIID = llvm::Intrinsic::experimental_constrained_atan;
            break;
          case llvm::Intrinsic::atan2:
            constrainedIID = llvm::Intrinsic::experimental_constrained_atan2;
            break;
          case llvm::Intrinsic::cosh:
            constrainedIID = llvm::Intrinsic::experimental_constrained_cosh;
            break;
          case llvm::Intrinsic::sinh:
            constrainedIID = llvm::Intrinsic::experimental_constrained_sinh;
            break;
          case llvm::Intrinsic::tanh:
            constrainedIID = llvm::Intrinsic::experimental_constrained_tanh;
            break;
          case llvm::Intrinsic::lrint:
            constrainedIID = llvm::Intrinsic::experimental_constrained_lrint;
            break;
          case llvm::Intrinsic::llrint:
            constrainedIID = llvm::Intrinsic::experimental_constrained_llrint;
            break;
          case llvm::Intrinsic::lround:
            constrainedIID = llvm::Intrinsic::experimental_constrained_lround;
            break;
          case llvm::Intrinsic::llround:
            constrainedIID = llvm::Intrinsic::experimental_constrained_llround;
            break;
          case llvm::Intrinsic::ldexp:
            constrainedIID = llvm::Intrinsic::experimental_constrained_ldexp;
            break;
          case llvm::Intrinsic::powi:
            constrainedIID = llvm::Intrinsic::experimental_constrained_powi;
            break;
          default:
            break;
          }
          if (constrainedIID != llvm::Intrinsic::not_intrinsic) {
            llvm::IRBuilder<> irb(callInst);
            irb.setDefaultConstrainedExcept(eb);
            irb.setDefaultConstrainedRounding(rm);
            llvm::SmallVector<llvm::Value *, 4> args;
            for (unsigned i = 0; i < callInst->arg_size(); ++i)
              args.push_back(callInst->getArgOperand(i));
            llvm::SmallVector<llvm::Type *, 2> overloadTys;
            switch (constrainedIID) {
            case llvm::Intrinsic::experimental_constrained_lrint:
            case llvm::Intrinsic::experimental_constrained_llrint:
            case llvm::Intrinsic::experimental_constrained_lround:
            case llvm::Intrinsic::experimental_constrained_llround:
              overloadTys = {callInst->getType(),
                             callInst->getArgOperand(0)->getType()};
              break;
            case llvm::Intrinsic::experimental_constrained_ldexp:
              overloadTys = {callInst->getArgOperand(0)->getType(),
                             callInst->getArgOperand(1)->getType()};
              break;
            default:
              overloadTys = {callInst->getArgOperand(0)->getType()};
              break;
            }
            auto *constrainedFn = llvm::Intrinsic::getOrInsertDeclaration(
                calledFn->getParent(), constrainedIID, overloadTys);
            auto *constrained =
                irb.CreateConstrainedFPCall(constrainedFn, args);
            maybeSetNoSanitize(constrained);
            callInst->replaceAllUsesWith(constrained);
            if (op->getNumResults() > 0)
              moduleTranslation.remapValue(op->getResult(0), constrained);
            if (calledFn->isDeclaration() && calledFn->isIntrinsic())
              maybeDeadDecls.insert(calledFn);
            toErase.push_back(callInst);
            continue;
          }
        }
      }

      if (auto *fcmpOp = llvm::dyn_cast<llvm::FCmpInst>(inst)) {
        llvm::IRBuilder<> irb(fcmpOp);
        irb.setDefaultConstrainedExcept(eb);
        irb.setDefaultConstrainedRounding(rm);
        llvm::Intrinsic::ID cmpIID =
            op->hasAttr("cir.fp_signaling_compare")
                ? llvm::Intrinsic::experimental_constrained_fcmps
                : llvm::Intrinsic::experimental_constrained_fcmp;
        auto *constrained = irb.CreateConstrainedFPCmp(
            cmpIID, fcmpOp->getPredicate(), fcmpOp->getOperand(0),
            fcmpOp->getOperand(1));
        maybeSetNoSanitize(constrained);
        fcmpOp->replaceAllUsesWith(constrained);
        if (op->getNumResults() > 0)
          moduleTranslation.remapValue(op->getResult(0), constrained);
        toErase.push_back(fcmpOp);
        continue;
      }

      if (auto *binOp = llvm::dyn_cast<llvm::BinaryOperator>(inst)) {
        llvm::Intrinsic::ID binIID = llvm::Intrinsic::not_intrinsic;
        switch (binOp->getOpcode()) {
        case llvm::Instruction::FRem:
          binIID = llvm::Intrinsic::experimental_constrained_frem;
          break;
        case llvm::Instruction::FMul:
          binIID = llvm::Intrinsic::experimental_constrained_fmul;
          break;
        default:
          break;
        }
        if (binIID != llvm::Intrinsic::not_intrinsic) {
          llvm::IRBuilder<> irb(binOp);
          irb.setDefaultConstrainedExcept(eb);
          irb.setDefaultConstrainedRounding(rm);
          auto *constrainedFn = llvm::Intrinsic::getOrInsertDeclaration(
              binOp->getModule(), binIID, {binOp->getType()});
          auto *constrained = irb.CreateConstrainedFPCall(
              constrainedFn, {binOp->getOperand(0), binOp->getOperand(1)});
          maybeSetNoSanitize(constrained);
          binOp->replaceAllUsesWith(constrained);
          if (op->getNumResults() > 0)
            moduleTranslation.remapValue(op->getResult(0), constrained);
          toErase.push_back(binOp);
          continue;
        }
      }

      auto *castOp = llvm::dyn_cast<llvm::CastInst>(inst);
      if (!castOp)
        continue;

      llvm::Intrinsic::ID iid;
      switch (castOp->getOpcode()) {
      case llvm::Instruction::FPToSI:
        iid = llvm::Intrinsic::experimental_constrained_fptosi;
        break;
      case llvm::Instruction::FPToUI:
        iid = llvm::Intrinsic::experimental_constrained_fptoui;
        break;
      case llvm::Instruction::SIToFP:
        iid = llvm::Intrinsic::experimental_constrained_sitofp;
        break;
      case llvm::Instruction::UIToFP:
        iid = llvm::Intrinsic::experimental_constrained_uitofp;
        break;
      case llvm::Instruction::FPTrunc:
        iid = llvm::Intrinsic::experimental_constrained_fptrunc;
        break;
      case llvm::Instruction::FPExt:
        iid = llvm::Intrinsic::experimental_constrained_fpext;
        break;
      default:
        continue;
      }

      llvm::IRBuilder<> irb(castOp);
      irb.setDefaultConstrainedExcept(eb);
      irb.setDefaultConstrainedRounding(rm);
      auto *constrained = irb.CreateConstrainedFPCast(
          iid, castOp->getOperand(0), castOp->getType());
      if (llvm::isa<llvm::FPMathOperator>(castOp))
        constrained->copyFastMathFlags(castOp);
      maybeSetNoSanitize(constrained);
      castOp->replaceAllUsesWith(constrained);
      if (op->getNumResults() > 0)
        moduleTranslation.remapValue(op->getResult(0), constrained);
      toErase.push_back(castOp);
    }
    for (auto *deadInst : toErase)
      deadInst->eraseFromParent();
    for (llvm::Function *deadDecl : maybeDeadDecls)
      if (deadDecl->isDeclaration() && deadDecl->use_empty())
        deadDecl->eraseFromParent();
    op->removeAttr("cir.fp_signaling_compare");
    op->removeAttr("cir.fp_exception");
    op->removeAttr("cir.rounding_mode");
    return mlir::success();
  }

public:
  /// Translates the given operation to LLVM IR using the provided IR builder
  /// and saving the state in `moduleTranslation`.
  mlir::LogicalResult convertOperation(
      mlir::Operation *op, llvm::IRBuilderBase &builder,
      mlir::LLVM::ModuleTranslation &moduleTranslation) const final {

    if (auto asmGotoOp = dyn_cast<cir::InlineAsmGotoOp>(op))
      return convertInlineAsmGotoOp(asmGotoOp, builder, moduleTranslation);

    // CIR-side translation hook for `cir.omp.scope_reduction`. Calls
    // `OpenMPIRBuilder::createReductions` directly via the duplicated
    // helpers in `CIROpenMPHelpers.{h,cpp}`. This replaces the path
    // through the upstream `omp.scope_reduction` op + its
    // `convertOmpScopeReduction` translator (deleted in stage 2.3).
    if (auto scopeReductionOp = dyn_cast<cir::OmpScopeReductionOp>(op))
      return convertCIROmpScopeReductionOp(scopeReductionOp, builder,
                                           moduleTranslation);

    if (auto cirOp = llvm::dyn_cast<mlir::LLVM::ZeroOp>(op))
      moduleTranslation.mapValue(cirOp.getResult()) =
          llvm::Constant::getNullValue(
              moduleTranslation.convertType(cirOp.getType()));

    return mlir::success();
  }

  /// Translate `cir.omp.scope_reduction` directly to OpenMPIRBuilder
  /// `createReductions`. Mirror of upstream `convertOmpScopeReduction`
  /// (`mlir/lib/Target/LLVMIR/Dialect/OpenMP/OpenMPToLLVMIRTranslation.cpp`)
  /// re-expressed against the CIR-private op, using the helpers in
  /// `CIROpenMPHelpers.{h,cpp}`.
  mlir::LogicalResult convertCIROmpScopeReductionOp(
      cir::OmpScopeReductionOp op, llvm::IRBuilderBase &builder,
      mlir::LLVM::ModuleTranslation &moduleTranslation) const {
    using namespace cir::direct::openmp_helpers;

    if (failed(cirCheckScopeReductionImplementationStatus(*op)))
      return mlir::failure();

    if (op.getNumReductionVars() == 0)
      return mlir::success();

    if (op.getPrivateReductionVars().size() != op.getNumReductionVars())
      return op.emitOpError() << "expected one private reduction variable per "
                                 "reduction variable";

    llvm::ArrayRef<bool> isByRef = cirGetIsByRef(op.getReductionByref());
    assert(isByRef.size() == op.getNumReductionVars());

    llvm::SmallVector<mlir::omp::DeclareReductionOp> reductionDecls;
    cirCollectReductionDecls(op, reductionDecls);

    llvm::SmallVector<llvm::Value *> privateReductionVariables;
    privateReductionVariables.reserve(op.getPrivateReductionVars().size());
    for (mlir::Value privateReductionVar : op.getPrivateReductionVars())
      privateReductionVariables.push_back(
          moduleTranslation.lookupValue(privateReductionVar));

    llvm::SmallVector<OwningReductionGen> owningReductionGens;
    llvm::SmallVector<OwningAtomicReductionGen> owningAtomicReductionGens;
    llvm::SmallVector<OwningDataPtrPtrReductionGen>
        owningReductionGenRefDataPtrGens;
    llvm::SmallVector<llvm::OpenMPIRBuilder::ReductionInfo, 2> reductionInfos;
    cirCollectReductionInfo(op, builder, moduleTranslation, reductionDecls,
                            owningReductionGens, owningAtomicReductionGens,
                            owningReductionGenRefDataPtrGens,
                            privateReductionVariables, reductionInfos, isByRef);

    llvm::OpenMPIRBuilder::InsertPointTy allocaIP =
        cirFindAllocaInsertPoint(builder, moduleTranslation);
    llvm::UnreachableInst *tempTerminator = builder.CreateUnreachable();
    builder.SetInsertPoint(tempTerminator);
    llvm::OpenMPIRBuilder::InsertPointOrErrorTy contInsertPoint =
        moduleTranslation.getOpenMPBuilder()->createReductions(
            builder.saveIP(), allocaIP, reductionInfos, isByRef, op.getNowait(),
            /*isTeamsReduction=*/false);

    mlir::LogicalResult res = cirHandleError(contInsertPoint, *op);
    tempTerminator->eraseFromParent();
    if (failed(res))
      return mlir::failure();

    if (!contInsertPoint->getBlock())
      return op.emitOpError() << "failed to convert reductions";

    builder.restoreIP(*contInsertPoint);
    return mlir::success();
  }

  /// cir-link's name for the translation unit a constructor or a variable
  /// came from, as the !static_init_unit node GlobalOpt compares.
  static llvm::MDNode *getStaticInitUnitNode(mlir::Attribute unit,
                                             llvm::LLVMContext &ctx) {
    auto name = mlir::dyn_cast<mlir::StringAttr>(unit);
    if (!name)
      return nullptr;
    return llvm::MDNode::get(ctx, llvm::MDString::get(ctx, name.getValue()));
  }

  /// When LLVM IR made an instruction, as a key that orders instructions by
  /// time: phase 0 is the translation of the function's blocks, in the order
  /// the translation converts them, and of each block's ops in order, with a
  /// rewrite done at an op's translation (`cir.llvm_after`) right after that
  /// op; phase 1 is the phis' incoming values; phase 2 is a rewrite done after
  /// the function (`cir.llvm_order`); phase 3 is a rewrite done after the
  /// module (`cir.llvm_late`). Instructions of other functions come before all
  /// of these.
  using MadeAt = std::array<int64_t, 4>;

  class FunctionTimes {
  public:
    FunctionTimes(mlir::LLVM::LLVMFuncOp func, llvm::Function &llvmFunc,
                  mlir::LLVM::ModuleTranslation &moduleTranslation)
        : llvmFunc(llvmFunc) {
      for (auto [index, block] :
           llvm::enumerate(mlir::getBlocksSortedByDominance(func.getBody())))
        blockOrder[moduleTranslation.lookupBlock(block)] = index;
    }

    MadeAt position(const llvm::Instruction *inst) {
      const llvm::BasicBlock *block = inst->getParent();
      auto &positions = blockPositions[block];
      if (positions.empty())
        for (auto [index, other] : llvm::enumerate(*block))
          positions[&other] = index;
      return {0, blockOrder.lookup(block), positions.lookup(inst), 0};
    }

    MadeAt madeAt(const llvm::User *user) {
      auto *inst = llvm::dyn_cast<llvm::Instruction>(user);
      if (!inst || inst->getFunction() != &llvmFunc)
        return {-1, 0, 0, 0};
      auto &caches = translationCaches();
      if (auto it = caches.lateInsts.find(inst); it != caches.lateInsts.end())
        return {3, it->second, 0, 0};
      if (auto it = caches.llvmOrder.find(inst); it != caches.llvmOrder.end())
        return {2, it->second, 0, 0};
      if (auto it = caches.madeAfter.find(inst); it != caches.madeAfter.end())
        return anchored(it->second.first, it->second.second);
      if (llvm::isa<llvm::PHINode>(inst))
        return {1, 0, 0, 0};
      return position(inst);
    }

    MadeAt anchored(int64_t anchor, int64_t order) {
      llvm::Instruction *inst = translationCaches().anchors.lookup(anchor);
      if (!inst)
        return {0, 0, 0, 1 + order};
      MadeAt at = position(inst);
      at[3] = 1 + order;
      return at;
    }

    bool isRewritten(const llvm::User *user) {
      auto *inst = llvm::dyn_cast<llvm::Instruction>(user);
      if (!inst || inst->getFunction() != &llvmFunc)
        return false;
      auto &caches = translationCaches();
      return caches.llvmOrder.count(inst) || caches.madeAfter.count(inst) ||
             caches.lateInsts.count(inst);
    }

  private:
    llvm::Function &llvmFunc;
    llvm::DenseMap<const llvm::BasicBlock *, int64_t> blockOrder;
    llvm::DenseMap<const llvm::BasicBlock *,
                   llvm::DenseMap<const llvm::Instruction *, int64_t>>
        blockPositions;
  };

  /// Sets, in the order LLVM IR set them, the names that rewrites on the LLVM
  /// dialect recorded on `func`'s ops as [phase, key, key, name]: LLVM IR
  /// makes each name unique within the function as it is set.
  static void setLocalNames(mlir::LLVM::LLVMFuncOp func,
                            mlir::LLVM::ModuleTranslation &moduleTranslation,
                            FunctionTimes &times) {
    llvm::SmallVector<std::tuple<MadeAt, llvm::Value *, llvm::StringRef>> names;
    auto keyOf = [&](mlir::ArrayAttr record) -> MadeAt {
      int64_t phase = mlir::cast<mlir::IntegerAttr>(record[0]).getInt();
      int64_t key1 = mlir::cast<mlir::IntegerAttr>(record[1]).getInt();
      int64_t key2 = mlir::cast<mlir::IntegerAttr>(record[2]).getInt();
      if (phase == 0)
        return times.anchored(key1, key2);
      return {phase, key1, 0, 0};
    };
    auto nameOf = [](mlir::ArrayAttr record) {
      return mlir::cast<mlir::StringAttr>(record[3]).getValue();
    };
    func.walk([&](mlir::Operation *op) {
      if (auto record =
              op->getAttrOfType<mlir::ArrayAttr>("cir.llvm_block_name"))
        names.emplace_back(keyOf(record),
                           moduleTranslation.lookupBlock(op->getBlock()),
                           nameOf(record));
      if (auto record =
              op->getAttrOfType<mlir::ArrayAttr>("cir.llvm_value_name"))
        names.emplace_back(keyOf(record),
                           moduleTranslation.lookupValue(op->getResult(0)),
                           nameOf(record));
      if (auto record = op->getAttrOfType<mlir::ArrayAttr>("cir.llvm_arg_name"))
        names.emplace_back(
            keyOf(record),
            moduleTranslation.lookupValue(op->getBlock()->getArgument(
                mlir::cast<mlir::IntegerAttr>(record[2]).getInt())),
            nameOf(record));
    });
    // A name a merged-away block had: it still took a number.
    llvm::Function *llvmFunc = moduleTranslation.lookupFunction(func.getName());
    llvm::SmallVector<llvm::BasicBlock *> phantoms;
    if (auto records =
            func->getAttrOfType<mlir::ArrayAttr>("cir.llvm_phantom_names"))
      for (mlir::Attribute record : records) {
        auto *block = llvm::BasicBlock::Create(llvmFunc->getContext());
        phantoms.push_back(block);
        names.emplace_back(keyOf(mlir::cast<mlir::ArrayAttr>(record)), block,
                           nameOf(mlir::cast<mlir::ArrayAttr>(record)));
      }
    llvm::stable_sort(names, [](const auto &a, const auto &b) {
      return std::get<0>(a) < std::get<0>(b);
    });
    for (llvm::BasicBlock *phantom : phantoms)
      phantom->insertInto(llvmFunc);
    for (auto &[at, value, name] : names)
      if (value)
        value->setName(name);
    // LLVM IR erased the merged blocks after it had named every block.
    for (llvm::BasicBlock *phantom : phantoms)
      phantom->eraseFromParent();
    // A phi of a block a rewrite added was created with the block's other
    // instructions, before its incoming values.
    func.walk([&](mlir::Operation *op) {
      if (auto record = op->getAttrOfType<mlir::ArrayAttr>("cir.llvm_arg_name"))
        if (auto *phi = llvm::dyn_cast_or_null<llvm::Instruction>(
                moduleTranslation.lookupValue(op->getBlock()->getArgument(
                    mlir::cast<mlir::IntegerAttr>(record[2]).getInt()))))
          translationCaches().llvmOrder[phi] =
              mlir::cast<mlir::IntegerAttr>(record[1]).getInt();
    });
  }

  /// Moves each intrinsic a rewrite's call declared to where LLVM IR declared
  /// it: where the translation first reached another call of it, or, without
  /// one, after the function's translation, where the rewrite ran.
  static void orderRewriteDeclarations(llvm::Module &module) {
    auto &caches = translationCaches();
    for (llvm::Function *intrinsic : caches.rewriteDeclared) {
      auto it = caches.declaredAfter.find(intrinsic);
      if (it != caches.declaredAfter.end() && !it->second)
        continue;
      intrinsic->removeFromParent();
      if (it == caches.declaredAfter.end())
        module.getFunctionList().push_back(intrinsic);
      else
        module.getFunctionList().insertAfter(it->second->getIterator(),
                                             intrinsic);
    }
    caches.rewriteDeclared.clear();
    caches.declaredAfter.clear();
  }

  /// Puts, in the use list of every value the instructions of rewritten ops
  /// use, those instructions' uses where LLVM IR's rewrites put them: a use
  /// joins the front of its value's list when it is made, so the list runs
  /// from the latest use made to the first. The other uses keep their order.
  static void orderUseLists(llvm::Function &llvmFunc, FunctionTimes &times) {
    llvm::SetVector<llvm::Value *> values;
    for (llvm::BasicBlock &bb : llvmFunc)
      for (llvm::Instruction &inst : bb)
        if (times.isRewritten(&inst))
          for (llvm::Value *operand : inst.operands())
            if (llvm::isa<llvm::Instruction, llvm::Argument, llvm::BasicBlock,
                          llvm::GlobalValue>(operand))
              values.insert(operand);
    for (llvm::Value *value : values) {
      llvm::SmallVector<llvm::Use *> kept, moved;
      for (llvm::Use &use : value->uses())
        (times.isRewritten(use.getUser()) ? moved : kept).push_back(&use);
      if (moved.empty())
        continue;
      llvm::stable_sort(moved, [&](llvm::Use *a, llvm::Use *b) {
        return times.madeAt(a->getUser()) > times.madeAt(b->getUser());
      });
      llvm::SmallVector<llvm::Use *> order(kept);
      for (llvm::Use *use : moved) {
        MadeAt at = times.madeAt(use->getUser());
        size_t index = 0;
        while (index < order.size() &&
               times.madeAt(order[index]->getUser()) > at)
          ++index;
        order.insert(order.begin() + index, use);
      }
      llvm::DenseMap<const llvm::Use *, size_t> rank;
      for (auto [index, use] : llvm::enumerate(order))
        rank[use] = index;
      value->sortUseList([&](const llvm::Use &a, const llvm::Use &b) {
        return rank.lookup(&a) < rank.lookup(&b);
      });
    }
  }

  /// Amend LLVM IR operations with CIR dialect attributes.
  mlir::LogicalResult
  amendOperation(mlir::Operation *op,
                 llvm::ArrayRef<llvm::Instruction *> instructions,
                 mlir::NamedAttribute attribute,
                 mlir::LLVM::ModuleTranslation &moduleTranslation) const final {
    // Names rewrites on the LLVM dialect gave blocks and values
    // (cir::direct::rewriteEndCatchCleanups); the function sets them.
    if (attribute.getName() == "cir.llvm_block_name" ||
        attribute.getName() == "cir.llvm_value_name" ||
        attribute.getName() == "cir.llvm_arg_name")
      return mlir::success();
    // The op a rewrite on the LLVM dialect ran at, as LLVM IR's rewrite ran at
    // this attribute's namesake (cir::direct::rewriteVirtualCalls).
    if (attribute.getName() == "cir.virtual.typeid_anchor") {
      auto &caches = translationCaches();
      int64_t id = mlir::cast<mlir::IntegerAttr>(attribute.getValue()).getInt();
      for (llvm::Instruction *inst : instructions)
        if (llvm::isa<llvm::CallBase>(inst)) {
          caches.anchors[id] = inst;
          break;
        }
      // LLVM IR declared, here, the intrinsics its rewrite was the first to
      // call; the rewrite's calls stand earlier, so they declared them first.
      for (llvm::Function *intrinsic : caches.anchorDeclared[id]) {
        bool onlyRewrite = llvm::all_of(intrinsic->users(), [&](auto *user) {
          auto *inst = llvm::dyn_cast<llvm::Instruction>(user);
          auto it = inst ? caches.madeAfter.find(inst) : caches.madeAfter.end();
          return it != caches.madeAfter.end() && it->second.first == id;
        });
        if (!onlyRewrite)
          continue;
        llvm::Module *module = intrinsic->getParent();
        intrinsic->removeFromParent();
        module->getFunctionList().push_back(intrinsic);
      }
      caches.anchorDeclared.erase(id);
      return mlir::success();
    }
    // What a rewrite LLVM IR did after the module's translation made, and
    // when (cir::direct::rewriteCFIAndVptrChecks); finishLateRewrites puts it
    // where LLVM IR did.
    if (attribute.getName() == "cir.llvm_late") {
      int64_t when =
          mlir::cast<mlir::IntegerAttr>(attribute.getValue()).getInt();
      auto &caches = translationCaches();
      for (llvm::Instruction *inst : instructions) {
        caches.lateInsts[inst] = when;
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(inst))
          if (llvm::Function *callee = call->getCalledFunction();
              callee && callee->isIntrinsic() && callee->hasOneUse())
            caches.lateDeclared.insert(callee);
      }
      return mlir::success();
    }
    // A metadata kind LLVM IR named when it translated this op, in a rewrite
    // now done on the LLVM dialect (cir::direct::rewriteCFIAndVptrChecks).
    if (attribute.getName() == "cir.llvm_md_kind") {
      moduleTranslation.getLLVMContext().getMDKindID(
          mlir::cast<mlir::StringAttr>(attribute.getValue()).getValue());
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_named_register") {
      for (llvm::Instruction *inst : instructions)
        if (auto *call = llvm::dyn_cast<llvm::CallInst>(inst)) {
          translationCaches().namedRegisterCalls.push_back(call);
          break;
        }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_late_rauw") {
      if (op->getNumResults() == 1)
        if (llvm::Value *value =
                moduleTranslation.lookupValue(op->getResult(0)))
          translationCaches().lateReplacements.push_back(value);
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_redirected") {
      for (llvm::Instruction *inst : instructions) {
        if (!inst->isTerminator())
          continue;
        auto &records = translationCaches().redirected[inst];
        for (mlir::Attribute record :
             mlir::cast<mlir::ArrayAttr>(attribute.getValue())) {
          auto pair = mlir::cast<mlir::DenseI64ArrayAttr>(record).asArrayRef();
          records.emplace_back(static_cast<unsigned>(pair[0]), pair[1]);
        }
        break;
      }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_merged_trap_locs") {
      for (llvm::Instruction *inst : instructions) {
        auto *call = llvm::dyn_cast<llvm::CallInst>(inst);
        if (!call)
          continue;
        llvm::DISubprogram *scope = call->getFunction()->getSubprogram();
        llvm::SmallVector<llvm::DILocation *, 2> locs;
        for (mlir::Attribute loc :
             mlir::cast<mlir::ArrayAttr>(attribute.getValue()))
          locs.push_back(scope ? moduleTranslation.translateLoc(
                                     mlir::cast<mlir::LocationAttr>(loc), scope)
                               : nullptr);
        translationCaches().mergedTrapLocs.emplace_back(call, std::move(locs));
        break;
      }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_late_probe") {
      auto &caches = translationCaches();
      if (!caches.lateFunctionNames) {
        caches.lateFunctionNames.emplace();
        if (auto module = op->getParentOfType<mlir::ModuleOp>())
          module.walk([&](mlir::Operation *nested) {
            if (auto func = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(nested);
                func && func->hasAttr("cir.llvm_late_function"))
              caches.lateFunctionNames->insert(func.getName());
            if (auto made = nested->getAttrOfType<mlir::ArrayAttr>(
                    "cir.llvm_made_functions"))
              for (mlir::Attribute entry : made) {
                llvm::StringRef name =
                    mlir::cast<mlir::FlatSymbolRefAttr>(entry).getValue();
                if (!caches.madeFunctionsMoved.contains(name))
                  caches.lateFunctionNames->insert(name);
              }
          });
      }
      for (llvm::Instruction *inst : instructions)
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(inst))
          if (llvm::Function *callee = call->getCalledFunction();
              callee && caches.lateDeclared.contains(callee) &&
              !caches.lateDeclaredAfter.count(callee)) {
            // The last function LLVM IR had then: not one a late rewrite
            // made.
            llvm::Function *last = nullptr;
            for (llvm::Function &fn :
                 llvm::reverse(callee->getParent()->getFunctionList()))
              if (!caches.lateDeclared.contains(&fn) &&
                  !caches.lateFunctionNames->contains(fn.getName())) {
                last = &fn;
                break;
              }
            caches.lateDeclaredAfter[callee] = {
                static_cast<int64_t>(caches.lateDeclaredAfter.size()), last};
          }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_late_global") {
      auto record = mlir::cast<mlir::ArrayAttr>(attribute.getValue());
      if (auto global = llvm::dyn_cast<mlir::LLVM::GlobalOp>(op))
        if (auto *gv = llvm::dyn_cast_or_null<llvm::GlobalVariable>(
                moduleTranslation.lookupGlobal(global)))
          translationCaches().lateGlobals.emplace_back(
              mlir::cast<mlir::IntegerAttr>(record[0]).getInt(), gv,
              mlir::cast<mlir::StringAttr>(record[1]).getValue().str());
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_late_function") {
      if (auto func = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(op))
        if (llvm::Function *fn =
                moduleTranslation.lookupFunction(func.getName()))
          translationCaches().lateFunctions.emplace_back(
              mlir::cast<mlir::IntegerAttr>(attribute.getValue()).getInt(), fn);
      return mlir::success();
    }
    // Globals and declarations a rewrite on the LLVM dialect made for this op
    // (cir::direct::rewriteUBSanHandlers): LLVM IR made them here, at the end
    // of the module's lists, and named them then.
    if (attribute.getName() == "cir.llvm_made_globals") {
      llvm::Module *module = moduleTranslation.getLLVMModule();
      for (mlir::Attribute entry :
           mlir::cast<mlir::ArrayAttr>(attribute.getValue())) {
        auto record = mlir::cast<mlir::ArrayAttr>(entry);
        auto global =
            mlir::SymbolTable::lookupNearestSymbolFrom<mlir::LLVM::GlobalOp>(
                op, mlir::cast<mlir::FlatSymbolRefAttr>(record[0]));
        auto *gv = global ? llvm::dyn_cast_or_null<llvm::GlobalVariable>(
                                moduleTranslation.lookupGlobal(global))
                          : nullptr;
        if (!gv)
          continue;
        gv->removeFromParent();
        module->insertGlobalVariable(gv);
        gv->setName(mlir::cast<mlir::StringAttr>(record[1]).getValue());
      }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_made_functions") {
      llvm::Module *module = moduleTranslation.getLLVMModule();
      for (mlir::Attribute entry :
           mlir::cast<mlir::ArrayAttr>(attribute.getValue())) {
        llvm::Function *fn = module->getFunction(
            mlir::cast<mlir::FlatSymbolRefAttr>(entry).getValue());
        if (!fn)
          continue;
        fn->removeFromParent();
        module->getFunctionList().push_back(fn);
        auto &caches = translationCaches();
        caches.madeFunctionsMoved.insert(fn->getName());
        if (caches.lateFunctionNames)
          caches.lateFunctionNames->erase(fn->getName());
      }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_after") {
      auto &caches = translationCaches();
      auto record = mlir::cast<mlir::ArrayAttr>(attribute.getValue());
      std::pair<int64_t, int64_t> after = {
          mlir::cast<mlir::IntegerAttr>(record[0]).getInt(),
          mlir::cast<mlir::IntegerAttr>(record[1]).getInt()};
      for (llvm::Instruction *inst : instructions) {
        caches.madeAfter[inst] = after;
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(inst))
          if (llvm::Function *callee = call->getCalledFunction();
              callee && callee->isIntrinsic() && callee->hasOneUse())
            caches.anchorDeclared[after.first].push_back(callee);
      }
      return mlir::success();
    }
    // A type test of an internal type, made on the LLVM dialect: it tests the
    // distinct node the type's vtables carry, which this translation keeps by
    // the type's name.
    if (attribute.getName() == "cir.type_id_hidden") {
      for (llvm::Instruction *inst : instructions) {
        auto *call = llvm::dyn_cast<llvm::CallBase>(inst);
        if (!call || call->arg_size() == 0)
          continue;
        unsigned last = call->arg_size() - 1;
        auto *wrapper =
            llvm::dyn_cast<llvm::MetadataAsValue>(call->getArgOperand(last));
        auto *name =
            wrapper ? llvm::dyn_cast<llvm::MDString>(wrapper->getMetadata())
                    : nullptr;
        if (!name)
          continue;
        auto &cached =
            translationCaches().hiddenTypeIdCache[name->getString().str()];
        if (!cached)
          cached = llvm::MDNode::getDistinct(call->getContext(), {});
        call->setArgOperand(
            last, llvm::MetadataAsValue::get(call->getContext(), cached));
      }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_order") {
      int64_t order =
          mlir::cast<mlir::IntegerAttr>(attribute.getValue()).getInt();
      for (llvm::Instruction *inst : instructions) {
        translationCaches().llvmOrder[inst] = order;
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(inst))
          if (llvm::Function *callee = call->getCalledFunction();
              callee && callee->isIntrinsic() && callee->hasOneUse())
            translationCaches().rewriteDeclared.insert(callee);
      }
      return mlir::success();
    }
    if (attribute.getName() == "cir.llvm_decl_probe") {
      auto &caches = translationCaches();
      for (llvm::Instruction *inst : instructions)
        if (auto *call = llvm::dyn_cast<llvm::CallBase>(inst))
          if (llvm::Function *callee = call->getCalledFunction();
              callee && caches.rewriteDeclared.contains(callee) &&
              !caches.declaredAfter.count(callee)) {
            llvm::Function *last =
                &callee->getParent()->getFunctionList().back();
            caches.declaredAfter[callee] = last == callee ? nullptr : last;
          }
      return mlir::success();
    }
    // Handle function-level attributes that need LLVM IR metadata.
    if (auto func = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(op)) {
      llvm::Function *llvmFunc =
          moduleTranslation.lookupFunction(func.getName());
      if (attribute.getName() == "cir.func_llvm_rewrites") {
        FunctionTimes times(func, *llvmFunc, moduleTranslation);
        setLocalNames(func, moduleTranslation, times);
        orderUseLists(*llvmFunc, times);
        orderRewriteDeclarations(*llvmFunc->getParent());
        translationCaches().llvmOrder.clear();
        translationCaches().madeAfter.clear();
        translationCaches().anchors.clear();
        translationCaches().anchorDeclared.clear();
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.omp.declare_target_indirect") {
        emitOpenMPDeclareTargetIndirectFunction(func, llvmFunc,
                                                moduleTranslation);
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.dll_storage_class") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          if (strAttr.getValue() == "dllexport")
            llvmFunc->setDLLStorageClass(
                llvm::GlobalValue::DLLExportStorageClass);
          else if (strAttr.getValue() == "dllimport")
            llvmFunc->setDLLStorageClass(
                llvm::GlobalValue::DLLImportStorageClass);
        }
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.static_init_unit") {
        if (!func.isExternal())
          if (llvm::MDNode *unit = getStaticInitUnitNode(
                  attribute.getValue(), llvmFunc->getContext()))
            llvmFunc->setMetadata("static_init_unit", unit);
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      // Attach !type metadata entries to functions.
      if (attribute.getName() == "cir.func.type_metadata") {
        if (auto arrAttr =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          auto *i64Ty = llvm::Type::getInt64Ty(llvmFunc->getContext());
          for (mlir::Attribute item : arrAttr) {
            auto pair = mlir::dyn_cast<mlir::ArrayAttr>(item);
            if (!pair || pair.size() < 2)
              continue;
            auto offAttr = mlir::dyn_cast<mlir::IntegerAttr>(pair[0]);
            if (!offAttr)
              continue;

            llvm::Metadata *md = nullptr;
            if (auto typeIdStr = mlir::dyn_cast<mlir::StringAttr>(pair[1])) {
              bool hiddenTypeId = false;
              if (pair.size() >= 3)
                if (auto kindAttr = mlir::dyn_cast<mlir::StringAttr>(pair[2]))
                  hiddenTypeId = kindAttr.getValue() == "hidden";
              if (hiddenTypeId) {
                auto &cached =
                    translationCaches()
                        .hiddenTypeIdCache[typeIdStr.getValue().str()];
                if (!cached)
                  cached =
                      llvm::MDNode::getDistinct(llvmFunc->getContext(), {});
                md = cached;
              } else {
                md = llvm::MDString::get(llvmFunc->getContext(),
                                         typeIdStr.getValue());
              }
            } else if (auto typeIdInt =
                           mlir::dyn_cast<mlir::IntegerAttr>(pair[1])) {
              md = llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                  i64Ty, static_cast<uint64_t>(typeIdInt.getInt())));
            }

            if (md)
              llvmFunc->addTypeMetadata(offAttr.getInt(), md);
          }
        }
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      // Attach call-graph-section !type metadata candidates, then let the
      // module finalization step drop non-viable local indirect targets once
      // full use information is available.
      if (attribute.getName() == "cir.func.call_graph_type_metadata") {
        if (auto arrAttr =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          SmallVector<llvm::Metadata *, 4> callGraphTypeIDs;
          for (mlir::Attribute item : arrAttr) {
            auto pair = mlir::dyn_cast<mlir::ArrayAttr>(item);
            if (!pair || pair.size() != 2)
              continue;
            auto offAttr = mlir::dyn_cast<mlir::IntegerAttr>(pair[0]);
            auto typeIdStr = mlir::dyn_cast<mlir::StringAttr>(pair[1]);
            if (!offAttr || !typeIdStr)
              continue;

            llvm::Metadata *typeID = llvm::MDString::get(llvmFunc->getContext(),
                                                         typeIdStr.getValue());
            llvmFunc->addTypeMetadata(offAttr.getInt(), typeID);
            callGraphTypeIDs.push_back(typeID);
          }
          if (!callGraphTypeIDs.empty()) {
            unsigned kind = llvmFunc->getContext().getMDKindID(
                "cir.call_graph_section.type_metadata");
            llvmFunc->setMetadata(
                kind,
                llvm::MDNode::get(llvmFunc->getContext(), callGraphTypeIDs));
          }
        }
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      // Convert cir.kcfi_type attribute to !kcfi_type metadata on LLVM
      // function. Matches OGCG CodeGenModule::setKCFIType
      // (CodeGenModule.cpp:3206-3218).
      if (attribute.getName() == "cir.kcfi_type") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          auto &ctx = llvmFunc->getContext();
          llvm::MDBuilder MDB(ctx);
          uint32_t typeId = static_cast<uint32_t>(intAttr.getInt());
          llvmFunc->setMetadata(
              llvm::LLVMContext::MD_kcfi_type,
              llvm::MDNode::get(ctx,
                                MDB.createConstant(llvm::ConstantInt::get(
                                    llvm::Type::getInt32Ty(ctx), typeId))));
        }
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.func_sanitize") {
        if (auto arrAttr =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue());
            arrAttr && arrAttr.size() == 2) {
          auto sigAttr = mlir::dyn_cast<mlir::IntegerAttr>(arrAttr[0]);
          auto hashAttr = mlir::dyn_cast<mlir::IntegerAttr>(arrAttr[1]);
          if (sigAttr && hashAttr) {
            auto &ctx = llvmFunc->getContext();
            llvm::MDBuilder MDB(ctx);
            auto *i32Ty = llvm::Type::getInt32Ty(ctx);
            llvmFunc->setMetadata(
                llvm::LLVMContext::MD_func_sanitize,
                MDB.createRTTIPointerPrologue(
                    llvm::ConstantInt::get(
                        i32Ty, static_cast<uint32_t>(sigAttr.getInt())),
                    llvm::ConstantInt::get(
                        i32Ty, static_cast<uint32_t>(hashAttr.getInt()))));
          }
        }
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.win_msvc_raw_objc_catchall") {
        llvmFunc->setMetadata("cir.win_msvc_raw_objc_catchall",
                              llvm::MDNode::get(llvmFunc->getContext(), {}));
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.clspv_libclc_builtin") {
        llvmFunc->setMetadata("clspv_libclc_builtin",
                              llvm::MDNode::get(llvmFunc->getContext(), {}));
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attribute.getName() == "cir.nvvm.grid_constant") {
        if (auto indices =
                mlir::dyn_cast<mlir::DenseI32ArrayAttr>(attribute.getValue())) {
          for (int32_t idx : indices.asArrayRef())
            if (idx >= 0 && static_cast<unsigned>(idx) < llvmFunc->arg_size())
              llvmFunc->addParamAttr(
                  static_cast<unsigned>(idx),
                  llvm::Attribute::get(llvmFunc->getContext(),
                                       "nvvm.grid_constant"));
        }
        func->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (auto extraAttr = mlir::dyn_cast<cir::ExtraFuncAttributesAttr>(
              attribute.getValue())) {
        for (auto attr : extraAttr.getElements()) {
          if (mlir::dyn_cast<cir::OpenCLKernelAttr>(attr.getValue())) {
            const auto uniformAttrName =
                cir::OpenCLKernelUniformWorkGroupSizeAttr::getMnemonic();
            const bool isUniform =
                extraAttr.getElements().getNamed(uniformAttrName).has_value();
            auto attrs = llvmFunc->getAttributes().addFnAttribute(
                llvmFunc->getContext(), "uniform-work-group-size",
                isUniform ? "true" : "false");
            llvmFunc->setAttributes(attrs);
          } else if (attr.getName() == "nonlazybind") {
            llvmFunc->addFnAttr(llvm::Attribute::NonLazyBind);
          } else if (auto clKernelMetadata =
                         mlir::dyn_cast<cir::OpenCLKernelMetadataAttr>(
                             attr.getValue())) {
            emitOpenCLKernelMetadata(clKernelMetadata, llvmFunc,
                                     moduleTranslation);
          } else if (auto clArgMetadata =
                         mlir::dyn_cast<cir::OpenCLKernelArgMetadataAttr>(
                             attr.getValue())) {
            emitOpenCLKernelArgMetadata(clArgMetadata, llvmFunc,
                                        moduleTranslation);
          } else if (attr.getName() == "callback") {
            auto callbackEncoding =
                mlir::dyn_cast<mlir::ArrayAttr>(attr.getValue());
            if (!callbackEncoding || callbackEncoding.empty())
              continue;

            SmallVector<int, 4> payloadIndices;
            int calleeIdx = 0;
            bool validEncoding = true;
            for (auto [index, item] : llvm::enumerate(callbackEncoding)) {
              auto intAttr = mlir::dyn_cast<mlir::IntegerAttr>(item);
              if (!intAttr) {
                validEncoding = false;
                break;
              }

              int value = static_cast<int>(intAttr.getValue().getSExtValue());
              if (index == 0)
                calleeIdx = value;
              else
                payloadIndices.push_back(value);
            }
            if (!validEncoding)
              continue;

            auto &ctx = llvmFunc->getContext();
            llvm::MDBuilder mdBuilder(ctx);
            llvmFunc->addMetadata(
                llvm::LLVMContext::MD_callback,
                *llvm::MDNode::get(ctx, {mdBuilder.createCallbackEncoding(
                                            calleeIdx, payloadIndices,
                                            /*VarArgsArePassed=*/false)}));
          } else if (attr.getName() == "kernel_arg_name") {
            auto names = mlir::dyn_cast<mlir::ArrayAttr>(attr.getValue());
            if (!names)
              continue;

            SmallVector<llvm::Metadata *, 8> argNames;
            for (auto nameAttr : names) {
              auto str = mlir::dyn_cast<mlir::StringAttr>(nameAttr);
              if (!str)
                continue;
              argNames.push_back(
                  llvm::MDString::get(llvmFunc->getContext(), str.getValue()));
            }

            llvmFunc->setMetadata(
                "kernel_arg_name",
                llvm::MDNode::get(llvmFunc->getContext(), argNames));
          }
        }
      }
      // Drop amended CIR attribute from LLVM op.
      func->removeAttr(attribute.getName());
    } else if (auto module = llvm::dyn_cast<mlir::ModuleOp>(op)) {
      llvm::Module *llvmModule = moduleTranslation.getLLVMModule();
      auto emitIntegerModuleFlag = [&](llvm::StringRef attrName,
                                       llvm::Module::ModFlagBehavior behavior,
                                       llvm::StringRef flagName) {
        if (attribute.getName() != attrName)
          return;
        auto intAttr = mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue());
        if (!intAttr)
          return;
        auto intTy = mlir::dyn_cast<mlir::IntegerType>(intAttr.getType());
        if (!intTy)
          return;
        auto *llvmIntTy =
            llvm::IntegerType::get(llvmModule->getContext(), intTy.getWidth());
        auto *valueMD = llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
            llvmIntTy, intAttr.getValue().getZExtValue()));
        llvmModule->addModuleFlag(behavior, flagName, valueMD);
      };
      auto emitStringModuleFlag = [&](llvm::StringRef attrName,
                                      llvm::Module::ModFlagBehavior behavior,
                                      llvm::StringRef flagName) {
        if (attribute.getName() != attrName)
          return;
        auto strAttr = mlir::dyn_cast<mlir::StringAttr>(attribute.getValue());
        if (!strAttr)
          return;
        llvmModule->addModuleFlag(
            behavior, flagName,
            llvm::MDString::get(llvmModule->getContext(), strAttr.getValue()));
      };
      if (auto uwTableAttr =
              mlir::dyn_cast<cir::UWTableAttr>(attribute.getValue()))
        llvmModule->setUwtable(convertUWTableKind(uwTableAttr.getValue()));
      else if (auto openclVersionAttr = mlir::dyn_cast<cir::OpenCLVersionAttr>(
                   attribute.getValue())) {
        auto &llvmContext = llvmModule->getContext();
        auto *int32Ty = llvm::IntegerType::get(llvmContext, 32);
        llvm::Metadata *oclVerElts[] = {
            llvm::ConstantAsMetadata::get(
                llvm::ConstantInt::get(int32Ty, openclVersionAttr.getMajor())),
            llvm::ConstantAsMetadata::get(
                llvm::ConstantInt::get(int32Ty, openclVersionAttr.getMinor()))};
        llvm::NamedMDNode *oclVerMD =
            llvmModule->getOrInsertNamedMetadata("opencl.ocl.version");
        oclVerMD->addOperand(llvm::MDNode::get(llvmContext, oclVerElts));
      }
      // Emit wchar_size module flag (OGCG CodeGenModule.cpp:1169-1171).
      if (attribute.getName() == "cir.wchar_size") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Error, "wchar_size",
                                    intAttr.getInt());
      }
      emitIntegerModuleFlag("cir.nvvm_reflect_ftz", llvm::Module::Override,
                            "nvvm-reflect-ftz");
      emitStringModuleFlag("cir.alloc_token_mode", llvm::Module::Error,
                           "alloc-token-mode");
      emitIntegerModuleFlag("cir.alloc_token_max", llvm::Module::Error,
                            "alloc-token-max");
      if (attribute.getName() == "cir.alloc_token_fast_abi")
        llvmModule->addModuleFlag(llvm::Module::Error, "alloc-token-fast-abi",
                                  1);
      if (attribute.getName() == "cir.alloc_token_extended")
        llvmModule->addModuleFlag(llvm::Module::Error, "alloc-token-extended",
                                  1);
      emitIntegerModuleFlag("cir.objc_version", llvm::Module::Error,
                            "Objective-C Version");
      emitIntegerModuleFlag("cir.objc_image_info_version", llvm::Module::Error,
                            "Objective-C Image Info Version");
      emitStringModuleFlag("cir.objc_image_info_section", llvm::Module::Error,
                           "Objective-C Image Info Section");
      emitIntegerModuleFlag("cir.objc_garbage_collection", llvm::Module::Error,
                            "Objective-C Garbage Collection");
      emitIntegerModuleFlag("cir.objc_gc_only", llvm::Module::Error,
                            "Objective-C GC Only");
      if (attribute.getName() == "cir.objc_gc_only_require") {
        auto &ctx = llvmModule->getContext();
        auto *int8Ty = llvm::Type::getInt8Ty(ctx);
        llvm::Metadata *ops[] = {
            llvm::MDString::get(ctx, "Objective-C Garbage Collection"),
            llvm::ConstantAsMetadata::get(
                llvm::ConstantInt::get(int8Ty, static_cast<uint8_t>(1u << 1)))};
        llvmModule->addModuleFlag(llvm::Module::Require, "Objective-C GC Only",
                                  llvm::MDNode::get(ctx, ops));
      }
      emitIntegerModuleFlag("cir.objc_is_simulated", llvm::Module::Error,
                            "Objective-C Is Simulated");
      emitIntegerModuleFlag("cir.objc_class_properties", llvm::Module::Error,
                            "Objective-C Class Properties");
      emitIntegerModuleFlag("cir.objc_enforce_class_ro_pointer_signing",
                            llvm::Module::Error,
                            "Objective-C Enforce ClassRO Pointer Signing");
      emitStringModuleFlag("cir.objc_arc_rv_marker", llvm::Module::Error,
                           llvm::objcarc::getRVMarkerModuleFlagStr());
      // Emit OpenMP version module flags (OGCG CodeGenModule.cpp:1440-1445).
      if (attribute.getName() == "cir.openmp") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          llvmModule->addModuleFlag(llvm::Module::Max, "openmp",
                                    intAttr.getInt());
          // Also set the version on the OMPIRBuilder config so that
          // version-dependent lowering (e.g. flush suppression for atomic
          // capture in OpenMP 5.1+) works correctly.
          llvm::OpenMPIRBuilder *ompBuilder =
              moduleTranslation.getOpenMPBuilder();
          ompBuilder->Config.setOpenMPVersion(intAttr.getInt());
        }
      }
      if (attribute.getName() == "cir.openmp_device") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Max, "openmp-device",
                                    intAttr.getInt());
      }
      // Emit PIC Level module flag (OGCG CodeGenModule.cpp:1473-1475).
      if (attribute.getName() == "cir.pic_level") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->setPICLevel(
              static_cast<llvm::PICLevel::Level>(intAttr.getInt()));
      }
      // Emit PIE Level module flag (OGCG CodeGenModule.cpp:1476-1477).
      if (attribute.getName() == "cir.pie_level") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->setPIELevel(
              static_cast<llvm::PIELevel::Level>(intAttr.getInt()));
      }
      // Emit Code Model module flag (OGCG CodeGenModule.cpp:1480-1490).
      if (attribute.getName() == "cir.code_model") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->setCodeModel(
              static_cast<llvm::CodeModel::Model>(intAttr.getInt()));
      }
      // Emit Large Data Threshold module flag (OGCG
      // CodeGenModule.cpp:1492-1496).
      if (attribute.getName() == "cir.large_data_threshold") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->setLargeDataThreshold(intAttr.getInt());
      }
      // Emit frame-pointer module flag (OGCG CodeGenModule.cpp:1511-1527).
      // Map clang::CodeGenOptions::FramePointerKind enum to
      // llvm::FramePointerKind (different orderings).
      if (attribute.getName() == "cir.frame_pointer") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          static const llvm::FramePointerKind clangToLLVM[] = {
              llvm::FramePointerKind::NonLeafNoReserve, // CG 0
              llvm::FramePointerKind::None,             // CG 1
              llvm::FramePointerKind::Reserved,         // CG 2
              llvm::FramePointerKind::NonLeaf,          // CG 3
              llvm::FramePointerKind::All,              // CG 4
          };
          unsigned idx = intAttr.getInt();
          if (idx < std::size(clangToLLVM))
            llvmModule->setFramePointer(clangToLLVM[idx]);
        }
      }
      // Emit MemProfProfileFilename module flag (OGCG CodeGenModule.cpp:1410).
      if (attribute.getName() == "cir.memprof_filename") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          auto &ctx = llvmModule->getContext();
          llvmModule->addModuleFlag(
              llvm::Module::Error, "MemProfProfileFilename",
              llvm::MDString::get(ctx, strAttr.getValue()));
        }
      }
      // Emit llvm.ident metadata (OGCG CodeGenModule.cpp:8074-8082).
      if (attribute.getName() == "cir.ident") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          auto &llvmContext = llvmModule->getContext();
          llvm::NamedMDNode *identMD =
              llvmModule->getOrInsertNamedMetadata("llvm.ident");
          llvm::Metadata *identNode[] = {
              llvm::MDString::get(llvmContext, strAttr.getValue())};
          identMD->addOperand(llvm::MDNode::get(llvmContext, identNode));
        }
      }
      // Emit stack-protector-guard module flags
      // (OGCG CodeGenModule.cpp:1547-1557).
      if (attribute.getName() == "cir.stack_protector_guard") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue()))
          llvmModule->setStackProtectorGuard(strAttr.getValue().str());
      }
      if (attribute.getName() == "cir.stack_protector_guard_reg") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue()))
          llvmModule->setStackProtectorGuardReg(strAttr.getValue().str());
      }
      if (attribute.getName() == "cir.stack_protector_guard_symbol") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue()))
          llvmModule->setStackProtectorGuardSymbol(strAttr.getValue().str());
      }
      if (attribute.getName() == "cir.stack_protector_guard_offset") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->setStackProtectorGuardOffset(intAttr.getInt());
      }
      // Emit probe-stack and stack-probe-size module flags
      // (OGCG CodeGenModule.cpp:1401-1408).
      if (attribute.getName() == "cir.probe_stack") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          llvmModule->addModuleFlag(
              llvm::Module::Override, "probe-stack",
              llvm::MDString::get(llvmModule->getContext(),
                                  strAttr.getValue()));
        }
      }
      if (attribute.getName() == "cir.stack_probe_size") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Min, "stack-probe-size",
                                    static_cast<uint32_t>(intAttr.getInt()));
      }
      emitIntegerModuleFlag("cir.num_register_parameters", llvm::Module::Error,
                            "NumRegisterParameters");
      emitIntegerModuleFlag("cir.direct_access_external_data",
                            llvm::Module::Max, "direct-access-external-data");
      // Emit SkipRaxSetup module flag for -mskip-rax-setup
      // (OGCG CodeGenModule.cpp:1560-1561).
      if (attribute.getName() == "cir.skip_rax_setup")
        llvmModule->addModuleFlag(llvm::Module::Override, "SkipRaxSetup", 1);
      // Emit MaxTLSAlign module flag (OGCG CodeGenModule.cpp:1565-1567).
      if (attribute.getName() == "cir.max_tls_align") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Error, "MaxTLSAlign",
                                    static_cast<uint32_t>(intAttr.getInt()));
      }
      // Emit cf-protection module flags (OGCG CodeGenModule.cpp:1280-1290).
      emitIntegerModuleFlag("cir.cf_protection_return", llvm::Module::Min,
                            "cf-protection-return");
      emitIntegerModuleFlag("cir.cf_protection_branch", llvm::Module::Min,
                            "cf-protection-branch");
      // Windows/platform-specific module flags.
      if (attribute.getName() == "cir.cfguard") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Warning, "cfguard",
                                    static_cast<uint32_t>(intAttr.getInt()));
      }
      if (attribute.getName() == "cir.ehcontguard")
        llvmModule->addModuleFlag(llvm::Module::Warning, "ehcontguard", 1);
      if (attribute.getName() == "cir.ms_kernel")
        llvmModule->addModuleFlag(llvm::Module::Warning, "ms-kernel", 1);
      if (attribute.getName() == "cir.regcallv4")
        llvmModule->addModuleFlag(llvm::Module::Override, "RegCallv4", 1);
      if (attribute.getName() == "cir.semantic_interposition")
        llvmModule->setSemanticInterposition(true);
      if (attribute.getName() == "cir.strict_vtable_pointers") {
        llvmModule->addModuleFlag(llvm::Module::Error, "StrictVTablePointers",
                                  1);
        auto &ctx = llvmModule->getContext();
        llvm::Metadata *ops[] = {
            llvm::MDString::get(ctx, "StrictVTablePointers"),
            llvm::ConstantAsMetadata::get(
                llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx), 1))};
        llvmModule->addModuleFlag(llvm::Module::Require,
                                  "StrictVTablePointersRequirement",
                                  llvm::MDNode::get(ctx, ops));
      }
      if (attribute.getName() == "cir.virtual_function_elim") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Error,
                                    "Virtual Function Elim",
                                    static_cast<uint32_t>(intAttr.getInt()));
      }
      if (attribute.getName() == "cir.virtual_calls_tested" &&
          !llvmModule->getModuleFlag("Virtual Calls Tested"))
        llvmModule->addModuleFlag(llvm::Module::Min, "Virtual Calls Tested", 1);
      if (attribute.getName() == "cir.polymorphic_typeid_marked" &&
          !llvmModule->getModuleFlag("Polymorphic Typeid Marked"))
        llvmModule->addModuleFlag(llvm::Module::Min,
                                  "Polymorphic Typeid Marked", 1);
      // Emit Cross-DSO CFI and canonical-jump-table sanitizer flags.
      if (attribute.getName() == "cir.cross_dso_cfi")
        llvmModule->addModuleFlag(llvm::Module::Override, "Cross-DSO CFI", 1);
      if (attribute.getName() == "cir.cfi_canonical_jump_tables") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Override,
                                    "CFI Canonical Jump Tables",
                                    static_cast<uint32_t>(intAttr.getInt()));
      }
      if (attribute.getName() == "cir.cfi_normalize_integers")
        llvmModule->addModuleFlag(llvm::Module::Override,
                                  "cfi-normalize-integers", 1);
      emitIntegerModuleFlag("cir.tag_stack_memory_buildattr",
                            llvm::Module::Override,
                            "tag-stack-memory-buildattr");
      // Emit RtLibUseGOT module flag for -fno-plt
      // (OGCG CodeGenModule.cpp:1500-1501).
      if (attribute.getName() == "cir.rtlib_use_got")
        llvmModule->setRtLibUseGOT();
      // Emit !llvm.dependent-libraries metadata.
      if (attribute.getName() == "cir.dependent_libraries") {
        if (auto arrayAttr =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          auto *nmd =
              llvmModule->getOrInsertNamedMetadata("llvm.dependent-libraries");
          for (auto attr : arrayAttr) {
            if (auto strAttr = mlir::dyn_cast<mlir::StringAttr>(attr))
              nmd->addOperand(llvm::MDNode::get(
                  llvmModule->getContext(),
                  llvm::MDString::get(llvmModule->getContext(),
                                      strAttr.getValue())));
          }
        }
      }
      // Emit AArch64 branch protection module flags.
      auto emitMinFlag = [&](llvm::StringRef attrName,
                             llvm::StringRef flagName) {
        if (attribute.getName() == attrName)
          if (auto intAttr =
                  mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
            llvmModule->addModuleFlag(llvm::Module::Min, flagName,
                                      static_cast<uint32_t>(intAttr.getInt()));
      };
      emitMinFlag("cir.bte", "branch-target-enforcement");
      emitMinFlag("cir.bp_pauth_lr", "branch-protection-pauth-lr");
      emitMinFlag("cir.gcs", "guarded-control-stack");
      emitMinFlag("cir.sign_return_address", "sign-return-address");
      emitMinFlag("cir.sign_return_address_all", "sign-return-address-all");
      emitMinFlag("cir.sign_return_address_with_bkey",
                  "sign-return-address-with-bkey");
      emitMinFlag("cir.ptrauth_elf_got", "ptrauth-elf-got");
      emitMinFlag("cir.ptrauth_sign_personality", "ptrauth-sign-personality");
      emitIntegerModuleFlag("cir.aarch64_elf_pauthabi_platform",
                            llvm::Module::Error,
                            "aarch64-elf-pauthabi-platform");
      emitIntegerModuleFlag("cir.aarch64_elf_pauthabi_version",
                            llvm::Module::Error,
                            "aarch64-elf-pauthabi-version");
      // Emit KCFI module flags (OGCG CodeGenModule.cpp:1263-1278).
      if (attribute.getName() == "cir.kcfi")
        llvmModule->addModuleFlag(llvm::Module::Override, "kcfi", 1);
      if (attribute.getName() == "cir.kcfi_offset") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(llvm::Module::Override, "kcfi-offset",
                                    static_cast<uint32_t>(intAttr.getInt()));
      }
      if (attribute.getName() == "cir.kcfi_arity")
        llvmModule->addModuleFlag(llvm::Module::Override, "kcfi-arity", 1);
      if (attribute.getName() == "cir.kcfi_hash") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue()))
          llvmModule->addModuleFlag(
              llvm::Module::Override, "kcfi-hash",
              llvm::MDString::get(llvmModule->getContext(),
                                  strAttr.getValue()));
      }
      // Emit amdhsa_code_object_version module flag
      // (matches OGCG CodeGenModule.cpp:1022-1031).
      emitIntegerModuleFlag("cir.amdhsa_code_object_version",
                            llvm::Module::Error, "amdhsa_code_object_version");
      // Drop amended CIR attribute from LLVM op.
      module->removeAttr(attribute.getName());
    } else if (llvm::isa<mlir::LLVM::CallOp>(op) ||
               llvm::isa<mlir::LLVM::InvokeOp>(op) ||
               llvm::isa<mlir::LLVM::CallIntrinsicOp>(op) ||
               llvm::isa<mlir::LLVM::UBSanTrap>(op)) {
      auto collectCallBases = [&]() {
        llvm::SmallVector<llvm::CallBase *, 1> callBases;
        callBases.reserve(instructions.size());
        for (auto *inst : instructions)
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
            callBases.push_back(callBase);
        if (callBases.empty()) {
          for (mlir::Value result : op->getResults())
            if (auto *callBase = llvm::dyn_cast_or_null<llvm::CallBase>(
                    moduleTranslation.lookupValue(result)))
              callBases.push_back(callBase);
        }
        return callBases;
      };
      llvm::StringRef attrName = attribute.getName();

      // UBSan/CFI-mfcall sibling attributes are pure metadata that is consumed
      // exclusively by the "cir.ubsan.handler_name" rewrite below (read via
      // op->getAttrOfType / op->hasAttr on the op, never via callBases). That
      // rewrite calls callBase->eraseFromParent() to replace the CIR UBSan stub
      // with the real __ubsan_handle_* call. Because
      // ModuleTranslation::convertDialectAttributes invokes amendOperation once
      // per dialect attribute with the SAME `instructions` ArrayRef, a later
      // call for one of these sibling attrs would re-run collectCallBases() and
      // dereference the llvm::CallInst that handler_name already freed
      // (heap-use-after-free). None of these siblings has its own amendment
      // action, and the per-attr cleanup below never removes them individually
      // (handler_name batch-erases the cir.ubsan.* set; the only
      // cir.cfi.mfcall.* attrs are kept), so returning early here is
      // behavior-preserving and order-independent while avoiding the
      // freed-instruction access.
      if ((attrName.starts_with("cir.ubsan.") &&
           attrName != "cir.ubsan.handler_name") ||
          attrName.starts_with("cir.cfi.mfcall."))
        return mlir::success();
      // The same holds for the siblings of "cir.virtual.typeid", which its
      // rewrite reads from the op: for a member function pointer call it
      // erases the `__cir_virtual_memptr_slot_load` stub, so a later call for
      // a sibling would dereference the freed call.
      if (attrName == "cir.virtual.typeid_distinct" ||
          attrName == "cir.virtual.typetest_kind" ||
          attrName == "cir.virtual.typecheckedload" ||
          attrName == "cir.virtual.assume_typetest" ||
          attrName == "cir.virtual.cfi_vcall_kind" ||
          attrName == "cir.virtual.cfi_minimal_runtime" ||
          attrName == "cir.virtual.cfi_preserve_all_regs")
        return mlir::success();

      llvm::SmallVector<llvm::CallBase *, 1> callBases = collectCallBases();

      if ((attrName == "cir.fp_exception" || attrName == "cir.rounding_mode") &&
          op->hasAttr("cir.fp_exception"))
        return amendFPConstraintAttrs(op, instructions, moduleTranslation);

      // Forward call-site allocsize attribute to LLVM IR.
      if (attrName == "cir.call_allocsize") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          uint64_t rawRepr;
          if (!strAttr.getValue().getAsInteger(10, rawRepr)) {
            for (auto *callBase : callBases)
              callBase->addFnAttr(llvm::Attribute::get(
                  callBase->getContext(), llvm::Attribute::AllocSize, rawRepr));
          }
        }
      }
      if (attrName == "cir.call_graph.callee_type") {
        if (auto typeIdAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          for (auto *callBase : callBases) {
            if (!callBase->isIndirectCall())
              continue;
            llvm::LLVMContext &ctx = callBase->getContext();
            llvm::Metadata *offset = llvm::ConstantAsMetadata::get(
                llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx), 0));
            llvm::Metadata *typeId =
                llvm::MDString::get(ctx, typeIdAttr.getValue());
            llvm::MDTuple *typeTuple =
                llvm::MDTuple::get(ctx, {offset, typeId});
            callBase->setMetadata(llvm::LLVMContext::MD_callee_type,
                                  llvm::MDNode::get(ctx, {typeTuple}));
          }
        }
        op->removeAttr(attribute.getName());
        return mlir::success();
      }
      if (attrName == kPreserveAccessIndexDITypeAttrName) {
        llvm::DIType *metadataType = nullptr;
        if (auto diTypeAttr =
                mlir::dyn_cast<mlir::LLVM::DITypeAttr>(attribute.getValue())) {
          metadataType = llvm::dyn_cast_or_null<llvm::DIType>(
              moduleTranslation.translateDebugInfo(diTypeAttr));
          metadataType = rebuildPreserveAccessIndexDIType(
              moduleTranslation.getLLVMModule()->getContext(), op,
              metadataType);
          if (auto *metadata =
                  llvm::dyn_cast_or_null<llvm::MDNode>(metadataType)) {
            for (auto *callBase : callBases)
              callBase->setMetadata(llvm::LLVMContext::MD_preserve_access_index,
                                    metadata);
          }
        }
        clearPreserveAccessIndexDebugAttrs(op);
        return mlir::success();
      }
      if (attrName.starts_with("cir.debug.") &&
          op->hasAttr(kPreserveAccessIndexDITypeAttrName))
        return mlir::success();
      enum class SimpleCallFnAttrKind {
        None,
        NoMerge,
        NoBuiltin,
        Builtin,
        StrictFP,
        NoCallback,
        NoReturn,
        ReturnsTwice,
        Cold,
        Hot,
        Convergent,
        NoDuplicate,
        OptimizeForSize,
        MinSize,
        CoroElideSafe,
      };
      auto simpleCallAttrKind =
          llvm::StringSwitch<SimpleCallFnAttrKind>(attrName)
              .Case("cir.call_nomerge", SimpleCallFnAttrKind::NoMerge)
              .Case("cir.call_nobuiltin", SimpleCallFnAttrKind::NoBuiltin)
              .Case("cir.call_builtin", SimpleCallFnAttrKind::Builtin)
              .Case("cir.call_strictfp", SimpleCallFnAttrKind::StrictFP)
              .Case("cir.call_nocallback", SimpleCallFnAttrKind::NoCallback)
              .Case("cir.call_noreturn", SimpleCallFnAttrKind::NoReturn)
              .Case("cir.call_returns_twice",
                    SimpleCallFnAttrKind::ReturnsTwice)
              .Case("cir.call_cold", SimpleCallFnAttrKind::Cold)
              .Case("cir.call_hot", SimpleCallFnAttrKind::Hot)
              .Case("cir.call_convergent", SimpleCallFnAttrKind::Convergent)
              .Case("cir.call_noduplicate", SimpleCallFnAttrKind::NoDuplicate)
              .Case("cir.call_optsize", SimpleCallFnAttrKind::OptimizeForSize)
              .Case("cir.call_minsize", SimpleCallFnAttrKind::MinSize)
              .Case("cir.call_coro_elide_safe",
                    SimpleCallFnAttrKind::CoroElideSafe)
              .Default(SimpleCallFnAttrKind::None);
      if (simpleCallAttrKind != SimpleCallFnAttrKind::None) {
        for (auto *callBase : callBases) {
          switch (simpleCallAttrKind) {
          case SimpleCallFnAttrKind::NoMerge:
            callBase->addFnAttr(llvm::Attribute::NoMerge);
            break;
          case SimpleCallFnAttrKind::NoBuiltin:
            callBase->addFnAttr(llvm::Attribute::NoBuiltin);
            break;
          case SimpleCallFnAttrKind::Builtin:
            callBase->addFnAttr(llvm::Attribute::Builtin);
            break;
          case SimpleCallFnAttrKind::StrictFP:
            callBase->addFnAttr(llvm::Attribute::StrictFP);
            break;
          case SimpleCallFnAttrKind::NoCallback:
            callBase->addFnAttr(llvm::Attribute::NoCallback);
            break;
          case SimpleCallFnAttrKind::NoReturn:
            callBase->addFnAttr(llvm::Attribute::NoReturn);
            break;
          case SimpleCallFnAttrKind::ReturnsTwice:
            callBase->addFnAttr(llvm::Attribute::ReturnsTwice);
            break;
          case SimpleCallFnAttrKind::Cold:
            callBase->addFnAttr(llvm::Attribute::Cold);
            break;
          case SimpleCallFnAttrKind::Hot:
            callBase->addFnAttr(llvm::Attribute::Hot);
            break;
          case SimpleCallFnAttrKind::Convergent:
            callBase->addFnAttr(llvm::Attribute::Convergent);
            break;
          case SimpleCallFnAttrKind::NoDuplicate:
            callBase->addFnAttr(llvm::Attribute::NoDuplicate);
            break;
          case SimpleCallFnAttrKind::OptimizeForSize:
            callBase->addFnAttr(llvm::Attribute::OptimizeForSize);
            break;
          case SimpleCallFnAttrKind::MinSize:
            callBase->addFnAttr(llvm::Attribute::MinSize);
            break;
          case SimpleCallFnAttrKind::CoroElideSafe:
            callBase->addFnAttr(llvm::Attribute::CoroElideSafe);
            break;
          case SimpleCallFnAttrKind::None:
            llvm_unreachable("unexpected simple call attribute kind");
          }
        }
      }
      if (attrName == "cir.call_memory_none") {
        for (auto *callBase : callBases)
          callBase->setDoesNotAccessMemory();
      }
      if (attrName == "must_tail" || attrName == "tail" ||
          attrName == "no_tail") {
        llvm::CallInst::TailCallKind kind = llvm::CallInst::TCK_None;
        if (attrName == "must_tail")
          kind = llvm::CallInst::TCK_MustTail;
        else if (attrName == "tail")
          kind = llvm::CallInst::TCK_Tail;
        else if (attrName == "no_tail")
          kind = llvm::CallInst::TCK_NoTail;
        for (auto *callBase : callBases)
          if (auto *callInst = llvm::dyn_cast<llvm::CallInst>(callBase))
            callInst->setTailCallKind(kind);
      }
      // Forward no_caller_saved_registers attribute to LLVM IR call
      // instruction.
      if (attrName == "cir.call_no_caller_saved_registers") {
        for (auto *callBase : callBases)
          callBase->addFnAttr(llvm::Attribute::get(
              callBase->getContext(), "no_caller_saved_registers"));
      }
      // Forward noalias return attribute to LLVM IR call instruction.
      // This is set on operator new calls when AssumeSaneOperatorNew is true.
      if (attrName == "cir.call_noalias_return") {
        for (auto *callBase : callBases)
          callBase->addRetAttr(llvm::Attribute::NoAlias);
      }
      // Forward no-builtins / no-builtin-<name> string attrs to LLVM IR.
      if (attrName == "cir.call_no-builtins" ||
          attrName.starts_with("cir.call_no-builtin-")) {
        llvm::StringRef llvmAttrName =
            attrName.drop_front(llvm::StringRef("cir.call_").size());
        for (auto *callBase : callBases)
          callBase->addFnAttr(
              llvm::Attribute::get(callBase->getContext(), llvmAttrName));
      }
      // Forward AArch64 SME/streaming callsite attrs as LLVM string attrs.
      // These are emitted by AddAttributesFromFunctionProtoType in CIRGen
      // (e.g. aarch64_pstate_sm_enabled, aarch64_pstate_sm_compatible,
      // aarch64_za_state_agnostic, aarch64_preserves_za, etc.).
      if (attrName.starts_with("cir.call_aarch64_") &&
          mlir::isa<mlir::UnitAttr>(attribute.getValue())) {
        llvm::StringRef llvmAttrName =
            attrName.drop_front(llvm::StringRef("cir.call_").size());
        for (auto *callBase : callBases)
          callBase->addFnAttr(
              llvm::Attribute::get(callBase->getContext(), llvmAttrName));
      }
      // Forward sample-profile-suffix-elision-policy to LLVM IR call site.
      if (attrName == "cir.call_sample_profile_suffix") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          for (auto *callBase : callBases)
            callBase->addFnAttr(llvm::Attribute::get(
                callBase->getContext(), "sample-profile-suffix-elision-policy",
                strAttr.getValue()));
        }
      }
      // Forward !srcloc metadata for __attribute__((error/warning)) call sites.
      if (attrName == "cir.call_srcloc") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          for (auto *callBase : callBases) {
            auto &llvmCtx = callBase->getContext();
            llvm::ConstantInt *rawLoc = llvm::ConstantInt::get(
                llvm::Type::getInt64Ty(llvmCtx), intAttr.getInt());
            callBase->setMetadata(
                "srcloc",
                llvm::MDNode::get(llvmCtx,
                                  {llvm::ConstantAsMetadata::get(rawLoc)}));
          }
        }
      }
      if (attrName == "cir.gnu_objc_message_send") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          if (payload.size() == 3) {
            auto selectorAttr = mlir::dyn_cast<mlir::StringAttr>(payload[0]);
            auto receiverClassAttr =
                mlir::dyn_cast<mlir::StringAttr>(payload[1]);
            bool isClass = false;
            if (auto isClassAttr = mlir::dyn_cast<mlir::BoolAttr>(payload[2])) {
              isClass = isClassAttr.getValue();
            } else if (auto isClassAttr =
                           mlir::dyn_cast<mlir::IntegerAttr>(payload[2])) {
              isClass = isClassAttr.getInt() != 0;
            }

            if (selectorAttr && receiverClassAttr) {
              for (auto *callBase : callBases) {
                auto &llvmCtx = callBase->getContext();
                llvm::Metadata *metadata[] = {
                    llvm::MDString::get(llvmCtx, selectorAttr.getValue()),
                    llvm::MDString::get(llvmCtx, receiverClassAttr.getValue()),
                    llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                        llvm::Type::getInt1Ty(llvmCtx), isClass))};
                callBase->setMetadata("GNUObjCMessageSend",
                                      llvm::MDNode::get(llvmCtx, metadata));
              }
            }
          }
        }
      }
      if (attrName == "cir.alloc_token") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          for (auto *callBase : callBases) {
            auto *allocTokenMD =
                buildAllocTokenMetadata(payload, callBase->getContext());
            if (!allocTokenMD)
              continue;

            auto *calledFn = callBase->getCalledFunction();
            if (calledFn && calledFn->getName() == "__cir_alloc_token_id") {
              llvm::Module *mod = calledFn->getParent();
              llvm::Function *allocTokenId =
                  llvm::Intrinsic::getOrInsertDeclaration(
                      mod, llvm::Intrinsic::alloc_token_id,
                      {callBase->getType()});
              llvm::Value *metadataArg = llvm::MetadataAsValue::get(
                  callBase->getContext(), allocTokenMD);
              callBase->setCalledFunction(allocTokenId);
              callBase->setArgOperand(0, metadataArg);
              continue;
            }

            if (!payload.empty())
              callBase->setMetadata(llvm::LLVMContext::MD_alloc_token,
                                    allocTokenMD);
          }
        }
      }
      // Rewrite CIR allow-runtime-check marker to llvm.allow.runtime.check
      // with an MDString metadata operand.
      if (attrName == "cir.call_allow_runtime_check_kind") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          for (auto *callBase : callBases) {
            auto *calledFn = callBase->getCalledFunction();
            if (!calledFn)
              continue;
            if (calledFn->getName() != "__cir_allow_runtime_check")
              continue;

            llvm::Module *mod = calledFn->getParent();
            llvm::Function *allowFn = llvm::Intrinsic::getOrInsertDeclaration(
                mod, llvm::Intrinsic::allow_runtime_check);
            llvm::Metadata *kindMD =
                llvm::MDString::get(callBase->getContext(), strAttr.getValue());
            llvm::Value *kindVal =
                llvm::MetadataAsValue::get(callBase->getContext(), kindMD);
            callBase->setCalledFunction(allowFn);
            callBase->setArgOperand(0, kindVal);
          }
        }
      }
      // Forward !clang.imprecise_release metadata to ARC intrinsic calls.
      // This metadata tells the ARC optimizer that the release can be
      // moved/merged (set for imprecise lifetime, not for precise).
      if (attrName == "cir.imprecise_release") {
        for (auto *callBase : callBases)
          callBase->setMetadata("clang.imprecise_release",
                                llvm::MDNode::get(callBase->getContext(), {}));
      }
      if (attrName == "cir.arc.copy_on_escape") {
        for (auto *callBase : callBases)
          callBase->setMetadata("clang.arc.copy_on_escape",
                                llvm::MDNode::get(callBase->getContext(), {}));
      }
      // In ObjC ARC mode without ARC EH semantics, mirror OGCG's
      // !clang.arc.no_objc_arc_exceptions metadata on all call/invoke sites so
      // ARC opts can ignore unwind edges aggressively.
      if (attrName == "cir.arc.no_objc_arc_exceptions") {
        for (auto *callBase : callBases)
          callBase->setMetadata("clang.arc.no_objc_arc_exceptions",
                                llvm::MDNode::get(callBase->getContext(), {}));
      }
      if (attrName == "cir.cleanup_attr_early_exit") {
        for (auto *callBase : callBases)
          callBase->setMetadata("cir.cleanup_attr_early_exit.pending",
                                llvm::MDNode::get(callBase->getContext(), {}));
      }
      if (attrName == "cir.defer_cleanup_dispatch_candidate") {
        for (auto *callBase : callBases) {
          auto &ctx = callBase->getContext();
          if (auto intAttr =
                  mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
            callBase->setMetadata(
                "cir.defer_cleanup_dispatch_candidate.pending",
                llvm::MDNode::get(
                    ctx, llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                             llvm::Type::getInt64Ty(ctx),
                             intAttr.getValue().getZExtValue()))));
          } else {
            callBase->setMetadata(
                "cir.defer_cleanup_dispatch_candidate.pending",
                llvm::MDNode::get(ctx, {}));
          }
        }
      }
      // Mark ARC attached-call operand bundles for post-translation fixup.
      // amendOperation cannot replace call instructions because the per-op
      // value mapping becomes stale for subsequent translated users.
      if (attrName == "cir.arc.attachedcall") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          for (auto *callBase : callBases) {
            auto &ctx = callBase->getContext();
            callBase->setMetadata(
                "cir.arc.attachedcall.pending",
                llvm::MDNode::get(
                    ctx, llvm::MDString::get(ctx, strAttr.getValue())));
          }
        }
      }
      // Mark indirect calls for KCFI operand bundle addition in
      // post-processing. We cannot replace the call instruction here (during
      // per-op translation) because it would invalidate the MLIR value mapping
      // for later ops. Instead, attach temporary metadata that the
      // post-translation step converts into a proper operand bundle.
      if (attrName == "cir.kcfi") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          uint32_t typeId = static_cast<uint32_t>(intAttr.getInt());
          for (auto *callBase : callBases) {
            auto &ctx = callBase->getContext();
            llvm::MDBuilder MDB(ctx);
            callBase->setMetadata(
                "cir.kcfi.pending",
                llvm::MDNode::get(ctx,
                                  MDB.createConstant(llvm::ConstantInt::get(
                                      llvm::Type::getInt32Ty(ctx), typeId))));
          }
        }
      }
      if (attrName == "cir.ptrauth") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          if (payload.size() == 2) {
            auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[0]);
            auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[1]);
            if (keyAttr && discAttr) {
              for (auto *callBase : callBases) {
                auto &ctx = callBase->getContext();
                llvm::MDBuilder MDB(ctx);
                callBase->setMetadata(
                    "cir.ptrauth.pending",
                    llvm::MDNode::get(
                        ctx,
                        {MDB.createConstant(llvm::ConstantInt::get(
                             llvm::Type::getInt32Ty(ctx), keyAttr.getInt())),
                         MDB.createConstant(llvm::ConstantInt::get(
                             llvm::Type::getInt64Ty(ctx),
                             discAttr.getValue().getZExtValue()))}));
              }
            }
          }
        }
      }
      if (attrName == "cir.ptrauth.blend_vtable_slot") {
        for (auto *callBase : callBases)
          callBase->setMetadata("cir.ptrauth.blend_vtable_slot.pending",
                                llvm::MDNode::get(callBase->getContext(), {}));
      }
      if (attrName == "cir.throw_dtor_ptrauth") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          if (payload.size() == 2) {
            auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[0]);
            auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[1]);
            if (keyAttr && discAttr) {
              for (auto *callBase : callBases) {
                auto *calledFn = callBase->getCalledFunction();
                if (!calledFn || calledFn->getName() != "__cxa_throw")
                  continue;
                if (callBase->arg_size() < 3)
                  continue;
                auto *dtorC =
                    llvm::dyn_cast<llvm::Constant>(callBase->getArgOperand(2));
                if (!dtorC)
                  continue;
                llvm::LLVMContext &ctx = callBase->getContext();
                llvm::Constant *signedDtor = llvm::ConstantPtrAuth::get(
                    dtorC,
                    llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx),
                                           keyAttr.getInt()),
                    llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx),
                                           discAttr.getValue().getZExtValue()),
                    llvm::Constant::getNullValue(dtorC->getType()),
                    llvm::Constant::getNullValue(dtorC->getType()));
                callBase->setArgOperand(2, signedDtor);
              }
            }
          }
        }
      }
      if (attrName == "cir.atexit_callback_ptrauth") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          if (payload.size() == 2) {
            auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[0]);
            auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[1]);
            if (keyAttr && discAttr) {
              for (auto *callBase : callBases) {
                auto *calledFn = callBase->getCalledFunction();
                if (!calledFn)
                  continue;
                StringRef calledName = calledFn->getName();
                if (calledName != "__cxa_atexit" &&
                    calledName != "__cxa_thread_atexit" &&
                    calledName != "_tlv_atexit" && calledName != "atexit")
                  continue;
                if (callBase->arg_size() < 1)
                  continue;
                auto *callback =
                    llvm::dyn_cast<llvm::Constant>(callBase->getArgOperand(0));
                if (!callback)
                  continue;
                llvm::LLVMContext &ctx = callBase->getContext();
                llvm::Constant *signedCallback = llvm::ConstantPtrAuth::get(
                    callback,
                    llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx),
                                           keyAttr.getInt()),
                    llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx),
                                           discAttr.getValue().getZExtValue()),
                    llvm::Constant::getNullValue(callback->getType()),
                    llvm::Constant::getNullValue(callback->getType()));
                callBase->setArgOperand(0, signedCallback);
              }
            }
          }
        }
      }
      if (attrName == "cir.cfi.icall.typeid") {
        auto typeIdAttr =
            mlir::dyn_cast<mlir::StringAttr>(attribute.getValue());
        if (typeIdAttr) {
          auto handlerKindAttr =
              op->getAttrOfType<mlir::StringAttr>("cir.cfi.icall.kind");
          auto typeTestKindAttr = op->getAttrOfType<mlir::StringAttr>(
              "cir.cfi.icall.typetest_kind");
          bool cfiMinimalRuntime = op->hasAttr("cir.cfi.icall.minimal_runtime");
          bool cfiPreserveAllRegs =
              op->hasAttr("cir.cfi.icall.preserve_all_regs");
          auto sourceFileAttr =
              op->getAttrOfType<mlir::StringAttr>("cir.ubsan.source_file");
          auto sourceLineAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.source_line");
          auto sourceColumnAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.source_column");
          auto typeNameAttr =
              op->getAttrOfType<mlir::StringAttr>("cir.ubsan.type_name");
          auto typeKindAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.type_kind");
          auto typeInfoAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.type_info");
          auto tckAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.type_check_kind");

          for (auto *inst : instructions) {
            auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst);
            if (!callBase)
              continue;

            llvm::LLVMContext &ctx = callBase->getContext();
            llvm::MDBuilder mdb(ctx);
            auto intMD = [&](uint64_t value) -> llvm::Metadata * {
              return mdb.createConstant(
                  llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx), value));
            };
            llvm::Metadata *typeIdMD = nullptr;
            if (typeTestKindAttr && typeTestKindAttr.getValue() == "hidden") {
              auto &cached =
                  translationCaches()
                      .hiddenTypeIdCache[typeIdAttr.getValue().str()];
              if (!cached)
                cached = llvm::MDNode::getDistinct(ctx, {});
              typeIdMD = cached;
            } else {
              typeIdMD = llvm::MDString::get(ctx, typeIdAttr.getValue());
            }
            callBase->setMetadata(
                "cir.cfi.icall.pending",
                llvm::MDNode::get(
                    ctx,
                    {typeIdMD,
                     llvm::MDString::get(ctx, handlerKindAttr
                                                  ? handlerKindAttr.getValue()
                                                  : llvm::StringRef("abort")),
                     intMD(cfiMinimalRuntime), intMD(cfiPreserveAllRegs),
                     llvm::MDString::get(ctx, sourceFileAttr
                                                  ? sourceFileAttr.getValue()
                                                  : llvm::StringRef()),
                     intMD(sourceLineAttr ? sourceLineAttr.getInt() : 0),
                     intMD(sourceColumnAttr ? sourceColumnAttr.getInt() : 0),
                     llvm::MDString::get(ctx, typeNameAttr
                                                  ? typeNameAttr.getValue()
                                                  : llvm::StringRef()),
                     intMD(typeKindAttr ? typeKindAttr.getValue()
                                              .zextOrTrunc(16)
                                              .getZExtValue()
                                        : 0xFFFF),
                     intMD(typeInfoAttr ? typeInfoAttr.getValue()
                                              .zextOrTrunc(16)
                                              .getZExtValue()
                                        : 0),
                     intMD(
                         tckAttr
                             ? tckAttr.getValue().zextOrTrunc(8).getZExtValue()
                             : 0),
                     llvm::MDString::get(ctx, typeIdAttr.getValue())}));
          }

          op->removeAttr("cir.cfi.icall.typeid");
          op->removeAttr("cir.cfi.icall.kind");
          op->removeAttr("cir.cfi.icall.typetest_kind");
          op->removeAttr("cir.cfi.icall.minimal_runtime");
          op->removeAttr("cir.cfi.icall.preserve_all_regs");
          return mlir::success();
        }
      }
      // Emit virtual-call devirtualization IR sequences for calls marked by
      // CIRGen. This covers both speculative/WPD type tests and the stronger
      // VFE llvm.type.checked.load form used for hidden-LTO virtual calls.
      if (attrName == "cir.virtual.typeid") {
        auto typeIdAttr =
            mlir::dyn_cast<mlir::StringAttr>(attribute.getValue());
        if (typeIdAttr) {
          bool useTypeCheckedLoad =
              op->hasAttr("cir.virtual.typecheckedload") ||
              !op->hasAttr("cir.virtual.typetest_kind");
          bool useDistinctTypeId = op->hasAttr("cir.virtual.typeid_distinct");
          auto cfiVCallKindAttr =
              op->getAttrOfType<mlir::StringAttr>("cir.virtual.cfi_vcall_kind");
          bool isCFIVCall = cfiVCallKindAttr != nullptr;
          bool cfiMinimalRuntime =
              op->hasAttr("cir.virtual.cfi_minimal_runtime");
          bool cfiPreserveAllRegs =
              op->hasAttr("cir.virtual.cfi_preserve_all_regs");
          llvm::StringRef kind = "hidden";
          if (auto kindAttr = op->getAttrOfType<mlir::StringAttr>(
                  "cir.virtual.typetest_kind"))
            kind = kindAttr.getValue();
          auto sourceFileAttr =
              op->getAttrOfType<mlir::StringAttr>("cir.ubsan.source_file");
          auto sourceLineAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.source_line");
          auto sourceColumnAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.source_column");
          auto typeNameAttr =
              op->getAttrOfType<mlir::StringAttr>("cir.ubsan.type_name");
          auto typeKindAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.type_kind");
          auto typeInfoAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.type_info");
          auto tckAttr =
              op->getAttrOfType<mlir::IntegerAttr>("cir.ubsan.type_check_kind");

          if (isCFIVCall) {
            for (auto *inst : instructions) {
              auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst);
              if (!callBase)
                continue;
              if (auto *calledFn = callBase->getCalledFunction();
                  calledFn &&
                  calledFn->getName() == "__cir_virtual_memptr_slot_load")
                continue;

              llvm::LLVMContext &ctx = callBase->getContext();
              llvm::MDBuilder mdb(ctx);
              auto intMD = [&](uint64_t value) -> llvm::Metadata * {
                return mdb.createConstant(
                    llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx), value));
              };
              // An internal type is tested against the distinct node its
              // vtables carry (OGCG CreateMetadataIdentifierForType).
              llvm::Metadata *typeIdMD = nullptr;
              if (useDistinctTypeId) {
                auto &cached =
                    translationCaches()
                        .hiddenTypeIdCache[typeIdAttr.getValue().str()];
                if (!cached)
                  cached = llvm::MDNode::getDistinct(ctx, {});
                typeIdMD = cached;
              } else {
                typeIdMD = llvm::MDString::get(ctx, typeIdAttr.getValue());
              }
              callBase->setMetadata(
                  "cir.cfi.vcall.pending",
                  llvm::MDNode::get(
                      ctx,
                      {typeIdMD, llvm::MDString::get(ctx, kind),
                       llvm::MDString::get(
                           ctx, cfiVCallKindAttr ? cfiVCallKindAttr.getValue()
                                                 : llvm::StringRef()),
                       intMD(useTypeCheckedLoad), intMD(cfiMinimalRuntime),
                       intMD(cfiPreserveAllRegs),
                       llvm::MDString::get(ctx, sourceFileAttr
                                                    ? sourceFileAttr.getValue()
                                                    : llvm::StringRef()),
                       intMD(sourceLineAttr ? sourceLineAttr.getInt() : 0),
                       intMD(sourceColumnAttr ? sourceColumnAttr.getInt() : 0),
                       llvm::MDString::get(ctx, typeNameAttr
                                                    ? typeNameAttr.getValue()
                                                    : llvm::StringRef()),
                       intMD(typeKindAttr ? typeKindAttr.getValue()
                                                .zextOrTrunc(16)
                                                .getZExtValue()
                                          : 0xFFFF),
                       intMD(typeInfoAttr ? typeInfoAttr.getValue()
                                                .zextOrTrunc(16)
                                                .getZExtValue()
                                          : 0),
                       intMD(tckAttr ? tckAttr.getValue()
                                           .zextOrTrunc(8)
                                           .getZExtValue()
                                     : 0)}));
            }

            op->removeAttr("cir.virtual.cfi_vcall_kind");
            op->removeAttr("cir.virtual.cfi_minimal_runtime");
            op->removeAttr("cir.virtual.cfi_preserve_all_regs");
            op->removeAttr("cir.virtual.typecheckedload");
            op->removeAttr("cir.virtual.typetest_kind");
            return mlir::success();
          }
          // The other virtual calls are rewritten on the LLVM dialect
          // (cir::direct::rewriteVirtualCalls).
        }
      }
      // Forward !nosanitize metadata to call instructions.
      if (attrName == "cir.nosanitize") {
        for (auto *callBase : callBases)
          callBase->setNoSanitizeMetadata();
      }
      // Rewrite CIR UBSan stubs to real UBSan handler calls with proper
      // static data globals.
      // The UBSan handler calls and the vptr checks' cache probes are made on
      // the LLVM dialect (cir::direct::rewriteUBSanHandlers,
      // cir::direct::rewriteCFIAndVptrChecks).
      // Rewrite __cir_instrprof_increment stub calls in the call-op
      // captured scope (non-OpenMP CIR codegen). The OpenMP-parallel case
      // is handled in a separate `else if` branch on omp.ParallelOp below.
      if (attrName == "cir.instrprof_func_name") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          for (auto *callBase : callBases) {
            auto *calledFn = callBase->getCalledFunction();
            if (!calledFn)
              continue;
            // The call is the intrinsic when the rewrite on the LLVM dialect
            // made it (cir::direct::rewriteInstrProfIncrements).
            const bool isStep =
                calledFn->getName() == "__cir_instrprof_increment_step" ||
                calledFn->getIntrinsicID() ==
                    llvm::Intrinsic::instrprof_increment_step;
            if (calledFn->getName() != "__cir_instrprof_increment" && !isStep &&
                calledFn->getIntrinsicID() !=
                    llvm::Intrinsic::instrprof_increment)
              continue;

            llvm::Module *mod = calledFn->getParent();

            // Determine the PGO function linkage. classic CodeGenPGO creates
            // the FuncNameVar with the instrumented function's own linkage
            // (CodeGenPGO::setFuncName -> createPGOFuncNameVar). Use the
            // containing LLVM function's linkage here: it is always available
            // and always correct, whereas the cir.instrprof_func_linkage
            // attribute is stripped from the op before this handler runs (the
            // dialect attributes are visited in sorted order, so the
            // ..._linkage attribute is consumed and dropped before the
            // ..._name attribute that drives this rewrite).
            auto linkage = callBase->getFunction()->getLinkage();

            // Create or reuse the FuncNameVar global. Multiple
            // instrprof.increment calls in the same function must share ONE
            // FuncNameVar, otherwise the downstream InstrProfiling pass keys
            // its per-function counter array off distinct name globals and
            // emits duplicate @__profc_/@__profd_ arrays (one per counter),
            // splitting the function's counters and corrupting merges.
            //
            // The lookup name must match the name createPGOFuncNameVar will
            // actually assign. That routine remaps the linkage before naming
            // (InstrProf.cpp createPGOFuncNameVar): internal/external become
            // private, extern_weak/available_externally become linkonce. Only
            // isLocalLinkage() affects the name (local names sanitize illegal
            // chars such as the ':' in a file-prefixed static-function name),
            // so mirror that remap when computing the lookup name; without it
            // an internal function whose PGO name defaulted to external
            // linkage would sanitize inconsistently and never dedup.
            auto nameVarLinkage = linkage;
            if (mod->getTargetTriple().isGPU())
              nameVarLinkage = llvm::GlobalValue::ExternalLinkage;
            else if (nameVarLinkage == llvm::GlobalValue::ExternalWeakLinkage)
              nameVarLinkage = llvm::GlobalValue::LinkOnceAnyLinkage;
            else if (nameVarLinkage ==
                     llvm::GlobalValue::AvailableExternallyLinkage)
              nameVarLinkage = llvm::GlobalValue::LinkOnceODRLinkage;
            else if (nameVarLinkage == llvm::GlobalValue::InternalLinkage ||
                     nameVarLinkage == llvm::GlobalValue::ExternalLinkage)
              nameVarLinkage = llvm::GlobalValue::PrivateLinkage;

            auto varName =
                llvm::getPGOFuncNameVarName(strAttr.getValue(), nameVarLinkage);
            auto *funcNameVar = mod->getNamedGlobal(varName);
            if (!funcNameVar)
              funcNameVar =
                  llvm::createPGOFuncNameVar(*mod, linkage, strAttr.getValue());

            // Create PGOFuncName metadata on parent function (idempotent
            // if already set).
            llvm::createPGOFuncNameMetadata(*callBase->getFunction(),
                                            strAttr.getValue());

            // Get the instrprof.increment[.step] intrinsic.
            auto *instrprofFn = llvm::Intrinsic::getOrInsertDeclaration(
                mod, isStep ? llvm::Intrinsic::instrprof_increment_step
                            : llvm::Intrinsic::instrprof_increment);

            // Normalize FuncNameVar pointer to addrspace 0.
            auto *normalizedPtr =
                llvm::ConstantExpr::getPointerBitCastOrAddrSpaceCast(
                    funcNameVar,
                    llvm::PointerType::get(callBase->getContext(), 0));

            // Replace call: target -> instrprof.increment,
            // arg0 -> funcNameVar.
            callBase->setCalledFunction(instrprofFn);
            callBase->setArgOperand(0, normalizedPtr);
          }
        }
      }
      // Drop cir.instrprof_func_linkage alongside the name attribute.
      if (attrName == "cir.instrprof_func_name")
        op->removeAttr("cir.instrprof_func_linkage");

      // Drop amended CIR attributes from the LLVM op after all per-attribute
      // amend callbacks have run for this call-like op. Some UBSan rewrites
      // need to inspect sibling attrs such as cir.ubsan.handler_kind while
      // handling cir.ubsan.handler_name; removing them eagerly here would make
      // the translation order observable and break recover-vs-abort parity.
      if (attrName.starts_with("cir.ubsan.")) {
        if (attrName == "cir.ubsan.handler_name") {
          constexpr llvm::StringLiteral UBSanAttrsToErase[] = {
              "cir.ubsan.handler_name",
              "cir.ubsan.source_file",
              "cir.ubsan.source_line",
              "cir.ubsan.source_column",
              "cir.ubsan.attr.source_file",
              "cir.ubsan.attr.source_line",
              "cir.ubsan.attr.source_column",
              "cir.ubsan.arg_index",
              "cir.ubsan.type_name",
              "cir.ubsan.type_kind",
              "cir.ubsan.type_info",
              "cir.ubsan.type_check_kind",
              "cir.ubsan.log2_alignment",
              "cir.ubsan.type_hash",
              "cir.ubsan.rtti_name",
              "cir.ubsan.handler_kind",
              "cir.cfi.mfcall.minimal_runtime",
              "cir.cfi.mfcall.preserve_all_regs",
              "cir.ubsan.src_type_name",
              "cir.ubsan.src_type_kind",
              "cir.ubsan.src_type_info",
              "cir.ubsan.dst_type_name",
              "cir.ubsan.dst_type_kind",
              "cir.ubsan.dst_type_info",
              "cir.ubsan.implicit_conversion_check_kind",
              "cir.ubsan.lhs_type_name",
              "cir.ubsan.lhs_type_kind",
              "cir.ubsan.lhs_type_info",
              "cir.ubsan.rhs_type_name",
              "cir.ubsan.rhs_type_kind",
              "cir.ubsan.rhs_type_info",
              "cir.ubsan.index_type_name",
              "cir.ubsan.index_type_kind",
              "cir.ubsan.index_type_info"};
          for (llvm::StringLiteral name : UBSanAttrsToErase)
            op->removeAttr(name);
        }
      } else if (attrName.starts_with("cir.virtual.")) {
        static constexpr llvm::StringLiteral VirtualCallAttrsToKeep[] = {
            "cir.virtual.typeid",
            "cir.virtual.typeid_distinct",
            "cir.virtual.cfi_vcall_kind",
            "cir.virtual.cfi_minimal_runtime",
            "cir.virtual.cfi_preserve_all_regs",
            "cir.virtual.typecheckedload",
            "cir.virtual.typetest_kind",
            "cir.virtual.assume_typetest",
        };
        if (!llvm::is_contained(VirtualCallAttrsToKeep, attrName))
          op->removeAttr(attribute.getName());
      } else if (attrName.starts_with("cir.cfi.icall.")) {
        static constexpr llvm::StringLiteral CFIICallAttrsToKeep[] = {
            "cir.cfi.icall.typeid",
            "cir.cfi.icall.kind",
            "cir.cfi.icall.minimal_runtime",
            "cir.cfi.icall.preserve_all_regs",
        };
        if (!llvm::is_contained(CFIICallAttrsToKeep, attrName))
          op->removeAttr(attribute.getName());
      } else if (attrName.starts_with("cir.cfi.mfcall.")) {
        static constexpr llvm::StringLiteral CFIMFCallAttrsToKeep[] = {
            "cir.cfi.mfcall.minimal_runtime",
            "cir.cfi.mfcall.preserve_all_regs",
        };
        if (!llvm::is_contained(CFIMFCallAttrsToKeep, attrName))
          op->removeAttr(attribute.getName());
      } else if (attrName.starts_with("cir.call_")) {
        // Generic handler: forward unknown cir.call_<name> attrs with string
        // values as LLVM string attributes on the call instruction (e.g.
        // modular-format). Skip attrs already handled by specific handlers.
        static constexpr llvm::StringLiteral handledCallAttrs[] = {
            "cir.call_allocsize",
            "cir.call_nomerge",
            "cir.call_nobuiltin",
            "cir.call_builtin",
            "cir.call_strictfp",
            "cir.call_memory_none",
            "cir.call_nocallback",
            "cir.call_noreturn",
            "cir.call_returns_twice",
            "cir.call_cold",
            "cir.call_hot",
            "cir.call_convergent",
            "cir.call_noduplicate",
            "cir.call_noalias_return",
            "cir.call_srcloc",
            "cir.call_optsize",
            "cir.call_minsize",
            "cir.call_no_caller_saved_registers",
            "cir.call_coro_elide_safe",
            "cir.call_sample_profile_suffix",
            "cir.call_allow_runtime_check_kind",
        };
        if (!llvm::is_contained(handledCallAttrs, attrName) &&
            !attrName.starts_with("cir.call_no-builtin") &&
            !attrName.starts_with("cir.call_aarch64_") &&
            !attrName.starts_with("cir.call_cir.")) {
          llvm::StringRef llvmAttrName =
              attrName.drop_front(llvm::StringRef("cir.call_").size());
          if (auto strVal =
                  mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
            for (auto *callBase : callBases)
              callBase->addFnAttr(llvm::Attribute::get(
                  callBase->getContext(), llvmAttrName, strVal.getValue()));
          } else if (mlir::isa<mlir::UnitAttr>(attribute.getValue())) {
            for (auto *callBase : callBases)
              callBase->addFnAttr(
                  llvm::Attribute::get(callBase->getContext(), llvmAttrName));
          }
        }
        op->removeAttr(attribute.getName());
      } else {
        op->removeAttr(attribute.getName());
      }
    } else if (attribute.getName() == "cir.call_strictfp" ||
               attribute.getName() == "cir.call_memory_none") {
      llvm::SmallVector<llvm::CallBase *, 1> callBases;
      callBases.reserve(instructions.size());
      for (auto *inst : instructions)
        if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
          callBases.push_back(callBase);
      if (callBases.empty()) {
        for (mlir::Value result : op->getResults())
          if (auto *callBase = llvm::dyn_cast_or_null<llvm::CallBase>(
                  moduleTranslation.lookupValue(result)))
            callBases.push_back(callBase);
      }
      for (auto *callBase : callBases)
        if (attribute.getName() == "cir.call_strictfp")
          callBase->addFnAttr(llvm::Attribute::StrictFP);
        else
          callBase->setDoesNotAccessMemory();
      op->removeAttr(attribute.getName());
    } else if (llvm::isa<mlir::LLVM::InlineAsmOp>(op)) {
      // Forward nounwind to inline asm CallInst. OGCG unconditionally adds
      // nounwind to inline asm calls (CGStmt.cpp:2655) unless there is an
      // unwind clobber.
      if (attribute.getName() == "cir.asm_nounwind") {
        for (auto *inst : instructions)
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
            callBase->addFnAttr(llvm::Attribute::NoUnwind);
      }
      // Forward readnone/readonly memory effects to inline asm CallInst.
      // OGCG sets these in UpdateAsmCallInst (CGStmt.cpp:2659-2665).
      if (attribute.getName() == "cir.asm_readnone") {
        for (auto *inst : instructions)
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
            callBase->setDoesNotAccessMemory();
      }
      if (attribute.getName() == "cir.asm_readonly") {
        for (auto *inst : instructions)
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
            callBase->setOnlyReadsMemory();
      }
      // Forward nomerge from [[clang::nomerge]] to inline asm CallInst.
      // Matches OGCG UpdateAsmCallInst (CGStmt.cpp:2657-2658).
      if (attribute.getName() == "cir.asm_nomerge") {
        for (auto *inst : instructions)
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
            callBase->addFnAttr(llvm::Attribute::NoMerge);
      }
      // Forward convergent to inline asm CallInst (CUDA/OpenCL modes).
      // Matches OGCG UpdateAsmCallInst (CGStmt.cpp:2696-2701).
      if (attribute.getName() == "cir.asm_convergent") {
        for (auto *inst : instructions)
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
            callBase->addFnAttr(llvm::Attribute::Convergent);
      }
      // Forward !srcloc metadata for inline asm backend diagnostics.
      if (attribute.getName() == "cir.asm_srcloc") {
        if (auto locs = mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          if (llvm::MDNode *srcloc =
                  getAsmSrcLocMD(locs, moduleTranslation.getLLVMContext())) {
            for (auto *inst : instructions)
              if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst))
                callBase->setMetadata("srcloc", srcloc);
          }
        }
      }
      op->removeAttr(attribute.getName());
    } else if (llvm::isa<mlir::LLVM::CondBrOp>(op) ||
               llvm::isa<mlir::LLVM::SwitchOp>(op)) {
      // Forward !unpredictable metadata to branch/switch instructions.
      if (attribute.getName() == "cir.unpredictable") {
        for (auto *inst : instructions) {
          if (auto *brInst = llvm::dyn_cast<llvm::BranchInst>(inst)) {
            brInst->setMetadata(llvm::LLVMContext::MD_unpredictable,
                                llvm::MDNode::get(brInst->getContext(), {}));
          } else if (auto *swInst = llvm::dyn_cast<llvm::SwitchInst>(inst)) {
            swInst->setMetadata(llvm::LLVMContext::MD_unpredictable,
                                llvm::MDNode::get(swInst->getContext(), {}));
          }
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.hlsl.controlflow.hint") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          auto *hintConstant = llvm::ConstantInt::get(
              llvm::Type::getInt32Ty(moduleTranslation.getLLVMContext()),
              intAttr.getInt());
          for (auto *inst : instructions) {
            if (auto *branchLike = llvm::dyn_cast<llvm::Instruction>(inst)) {
              llvm::MDBuilder mdBuilder(branchLike->getContext());
              llvm::Metadata *vals[] = {
                  mdBuilder.createString("hlsl.controlflow.hint"),
                  mdBuilder.createConstant(hintConstant)};
              branchLike->setMetadata(
                  "hlsl.controlflow.hint",
                  llvm::MDNode::get(branchLike->getContext(), vals));
            }
          }
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.nosanitize") {
        for (auto *inst : instructions)
          if (auto *i = llvm::dyn_cast<llvm::Instruction>(inst))
            i->setNoSanitizeMetadata();
        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::UBSanTrap>(op) ||
               llvm::isa<mlir::LLVM::Trap>(op) ||
               llvm::isa<mlir::LLVM::UnreachableOp>(op) ||
               llvm::isa<mlir::LLVM::ExtractValueOp>(op) ||
               (llvm::isa<mlir::LLVM::FCmpOp>(op) &&
                !op->hasAttr("cir.fp_exception")) ||
               llvm::isa<mlir::LLVM::CallIntrinsicOp>(op) ||
               llvm::isa<mlir::LLVM::AndOp>(op) ||
               llvm::isa<mlir::LLVM::BitcastOp>(op) ||
               llvm::isa<mlir::LLVM::ICmpOp>(op) ||
               llvm::isa<mlir::LLVM::IntToPtrOp>(op) ||
               llvm::isa<mlir::LLVM::PtrToIntOp>(op) ||
               llvm::isa<mlir::LLVM::SExtOp>(op) ||
               llvm::isa<mlir::LLVM::ZExtOp>(op) ||
               llvm::isa<mlir::LLVM::TruncOp>(op) ||
               llvm::isa<mlir::LLVM::XOrOp>(op) ||
               llvm::isa<mlir::LLVM::BrOp>(op) ||
               llvm::isa<mlir::LLVM::GEPOp>(op)) {
      if (attribute.getName() == "cir.nosanitize") {
        for (auto *inst : instructions)
          if (auto *i = llvm::dyn_cast<llvm::Instruction>(inst))
            i->setNoSanitizeMetadata();
        op->removeAttr(attribute.getName());
      }
    } else if (auto globalOp = llvm::dyn_cast<mlir::LLVM::GlobalOp>(op)) {
      auto *gv =
          cast<llvm::GlobalVariable>(moduleTranslation.lookupGlobal(globalOp));
      // Keep the final LLVM IR global visibility in sync with the lowered
      // LLVM dialect global before applying CIR-specific fixups.
      switch (globalOp.getVisibility_()) {
      case mlir::LLVM::Visibility::Default:
        gv->setVisibility(llvm::GlobalValue::DefaultVisibility);
        break;
      case mlir::LLVM::Visibility::Hidden:
        gv->setVisibility(llvm::GlobalValue::HiddenVisibility);
        break;
      case mlir::LLVM::Visibility::Protected:
        gv->setVisibility(llvm::GlobalValue::ProtectedVisibility);
        break;
      }

      // Set the TLS model on the LLVM IR GlobalVariable. The MLIR LLVM dialect
      // only supports a boolean thread_local flag (defaulting to
      // GeneralDynamic), so non-default TLS models are carried as a
      // discardable "cir.tls_model" attribute.
      if (attribute.getName() == "cir.tls_model") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          auto model = static_cast<cir::TLS_Model>(intAttr.getInt());
          switch (model) {
          case cir::TLS_Model::LocalDynamic:
            gv->setThreadLocalMode(llvm::GlobalValue::LocalDynamicTLSModel);
            break;
          case cir::TLS_Model::InitialExec:
            gv->setThreadLocalMode(llvm::GlobalValue::InitialExecTLSModel);
            break;
          case cir::TLS_Model::LocalExec:
            gv->setThreadLocalMode(llvm::GlobalValue::LocalExecTLSModel);
            break;
          default:
            break;
          }
        }
        op->removeAttr(attribute.getName());
      }
      // Set DLL storage class on GlobalVariable.
      if (attribute.getName() == "cir.dll_storage_class") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          if (strAttr.getValue() == "dllexport")
            gv->setDLLStorageClass(llvm::GlobalValue::DLLExportStorageClass);
          else if (strAttr.getValue() == "dllimport")
            gv->setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.no_cfi") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          llvm::Constant *init = gv->getInitializer();
          if (init) {
            llvm::Constant *rewrittenInit = init;
            for (mlir::Attribute entryAttr : payload) {
              auto entry = mlir::dyn_cast<mlir::ArrayAttr>(entryAttr);
              if (!entry)
                continue;
              llvm::SmallVector<unsigned, 8> path;
              bool validPath = true;
              for (mlir::Attribute idxAttr : entry) {
                auto idx = mlir::dyn_cast<mlir::IntegerAttr>(idxAttr);
                if (!idx) {
                  validPath = false;
                  break;
                }
                path.push_back(static_cast<unsigned>(idx.getInt()));
              }
              if (!validPath)
                continue;
              if (llvm::Constant *updated =
                      applyNoCFIAtPath(rewrittenInit, path))
                rewrittenInit = updated;
            }
            if (rewrittenInit != init)
              gv->setInitializer(rewrittenInit);
          }
        }
        op->removeAttr(attribute.getName());
      }
      // Match OGCG CodeGenVTables::RemoveHwasanMetadata for relative vtables
      // and RTTI proxy globals that must remain unsanitized under HWASan.
      if (attribute.getName() == "cir.no_sanitize_hwaddress") {
        llvm::GlobalValue::SanitizerMetadata meta;
        if (gv->hasSanitizerMetadata())
          meta = gv->getSanitizerMetadata();
        meta.NoHWAddress = true;
        gv->setSanitizerMetadata(meta);
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.static_init_unit") {
        if (llvm::MDNode *unit =
                getStaticInitUnitNode(attribute.getValue(), gv->getContext()))
          gv->setMetadata("static_init_unit", unit);
        op->removeAttr(attribute.getName());
      }
      // Match OGCG SanitizerMetadata::reportGlobal() for ASan/KASan globals
      // that should bypass global instrumentation.
      if (attribute.getName() == "cir.no_sanitize_address") {
        llvm::GlobalValue::SanitizerMetadata meta;
        if (gv->hasSanitizerMetadata())
          meta = gv->getSanitizerMetadata();
        meta.NoAddress = true;
        gv->setSanitizerMetadata(meta);
        op->removeAttr(attribute.getName());
      }
      // Match OGCG SanitizerMetadata::reportGlobal() for init-order metadata.
      if (attribute.getName() == "cir.sanitize_address_dyninit") {
        llvm::GlobalValue::SanitizerMetadata meta;
        if (gv->hasSanitizerMetadata())
          meta = gv->getSanitizerMetadata();
        meta.IsDynInit = true;
        gv->setSanitizerMetadata(meta);
        op->removeAttr(attribute.getName());
      }
      // Match OGCG SanitizerMetadata::reportGlobal() for MemtagGlobals.
      if (attribute.getName() == "cir.sanitize_memtag") {
        llvm::GlobalValue::SanitizerMetadata meta;
        if (gv->hasSanitizerMetadata())
          meta = gv->getSanitizerMetadata();
        meta.Memtag = true;
        gv->setSanitizerMetadata(meta);
        op->removeAttr(attribute.getName());
      }
      // Attach !type metadata entries to vtable globals.
      if (attribute.getName() == "cir.vtable.type_metadata") {
        if (auto arrAttr =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          for (mlir::Attribute item : arrAttr) {
            auto pair = mlir::dyn_cast<mlir::ArrayAttr>(item);
            if (!pair || pair.size() < 2)
              continue;
            auto offAttr = mlir::dyn_cast<mlir::IntegerAttr>(pair[0]);
            auto typeIdAttr = mlir::dyn_cast<mlir::StringAttr>(pair[1]);
            if (!offAttr || !typeIdAttr)
              continue;
            llvm::Metadata *md = nullptr;
            if (pair.size() >= 3) {
              auto kindAttr = mlir::dyn_cast<mlir::StringAttr>(pair[2]);
              if (kindAttr && kindAttr.getValue() == "hidden") {
                auto &cached =
                    translationCaches()
                        .hiddenTypeIdCache[typeIdAttr.getValue().str()];
                if (!cached)
                  cached = llvm::MDNode::getDistinct(gv->getContext(), {});
                md = cached;
              } else if (kindAttr && kindAttr.getValue() == "crossdso") {
                // Match OGCG CodeGenModule::CreateCrossDsoCfiTypeId: the
                // numeric cross-DSO CFI id is the MD5 hash of the mangled type
                // name. Vtable base-type ids are "_ZTS..." names, so the
                // coarse- grained "_ZTSF..." collapse never applies here.
                uint64_t id = llvm::MD5Hash(typeIdAttr.getValue());
                md = llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                    llvm::Type::getInt64Ty(gv->getContext()), id));
              }
            }
            if (!md)
              md = llvm::MDString::get(gv->getContext(), typeIdAttr.getValue());
            gv->addTypeMetadata(offAttr.getInt(), md);
          }
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.vtable.vcall_visibility") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue()))
          cast<llvm::GlobalObject>(gv)->setVCallVisibilityMetadata(
              static_cast<llvm::GlobalObject::VCallVisibility>(
                  intAttr.getInt()));
        op->removeAttr(attribute.getName());
      }
      // Forward objc_arc_inert attribute to LLVM global (e.g. CFString
      // constants).
      if (attribute.getName() == "cir.objc_arc_inert") {
        gv->addAttribute("objc_arc_inert");
        op->removeAttr(attribute.getName());
      }
      // Match OGCG CodeGenModule::setNonAliasAttributes / CGDecl.cpp handling
      // of #pragma clang section bss/data/rodata/relro on global variables.
      if (attribute.getName() == "cir.pragma_clang_bss_section") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          gv->addAttribute("bss-section", strAttr.getValue());
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.pragma_clang_data_section") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          gv->addAttribute("data-section", strAttr.getValue());
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.pragma_clang_rodata_section") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          auto *gv = cast<llvm::GlobalVariable>(
              moduleTranslation.lookupGlobal(globalOp));
          gv->addAttribute("rodata-section", strAttr.getValue());
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.pragma_clang_relro_section") {
        if (auto strAttr =
                mlir::dyn_cast<mlir::StringAttr>(attribute.getValue())) {
          auto *gv = cast<llvm::GlobalVariable>(
              moduleTranslation.lookupGlobal(globalOp));
          gv->addAttribute("relro-section", strAttr.getValue());
        }
        op->removeAttr(attribute.getName());
      }
      // Per-variable code_model attribute (OGCG CodeGenModule.cpp:5594-5596).
      if (attribute.getName() == "cir.code_model") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          auto *gv = cast<llvm::GlobalVariable>(
              moduleTranslation.lookupGlobal(globalOp));
          gv->setCodeModel(
              static_cast<llvm::CodeModel::Model>(intAttr.getInt()));
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.rtti_vtable_ptrauth") {
        auto *gv = cast<llvm::GlobalVariable>(
            moduleTranslation.lookupGlobal(globalOp));
        auto payload = mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue());
        if (payload && payload.size() == 3) {
          auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[0]);
          auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[1]);
          auto addrDiscAttr = mlir::dyn_cast<mlir::BoolAttr>(payload[2]);
          llvm::Constant *init = gv->getInitializer();
          auto *structTy =
              init ? llvm::dyn_cast<llvm::StructType>(init->getType())
                   : nullptr;
          if (keyAttr && discAttr && addrDiscAttr && init && structTy &&
              init->getNumOperands() != 0) {
            SmallVector<llvm::Constant *, 8> fields;
            fields.reserve(init->getNumOperands());
            for (llvm::Value *operand : init->operands())
              fields.push_back(cast<llvm::Constant>(operand));

            llvm::LLVMContext &ctx = gv->getContext();
            llvm::Constant *storageAddress =
                addrDiscAttr.getValue()
                    ? cast<llvm::Constant>(gv)
                    : llvm::Constant::getNullValue(gv->getType());
            fields[0] = llvm::ConstantPtrAuth::get(
                fields[0],
                llvm::ConstantInt::get(llvm::Type::getInt32Ty(ctx),
                                       keyAttr.getInt()),
                llvm::ConstantInt::get(llvm::Type::getInt64Ty(ctx),
                                       discAttr.getValue().getZExtValue()),
                storageAddress, llvm::Constant::getNullValue(gv->getType()));
            gv->setInitializer(llvm::ConstantStruct::get(structTy, fields));
          }
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.vtable_vfunc_ptrauth") {
        auto *gv = cast<llvm::GlobalVariable>(
            moduleTranslation.lookupGlobal(globalOp));
        auto payload = mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue());
        llvm::Constant *init = gv->getInitializer();
        auto *structTy =
            init ? llvm::dyn_cast<llvm::StructType>(init->getType()) : nullptr;
        if (payload && init && structTy) {
          SmallVector<llvm::Constant *, 8> vtables;
          vtables.reserve(init->getNumOperands());
          for (llvm::Value *operand : init->operands())
            vtables.push_back(cast<llvm::Constant>(operand));

          llvm::LLVMContext &ctx = gv->getContext();
          auto *i32Ty = llvm::Type::getInt32Ty(ctx);
          auto *i64Ty = llvm::Type::getInt64Ty(ctx);
          auto *nullStorage = llvm::Constant::getNullValue(gv->getType());

          for (mlir::Attribute entryAttr : payload) {
            auto entry = mlir::dyn_cast<mlir::ArrayAttr>(entryAttr);
            if (!entry || entry.size() != 5)
              continue;

            auto vtableIndexAttr = mlir::dyn_cast<mlir::IntegerAttr>(entry[0]);
            auto componentIndexAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(entry[1]);
            auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(entry[2]);
            auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(entry[3]);
            auto addrDiscAttr = mlir::dyn_cast<mlir::BoolAttr>(entry[4]);
            if (!vtableIndexAttr || !componentIndexAttr || !keyAttr ||
                !discAttr || !addrDiscAttr)
              continue;

            uint64_t vtableIndex = vtableIndexAttr.getInt();
            uint64_t componentIndex = componentIndexAttr.getInt();
            if (vtableIndex >= vtables.size())
              continue;

            auto *subArray =
                llvm::dyn_cast<llvm::ConstantArray>(vtables[vtableIndex]);
            if (!subArray || componentIndex >= subArray->getNumOperands())
              continue;

            SmallVector<llvm::Constant *, 8> components;
            components.reserve(subArray->getNumOperands());
            for (llvm::Value *operand : subArray->operands())
              components.push_back(cast<llvm::Constant>(operand));

            llvm::Constant *storageAddress = nullStorage;
            if (addrDiscAttr.getValue()) {
              llvm::Constant *indices[] = {
                  llvm::ConstantInt::get(i32Ty, 0),
                  llvm::ConstantInt::get(i32Ty, vtableIndex),
                  llvm::ConstantInt::get(i32Ty, componentIndex)};
              storageAddress = llvm::ConstantExpr::getInBoundsGetElementPtr(
                  structTy, cast<llvm::Constant>(gv), indices);
            }

            components[componentIndex] = llvm::ConstantPtrAuth::get(
                components[componentIndex],
                llvm::ConstantInt::get(i32Ty, keyAttr.getInt()),
                llvm::ConstantInt::get(i64Ty,
                                       discAttr.getValue().getZExtValue()),
                storageAddress, nullStorage);
            vtables[vtableIndex] =
                llvm::ConstantArray::get(subArray->getType(), components);
          }

          gv->setInitializer(llvm::ConstantStruct::get(structTy, vtables));
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.vtt_ptrauth") {
        auto *gv = cast<llvm::GlobalVariable>(
            moduleTranslation.lookupGlobal(globalOp));
        auto payload = mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue());
        llvm::Constant *init = gv->getInitializer();
        auto *arrayTy =
            init ? llvm::dyn_cast<llvm::ArrayType>(init->getType()) : nullptr;
        if (payload && payload.size() == 3 && init && arrayTy) {
          auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[0]);
          auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(payload[1]);
          auto addrDiscAttr = mlir::dyn_cast<mlir::BoolAttr>(payload[2]);
          if (keyAttr && discAttr && addrDiscAttr) {
            SmallVector<llvm::Constant *, 8> elements;
            elements.reserve(init->getNumOperands());
            for (llvm::Value *operand : init->operands())
              elements.push_back(cast<llvm::Constant>(operand));

            llvm::LLVMContext &ctx = gv->getContext();
            auto *i32Ty = llvm::Type::getInt32Ty(ctx);
            auto *i64Ty = llvm::Type::getInt64Ty(ctx);
            auto *nullStorage = llvm::Constant::getNullValue(gv->getType());
            for (unsigned i = 0; i < elements.size(); ++i) {
              llvm::Constant *storageAddress = nullStorage;
              if (addrDiscAttr.getValue()) {
                llvm::Constant *indices[] = {llvm::ConstantInt::get(i32Ty, 0),
                                             llvm::ConstantInt::get(i32Ty, i)};
                storageAddress = llvm::ConstantExpr::getInBoundsGetElementPtr(
                    arrayTy, cast<llvm::Constant>(gv), indices);
              }

              elements[i] = llvm::ConstantPtrAuth::get(
                  elements[i], llvm::ConstantInt::get(i32Ty, keyAttr.getInt()),
                  llvm::ConstantInt::get(i64Ty,
                                         discAttr.getValue().getZExtValue()),
                  storageAddress, nullStorage);
            }
            gv->setInitializer(llvm::ConstantArray::get(arrayTy, elements));
          }
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.member_func_ptr_ptrauth") {
        auto *gv = cast<llvm::GlobalVariable>(
            moduleTranslation.lookupGlobal(globalOp));
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          llvm::Constant *init = gv->getInitializer();
          if (init) {
            llvm::Constant *rewrittenInit = init;
            for (mlir::Attribute entryAttr : payload) {
              auto entry = mlir::dyn_cast<mlir::ArrayAttr>(entryAttr);
              if (!entry || entry.empty())
                continue;
              auto discAttr =
                  mlir::dyn_cast<mlir::IntegerAttr>(entry[entry.size() - 1]);
              if (!discAttr)
                continue;
              llvm::SmallVector<unsigned, 8> path;
              bool validPath = true;
              for (unsigned i = 0, e = entry.size() - 1; i != e; ++i) {
                mlir::Attribute idxAttr = entry[i];
                auto idx = mlir::dyn_cast<mlir::IntegerAttr>(idxAttr);
                if (!idx) {
                  validPath = false;
                  break;
                }
                path.push_back(static_cast<unsigned>(idx.getInt()));
              }
              if (!validPath)
                continue;
              if (llvm::Constant *updated = applyMemberFunctionPtrPtrauthAtPath(
                      rewrittenInit, path, discAttr.getValue().getZExtValue()))
                rewrittenInit = updated;
            }
            if (rewrittenInit != init)
              gv->setInitializer(rewrittenInit);
          }
        }
        op->removeAttr(attribute.getName());
      }
      if (attribute.getName() == "cir.global_const_ptrauth") {
        auto *gv = cast<llvm::GlobalVariable>(
            moduleTranslation.lookupGlobal(globalOp));
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          llvm::Constant *init = gv->getInitializer();
          if (init) {
            llvm::SmallVector<GlobalConstantPtrAuthFixup, 8> fixups;
            for (mlir::Attribute item : payload) {
              auto arr = mlir::dyn_cast<mlir::ArrayAttr>(item);
              if (!arr || arr.size() != 4)
                continue;
              auto offsetAttr = mlir::dyn_cast<mlir::IntegerAttr>(arr[0]);
              auto keyAttr = mlir::dyn_cast<mlir::IntegerAttr>(arr[1]);
              auto discAttr = mlir::dyn_cast<mlir::IntegerAttr>(arr[2]);
              auto addrDiscAttr = mlir::dyn_cast<mlir::BoolAttr>(arr[3]);
              if (!offsetAttr || !keyAttr || !discAttr || !addrDiscAttr)
                continue;
              fixups.push_back({offsetAttr.getValue().getZExtValue(),
                                static_cast<uint32_t>(keyAttr.getInt()),
                                discAttr.getValue().getZExtValue(),
                                addrDiscAttr.getValue()});
            }
            for (const GlobalConstantPtrAuthFixup &fixup : fixups)
              init = applyGlobalConstantPtrAuthFixup(
                  init, gv, gv->getParent()->getDataLayout(), fixup);
            gv->setInitializer(init);
          }
        }
        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::ThreadlocalAddressOp>(op)) {
      // Forward alignment to the llvm.threadlocal.address intrinsic call.
      // OGCG's IRBuilderBase::CreateThreadLocalAddress reads alignment from
      // the GlobalVariable and adds it as both a param attr and return attr.
      if (attribute.getName() == "cir.tls_align") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          unsigned alignment = intAttr.getInt();
          for (auto *inst : instructions) {
            if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(inst)) {
              auto alignAttr = llvm::Attribute::getWithAlignment(
                  callBase->getContext(), llvm::Align(alignment));
              callBase->addParamAttr(0, alignAttr);
              callBase->addRetAttr(alignAttr);
            }
          }
        }
        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::StoreOp>(op)) {
      if (attribute.getName() == "cir.auto_init") {
        for (auto *inst : instructions) {
          if (auto *storeInst = llvm::dyn_cast<llvm::StoreInst>(inst)) {
            llvm::Metadata *ops[] = {
                llvm::MDString::get(storeInst->getContext(), "auto-init")};
            storeInst->setMetadata(
                llvm::LLVMContext::MD_annotation,
                llvm::MDNode::get(storeInst->getContext(), ops));
          }
        }
        op->removeAttr(attribute.getName());
      } else if (attribute.getName() == "cir.nosanitize") {
        for (auto *inst : instructions) {
          if (auto *storeInst = llvm::dyn_cast<llvm::StoreInst>(inst))
            storeInst->setNoSanitizeMetadata();
        }
        op->removeAttr(attribute.getName());
      } else if (attribute.getName() == "cir.dtor_vptr_reset") {
        // A destructor's reset of a vptr to its own class's vtable group:
        // !dtor_vptr_reset names the class by the type identifier its
        // vtable's !type carries, the same distinct node for a hidden one.
        auto pair = mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue());
        auto key = pair && pair.size() == 2
                       ? mlir::dyn_cast<mlir::StringAttr>(pair[0])
                       : nullptr;
        auto kind = key ? mlir::dyn_cast<mlir::StringAttr>(pair[1]) : nullptr;
        for (auto *inst : instructions) {
          auto *storeInst = llvm::dyn_cast<llvm::StoreInst>(inst);
          if (!storeInst || !kind)
            continue;
          llvm::LLVMContext &ctx = storeInst->getContext();
          llvm::Metadata *typeId;
          if (kind.getValue() == "hidden") {
            auto &cached =
                translationCaches().hiddenTypeIdCache[key.getValue().str()];
            if (!cached)
              cached = llvm::MDNode::getDistinct(ctx, {});
            typeId = cached;
          } else {
            typeId = llvm::MDString::get(ctx, key.getValue());
          }
          storeInst->setMetadata("dtor_vptr_reset",
                                 llvm::MDNode::get(ctx, {typeId}));
        }
        op->removeAttr(attribute.getName());
      }
    } else if (auto loadOp = llvm::dyn_cast<mlir::LLVM::LoadOp>(op)) {
      // Attach load metadata to LLVM loads.
      // These discardable attributes were set during CIR codegen in
      // emitLoadOfReference and forwarded through LowerToLLVM.
      //
      // Collect candidate llvm.load instructions: prefer the captured-scope
      // instructions, but fall back to looking up the result value (this is
      // needed when the LLVM::LoadOp is processed inside an OpenMP-target
      // outliner that doesn't surface its instructions to the capture
      // scope).
      llvm::SmallVector<llvm::LoadInst *, 1> loadInsts;
      loadInsts.reserve(instructions.size());
      for (llvm::Instruction *inst : instructions)
        if (auto *loadInst = llvm::dyn_cast<llvm::LoadInst>(inst))
          loadInsts.push_back(loadInst);
      if (loadInsts.empty()) {
        if (auto *loadInst = llvm::dyn_cast_or_null<llvm::LoadInst>(
                moduleTranslation.lookupValue(loadOp.getRes())))
          loadInsts.push_back(loadInst);
      }

      if (attribute.getName() == "cir.nonnull") {
        for (llvm::LoadInst *loadInst : loadInsts)
          loadInst->setMetadata(llvm::LLVMContext::MD_nonnull,
                                llvm::MDNode::get(loadInst->getContext(), {}));
        op->removeAttr(attribute.getName());
      } else if (attribute.getName() == "cir.ref_align") {
        if (auto intAttr =
                mlir::dyn_cast<mlir::IntegerAttr>(attribute.getValue())) {
          for (llvm::LoadInst *loadInst : loadInsts) {
            auto &ctx = loadInst->getContext();
            llvm::MDBuilder mdb(ctx);
            loadInst->setMetadata(
                llvm::LLVMContext::MD_align,
                llvm::MDNode::get(
                    ctx,
                    mdb.createConstant(llvm::ConstantInt::get(
                        llvm::IntegerType::get(ctx, 64), intAttr.getInt()))));
          }
          op->removeAttr(attribute.getName());
        }
      } else if (attribute.getName() == "cir.range") {
        if (auto rangeAttr =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          if (rangeAttr.size() == 2) {
            auto minAttr = mlir::dyn_cast<mlir::IntegerAttr>(rangeAttr[0]);
            auto endAttr = mlir::dyn_cast<mlir::IntegerAttr>(rangeAttr[1]);
            if (minAttr && endAttr) {
              for (llvm::LoadInst *loadInst : loadInsts) {
                llvm::MDBuilder mdb(loadInst->getContext());
                loadInst->setMetadata(
                    llvm::LLVMContext::MD_range,
                    mdb.createRange(minAttr.getValue(), endAttr.getValue()));
              }
            }
          }
          op->removeAttr(attribute.getName());
        }
      } else if (attribute.getName() == "cir.noundef_load") {
        for (llvm::LoadInst *loadInst : loadInsts)
          loadInst->setMetadata(llvm::LLVMContext::MD_noundef,
                                llvm::MDNode::get(loadInst->getContext(), {}));
        op->removeAttr(attribute.getName());
      } else if (attribute.getName() == "cir.nosanitize") {
        for (llvm::LoadInst *loadInst : loadInsts)
          loadInst->setNoSanitizeMetadata();
        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::AddressOfOp, mlir::LLVM::PtrToIntOp>(op)) {
      if (attribute.getName() == "cir.no_cfi") {
        if (auto payload =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          auto rewriteNoCFI = [&](mlir::Value valueResult) {
            llvm::Value *mappedValue =
                moduleTranslation.lookupValue(valueResult);
            llvm::Constant *init = llvm::dyn_cast<llvm::Constant>(mappedValue);
            if (!init)
              return;

            llvm::Constant *rewrittenInit = init;
            for (mlir::Attribute entryAttr : payload) {
              auto entry = mlir::dyn_cast<mlir::ArrayAttr>(entryAttr);
              if (!entry)
                continue;
              llvm::SmallVector<unsigned, 8> path;
              bool validPath = true;
              for (mlir::Attribute idxAttr : entry) {
                auto idx = mlir::dyn_cast<mlir::IntegerAttr>(idxAttr);
                if (!idx) {
                  validPath = false;
                  break;
                }
                path.push_back(static_cast<unsigned>(idx.getInt()));
              }
              if (!validPath)
                continue;
              if (llvm::Constant *updated =
                      applyNoCFIAtPath(rewrittenInit, path))
                rewrittenInit = updated;
            }
            if (rewrittenInit != init)
              moduleTranslation.remapValue(valueResult, rewrittenInit);
          };

          if (auto addrOfOp = llvm::dyn_cast<mlir::LLVM::AddressOfOp>(op))
            rewriteNoCFI(addrOfOp.getResult());
          else if (auto ptrToIntOp = llvm::dyn_cast<mlir::LLVM::PtrToIntOp>(op))
            rewriteNoCFI(ptrToIntOp.getRes());
        }
        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::ConstantOp, mlir::LLVM::InsertValueOp>(
                   op)) {
      if (attribute.getName() == "cir.member_func_ptr_ptrauth") {
        auto rewriteMemberFunctionPtrConstant = [&](mlir::Value valueResult) {
          if (auto payload =
                  mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
            llvm::Value *mappedValue =
                moduleTranslation.lookupValue(valueResult);
            llvm::Constant *init = llvm::dyn_cast<llvm::Constant>(mappedValue);
            if (!init)
              return;

            llvm::Constant *rewrittenInit = init;
            for (mlir::Attribute entryAttr : payload) {
              auto entry = mlir::dyn_cast<mlir::ArrayAttr>(entryAttr);
              if (!entry || entry.empty())
                continue;
              auto discAttr =
                  mlir::dyn_cast<mlir::IntegerAttr>(entry[entry.size() - 1]);
              if (!discAttr)
                continue;
              llvm::SmallVector<unsigned, 8> path;
              bool validPath = true;
              for (unsigned i = 0, e = entry.size() - 1; i != e; ++i) {
                mlir::Attribute idxAttr = entry[i];
                auto idx = mlir::dyn_cast<mlir::IntegerAttr>(idxAttr);
                if (!idx) {
                  validPath = false;
                  break;
                }
                path.push_back(static_cast<unsigned>(idx.getInt()));
              }
              if (!validPath)
                continue;
              if (llvm::Constant *updated = applyMemberFunctionPtrPtrauthAtPath(
                      rewrittenInit, path, discAttr.getValue().getZExtValue()))
                rewrittenInit = updated;
            }
            if (rewrittenInit != init)
              moduleTranslation.remapValue(valueResult, rewrittenInit);
          }
        };

        if (auto constOp = llvm::dyn_cast<mlir::LLVM::ConstantOp>(op))
          rewriteMemberFunctionPtrConstant(constOp.getResult());
        else if (auto insertValueOp =
                     llvm::dyn_cast<mlir::LLVM::InsertValueOp>(op))
          rewriteMemberFunctionPtrConstant(insertValueOp.getRes());

        op->removeAttr(attribute.getName());
      } else if (attribute.getName() == "cir.no_cfi") {
        auto rewriteNoCFIConstant = [&](mlir::Value valueResult) {
          if (auto payload =
                  mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
            llvm::Value *mappedValue =
                moduleTranslation.lookupValue(valueResult);
            llvm::Constant *init = llvm::dyn_cast<llvm::Constant>(mappedValue);
            if (!init)
              return;

            llvm::Constant *rewrittenInit = init;
            for (mlir::Attribute entryAttr : payload) {
              auto entry = mlir::dyn_cast<mlir::ArrayAttr>(entryAttr);
              if (!entry)
                continue;
              llvm::SmallVector<unsigned, 8> path;
              bool validPath = true;
              for (mlir::Attribute idxAttr : entry) {
                auto idx = mlir::dyn_cast<mlir::IntegerAttr>(idxAttr);
                if (!idx) {
                  validPath = false;
                  break;
                }
                path.push_back(static_cast<unsigned>(idx.getInt()));
              }
              if (!validPath)
                continue;
              if (llvm::Constant *updated =
                      applyNoCFIAtPath(rewrittenInit, path))
                rewrittenInit = updated;
            }
            if (rewrittenInit != init)
              moduleTranslation.remapValue(valueResult, rewrittenInit);
          }
        };

        if (auto constOp = llvm::dyn_cast<mlir::LLVM::ConstantOp>(op))
          rewriteNoCFIConstant(constOp.getResult());
        else if (auto insertValueOp =
                     llvm::dyn_cast<mlir::LLVM::InsertValueOp>(op))
          rewriteNoCFIConstant(insertValueOp.getRes());

        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::GEPOp>(op)) {
      if (attribute.getName() == "cir.nosanitize") {
        for (auto *inst : instructions) {
          if (auto *gepInst = llvm::dyn_cast<llvm::GetElementPtrInst>(inst))
            gepInst->setNoSanitizeMetadata();
        }
        op->removeAttr(attribute.getName());
      }
    } else if (llvm::isa<mlir::LLVM::MemcpyOp, mlir::LLVM::MemmoveOp,
                         mlir::LLVM::MemcpyInlineOp, mlir::LLVM::MemsetOp,
                         mlir::LLVM::MemsetInlineOp>(op)) {
      if (attribute.getName() == "cir.auto_init") {
        for (auto *inst : instructions) {
          if (auto *instr = llvm::dyn_cast<llvm::Instruction>(inst)) {
            llvm::Metadata *ops[] = {
                llvm::MDString::get(instr->getContext(), "auto-init")};
            instr->setMetadata(llvm::LLVMContext::MD_annotation,
                               llvm::MDNode::get(instr->getContext(), ops));
          }
        }
        op->removeAttr(attribute.getName());
      } else if (attribute.getName() == "cir.nosanitize") {
        for (auto *inst : instructions) {
          if (auto *instr = llvm::dyn_cast<llvm::Instruction>(inst))
            instr->setNoSanitizeMetadata();
        }
        op->removeAttr(attribute.getName());
      }
      // Forward !tbaa.struct metadata for aggregate memcpy/memmove operations.
      else if (attribute.getName() == "cir.tbaa_struct") {
        if (auto tbaaStruct =
                mlir::dyn_cast<mlir::ArrayAttr>(attribute.getValue())) {
          llvm::SmallVector<llvm::Metadata *, 12> mdOps;
          auto *i64Ty =
              llvm::Type::getInt64Ty(moduleTranslation.getLLVMContext());

          auto appendTriple = [&](mlir::ArrayAttr triple) {
            if (triple.size() != 3)
              return;
            auto off = mlir::dyn_cast<mlir::IntegerAttr>(triple[0]);
            auto size = mlir::dyn_cast<mlir::IntegerAttr>(triple[1]);
            auto tag = mlir::dyn_cast<mlir::LLVM::TBAATagAttr>(triple[2]);
            if (!off || !size || !tag)
              return;
            if (auto *tagNode = getOrCreateTBAATagMetadataNode(
                    tag, moduleTranslation.getLLVMContext())) {
              mdOps.push_back(llvm::ConstantAsMetadata::get(
                  llvm::ConstantInt::get(i64Ty, off.getInt())));
              mdOps.push_back(llvm::ConstantAsMetadata::get(
                  llvm::ConstantInt::get(i64Ty, size.getInt())));
              mdOps.push_back(tagNode);
            }
          };

          // Support either a list of triples or a flat [off, size, tag] tuple.
          if (!tbaaStruct.empty() &&
              mlir::isa<mlir::ArrayAttr>(tbaaStruct[0])) {
            for (mlir::Attribute elt : tbaaStruct)
              if (auto triple = mlir::dyn_cast<mlir::ArrayAttr>(elt))
                appendTriple(triple);
          } else if (tbaaStruct.size() == 3) {
            appendTriple(tbaaStruct);
          }

          if (!mdOps.empty()) {
            auto *node =
                llvm::MDNode::get(moduleTranslation.getLLVMContext(), mdOps);
            for (auto *inst : instructions) {
              if (auto *instr = llvm::dyn_cast<llvm::Instruction>(inst))
                instr->setMetadata(llvm::LLVMContext::MD_tbaa_struct, node);
            }
          }
        }
        op->removeAttr(attribute.getName());
      }
    } else if ((attribute.getName() == "cir.fp_exception" ||
                attribute.getName() == "cir.rounding_mode") &&
               op->hasAttr("cir.fp_exception")) {
      return amendFPConstraintAttrs(op, instructions, moduleTranslation);
    } else if (llvm::isa<mlir::LLVM::AllocaOp>(op) &&
               attribute.getName() == "cir.swifterror") {
      // Set the swifterror attribute on the LLVM AllocaInst. MLIR's LLVM
      // dialect AllocaOp doesn't have a built-in swifterror attribute, so
      // we carry it as a discardable CIR attribute and apply it here during
      // MLIR-to-LLVM-IR translation.
      for (auto *inst : instructions) {
        if (auto *allocaInst = llvm::dyn_cast<llvm::AllocaInst>(inst))
          allocaInst->setSwiftError(true);
      }
      op->removeAttr(attribute.getName());
    } else if (llvm::isa<mlir::LLVM::AllocaOp>(op) &&
               attribute.getName() == "cir.coro_outside_frame") {
      for (auto *inst : instructions) {
        if (auto *allocaInst = llvm::dyn_cast<llvm::AllocaInst>(inst))
          allocaInst->setMetadata(
              llvm::LLVMContext::MD_coro_outside_frame,
              llvm::MDNode::get(allocaInst->getContext(), {}));
      }
      op->removeAttr(attribute.getName());
    } else if (attribute.getName() == "cir.x_volatile" ||
               attribute.getName() == "cir.v_volatile") {
      // CIR-private volatile flags for `omp.atomic.read` / `omp.atomic.write`.
      // The shared OpenMP-to-LLVM translation emits non-volatile atomic
      // load/store inside a successor basic block reached via a branch from
      // the captured-instruction scope, so we walk that successor block to
      // find the atomic op. `cir.x_volatile` applies to the load-from-x in
      // atomic.read or the store-to-x in atomic.write; `cir.v_volatile`
      // applies to the store-to-v in atomic.read.
      bool isXVolatile = attribute.getName() == "cir.x_volatile";
      bool isAtomicWrite = llvm::isa<mlir::omp::AtomicWriteOp>(op);
      auto applyVolatile = [&](llvm::Instruction *inst) {
        // omp.atomic.read => atomic LoadInst (x) + plain StoreInst (v).
        // omp.atomic.write => atomic StoreInst (x).
        if (auto *load = llvm::dyn_cast<llvm::LoadInst>(inst)) {
          if (load->isAtomic() && isXVolatile && !isAtomicWrite)
            load->setVolatile(true);
        } else if (auto *store = llvm::dyn_cast<llvm::StoreInst>(inst)) {
          if (isAtomicWrite) {
            if (isXVolatile && store->isAtomic())
              store->setVolatile(true);
          } else if (!isXVolatile && !store->isAtomic()) {
            store->setVolatile(true);
          }
        }
      };
      for (auto *inst : instructions) {
        applyVolatile(inst);
        // The captured scope often only contains the branch into the block
        // holding the atomic load/store; follow the branch's successor block
        // and walk it for atomic ops.
        if (auto *br = llvm::dyn_cast<llvm::BranchInst>(inst)) {
          if (br->isUnconditional()) {
            for (llvm::Instruction &succInst : *br->getSuccessor(0))
              applyVolatile(&succInst);
          }
        }
      }
      op->removeAttr(attribute.getName());
    } else if (llvm::isa<mlir::omp::ParallelOp>(op) &&
               (attribute.getName() == "cir.instrprof_func_name" ||
                attribute.getName() == "cir.instrprof_func_linkage")) {
      // OpenMP-parallel PGO instrprof rewrite. CIR codegen emits
      // `__cir_instrprof_increment` stub calls inside the parallel-region
      // body and tags the omp.parallel op with `cir.instrprof_func_name` +
      // `cir.instrprof_func_linkage`. The translation captures the
      // parallel-region body's instructions in our scope, including the
      // stub calls; we rewrite them to `llvm.instrprof.increment` here.
      //
      // We must NOT walk the captured-instruction list (`instructions`):
      // translating a nested omp.wsloop runs `createReductionsAndCleanup`,
      // which `eraseFromParent()`s reduction-cleanup instructions that are
      // still present in the captured list, leaving dangling pointers
      // (heap-use-after-free). Additionally, OpenMP outlines the parallel
      // region into a separate function, relocating the stub calls away from
      // the captured scope entirely. Instead, we locate the live stub calls
      // robustly via the never-stale use-list of the
      // `__cir_instrprof_increment` declaration.
      //
      // Linkage is read once via `cir.instrprof_func_name`; the linkage
      // attribute itself is dropped without further work to avoid handling
      // it twice.
      if (attribute.getName() == "cir.instrprof_func_linkage") {
        op->removeAttr(attribute.getName());
        return mlir::success();
      }
      auto strAttr = mlir::dyn_cast<mlir::StringAttr>(attribute.getValue());
      if (!strAttr) {
        op->removeAttr(attribute.getName());
        return mlir::success();
      }
      auto linkage = llvm::GlobalValue::InternalLinkage;
      if (auto linkageAttr = op->getAttrOfType<mlir::IntegerAttr>(
              "cir.instrprof_func_linkage"))
        linkage =
            static_cast<llvm::GlobalValue::LinkageTypes>(linkageAttr.getInt());
      llvm::Module *mod = moduleTranslation.getLLVMModule();
      // Rewrite both the plain (+1) and stepped instrprof stubs to their
      // respective intrinsics.
      const std::pair<llvm::StringRef, llvm::Intrinsic::ID> stubs[] = {
          {"__cir_instrprof_increment", llvm::Intrinsic::instrprof_increment},
          {"__cir_instrprof_increment_step",
           llvm::Intrinsic::instrprof_increment_step}};
      for (auto [stubSym, intrinsicID] : stubs) {
        llvm::Function *stubFn = mod->getFunction(stubSym);
        if (!stubFn)
          continue;
        auto varName = llvm::getPGOFuncNameVarName(strAttr.getValue(), linkage);
        auto *funcNameVar = mod->getNamedGlobal(varName);
        if (!funcNameVar)
          funcNameVar =
              llvm::createPGOFuncNameVar(*mod, linkage, strAttr.getValue());
        auto *instrprofFn =
            llvm::Intrinsic::getOrInsertDeclaration(mod, intrinsicID);
        auto *normalizedPtr =
            llvm::ConstantExpr::getPointerBitCastOrAddrSpaceCast(
                funcNameVar, llvm::PointerType::get(mod->getContext(), 0));
        // Snapshot users first; setCalledFunction mutates the use-list.
        llvm::SmallVector<llvm::CallBase *, 4> stubCalls;
        for (llvm::User *user : stubFn->users())
          if (auto *callBase = llvm::dyn_cast<llvm::CallBase>(user))
            if (callBase->getCalledFunction() == stubFn)
              stubCalls.push_back(callBase);
        // Note: we deliberately do NOT call createPGOFuncNameMetadata here.
        // The OpenMP outlining hook attachPGOFuncNameMetadataIfMissing()
        // (run during OpenMPIRBuilder::finalize) scans each outlined function
        // for llvm.instrprof.increment calls and attaches the correct
        // !PGOFuncName from the FuncNameVar initializer, matching the classic
        // (non-CIR) code path. Setting it here on the call's current parent
        // function risks mis-tagging the wrong function.
        for (llvm::CallBase *callBase : stubCalls) {
          callBase->setCalledFunction(instrprofFn);
          callBase->setArgOperand(0, normalizedPtr);
        }
      }
      op->removeAttr(attribute.getName());
      op->removeAttr("cir.instrprof_func_linkage");
    }
    return mlir::success();
  }

private:
  /// Convert a cir.asm.goto op directly to an LLVM IR callbr instruction.
  /// This bypasses the MLIR LLVM dialect because it has no callbr equivalent.
  mlir::LogicalResult convertInlineAsmGotoOp(
      cir::InlineAsmGotoOp op, llvm::IRBuilderBase &builder,
      mlir::LLVM::ModuleTranslation &moduleTranslation) const {
    StringRef llvmAttrName = mlir::LLVM::InlineAsmOp::getElementTypeAttrName();

    // Collect operand values.
    SmallVector<llvm::Value *> args;
    for (auto operandRange : op.getAsmOperands())
      for (mlir::Value operand : operandRange)
        args.push_back(moduleTranslation.lookupValue(operand));

    // Build the LLVM function type for the inline asm.
    SmallVector<llvm::Type *> argTypes;
    for (auto *arg : args)
      argTypes.push_back(arg->getType());

    // Determine result type: void if no outputs, or the converted result type.
    llvm::Type *resultTy;
    if (op.getRes())
      resultTy = moduleTranslation.convertType(op.getRes().getType());
    else
      resultTy = llvm::Type::getVoidTy(moduleTranslation.getLLVMContext());

    llvm::FunctionType *funcTy =
        llvm::FunctionType::get(resultTy, argTypes, false);

    // Determine asm dialect.
    bool isATT = op.getAsmFlavor() == cir::AsmFlavor::x86_att;
    llvm::InlineAsm::AsmDialect asmDialect =
        isATT ? llvm::InlineAsm::AD_ATT : llvm::InlineAsm::AD_Intel;

    // Create the InlineAsm object.
    llvm::InlineAsm *ia = llvm::InlineAsm::get(
        funcTy, op.getAsmString().str(), op.getConstraints().str(),
        op.getSideEffects(), /*isAlignStack=*/false, asmDialect);

    // Get successor blocks. The lowering forwarded any values they take.
    assert(op.getTargets().size() >= 2 &&
           "asm.goto must have fallthrough + at least one label");
    if (!op.getDestOperands().empty() &&
        llvm::any_of(op.getDestOperands(),
                     [](mlir::ValueRange range) { return !range.empty(); }))
      return op.emitError("asm goto passes values to its targets");
    llvm::BasicBlock *fallthroughBB =
        moduleTranslation.lookupBlock(op.getTargets()[0]);

    SmallVector<llvm::BasicBlock *, 4> indirectDests;
    for (unsigned i = 1; i < op.getTargets().size(); ++i)
      indirectDests.push_back(
          moduleTranslation.lookupBlock(op.getTargets()[i]));

    // Emit callbr.
    llvm::CallBrInst *cbr =
        builder.CreateCallBr(ia, fallthroughBB, indirectDests, args);
    moduleTranslation.mapBranch(op, cbr);

    for (auto [argNo, operandAttr] : llvm::enumerate(op.getOperandAttrs())) {
      auto dictAttr = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(operandAttr);
      if (!dictAttr)
        continue;

      auto typeAttr =
          mlir::dyn_cast_or_null<mlir::TypeAttr>(dictAttr.get(llvmAttrName));
      if (!typeAttr)
        continue;

      cbr->addParamAttr(
          argNo,
          llvm::Attribute::get(
              moduleTranslation.getLLVMContext(), llvm::Attribute::ElementType,
              moduleTranslation.convertType(typeAttr.getValue())));
    }

    // Asm goto is always nounwind (OGCG UpdateAsmCallInst CGStmt.cpp:2654-2655
    // passes HasUnwindClobber=false for the goto path).
    cbr->addFnAttr(llvm::Attribute::NoUnwind);
    if (op->hasAttr("cir.asm_readnone"))
      cbr->setDoesNotAccessMemory();
    else if (op->hasAttr("cir.asm_readonly"))
      cbr->setOnlyReadsMemory();
    // Forward nomerge from [[clang::nomerge]] statement attribute.
    if (op->hasAttr("cir.nomerge"))
      cbr->addFnAttr(llvm::Attribute::NoMerge);
    // Forward convergent for CUDA/OpenCL modes.
    if (op->hasAttr(cir::ConvergentAttr::getMnemonic()))
      cbr->addFnAttr(llvm::Attribute::Convergent);
    if (auto locs = op->getAttrOfType<mlir::ArrayAttr>("cir.asm_srcloc"))
      if (llvm::MDNode *srcloc =
              getAsmSrcLocMD(locs, moduleTranslation.getLLVMContext()))
        cbr->setMetadata("srcloc", srcloc);

    // Map the CIR result to the callbr value.
    if (op.getRes())
      moduleTranslation.mapValue(op.getRes(), cbr);

    // If the asm goto has register outputs, create split blocks for indirect
    // destinations to replicate the output stores. This matches OGCG's
    // split-block pattern — callbr results must be used in blocks dominated
    // by the destination, so we create a synthetic block for each indirect
    // destination that stores the output values before branching to the real
    // label block.
    if (op.getRes()) {
      // Find the output store destinations by walking the CIR uses of the
      // asm.goto result in the fallthrough block.
      SmallVector<AsmGotoOutputStoreInfo> outputStores;
      findAsmGotoOutputStores(op, moduleTranslation, outputStores);

      for (unsigned i = 0, e = indirectDests.size(); i < e; ++i) {
        llvm::BasicBlock *origDest = indirectDests[i];
        llvm::BasicBlock *splitBB = llvm::BasicBlock::Create(
            moduleTranslation.getLLVMContext(), origDest->getName() + ".split",
            fallthroughBB->getParent(), origDest);

        llvm::IRBuilder<> splitBuilder(splitBB);

        // Emit stores in the split block for each register output.
        emitSplitBlockStores(splitBuilder, cbr, outputStores);

        splitBuilder.CreateBr(origDest);

        // Update callbr to point to the split block instead.
        cbr->setIndirectDest(i, splitBB);
      }
    }

    return mlir::success();
  }

  enum class AsmGotoOutputTransformKind {
    Bitcast,
    SExt,
    ZExt,
    Trunc,
    IntToPtr,
    PtrToInt,
    FPTrunc,
    FPExt,
  };

  struct AsmGotoOutputTransform {
    AsmGotoOutputTransformKind kind;
    llvm::Type *type = nullptr;
  };

  struct AsmGotoOutputStoreInfo {
    llvm::Value *addr = nullptr;
    SmallVector<AsmGotoOutputTransform, 2> transforms;
  };

  bool
  getAsmGotoOutputTransform(mlir::Operation *user, mlir::Value source,
                            mlir::LLVM::ModuleTranslation &moduleTranslation,
                            AsmGotoOutputTransform &transform) const {
    if (user->getNumOperands() != 1 || user->getOperand(0) != source ||
        user->getNumResults() != 1)
      return false;

    llvm::Type *resultTy =
        moduleTranslation.convertType(user->getResult(0).getType());
    if (llvm::isa<mlir::LLVM::BitcastOp>(user))
      transform = {AsmGotoOutputTransformKind::Bitcast, resultTy};
    else if (llvm::isa<mlir::LLVM::SExtOp>(user))
      transform = {AsmGotoOutputTransformKind::SExt, resultTy};
    else if (llvm::isa<mlir::LLVM::ZExtOp>(user))
      transform = {AsmGotoOutputTransformKind::ZExt, resultTy};
    else if (llvm::isa<mlir::LLVM::TruncOp>(user))
      transform = {AsmGotoOutputTransformKind::Trunc, resultTy};
    else if (llvm::isa<mlir::LLVM::IntToPtrOp>(user))
      transform = {AsmGotoOutputTransformKind::IntToPtr, resultTy};
    else if (llvm::isa<mlir::LLVM::PtrToIntOp>(user))
      transform = {AsmGotoOutputTransformKind::PtrToInt, resultTy};
    else if (llvm::isa<mlir::LLVM::FPTruncOp>(user))
      transform = {AsmGotoOutputTransformKind::FPTrunc, resultTy};
    else if (llvm::isa<mlir::LLVM::FPExtOp>(user))
      transform = {AsmGotoOutputTransformKind::FPExt, resultTy};
    else
      return false;

    return true;
  }

  bool findAsmGotoOutputStore(mlir::Value source,
                              mlir::LLVM::ModuleTranslation &moduleTranslation,
                              AsmGotoOutputStoreInfo &outputStore) const {
    for (mlir::Operation *user : source.getUsers()) {
      if (auto storeOp = mlir::dyn_cast<mlir::LLVM::StoreOp>(user)) {
        if (storeOp.getValue() != source)
          continue;
        outputStore.addr = moduleTranslation.lookupValue(storeOp.getAddr());
        return true;
      }

      AsmGotoOutputTransform transform;
      if (!getAsmGotoOutputTransform(user, source, moduleTranslation,
                                     transform))
        continue;

      outputStore.transforms.push_back(transform);
      if (findAsmGotoOutputStore(user->getResult(0), moduleTranslation,
                                 outputStore))
        return true;
      outputStore.transforms.pop_back();
    }

    return false;
  }

  /// Find the output store destinations for an asm.goto with register outputs.
  /// After CIR-to-LLVM dialect lowering, the stores in the fallthrough block
  /// are LLVM dialect stores (not CIR stores). Walk the uses of the asm.goto
  /// result to find the final destination alloca plus any cast/truncation chain
  /// between the asm result and the eventual store.
  void findAsmGotoOutputStores(
      cir::InlineAsmGotoOp op, mlir::LLVM::ModuleTranslation &moduleTranslation,
      SmallVectorImpl<AsmGotoOutputStoreInfo> &outputStores) const {
    mlir::Value res = op.getRes();
    if (!res)
      return;

    llvm::Type *resultTy = moduleTranslation.convertType(res.getType());

    // For single output: trace the final store from the result through any
    // intervening unary cast ops (e.g. trunc from widened tied outputs).
    if (!resultTy->isStructTy()) {
      outputStores.resize(1);
      findAsmGotoOutputStore(res, moduleTranslation, outputStores[0]);
      return;
    }

    // For multiple outputs: CIR stores the struct result to a temp alloca,
    // then extracts individual fields via GEP+load and stores them to the
    // actual output allocas. Trace through that chain to find each output
    // alloca and any value-shaping casts so split blocks can replay the same
    // extractvalue/cast/store sequence directly from the callbr result.
    auto *structTy = llvm::cast<llvm::StructType>(resultTy);
    unsigned numOutputs = structTy->getNumElements();
    outputStores.resize(numOutputs);

    // Step 1: Find the store of the struct result to the temp alloca.
    mlir::Value tempAllocaAddr;
    for (mlir::Operation *user : res.getUsers()) {
      if (auto storeOp = mlir::dyn_cast<mlir::LLVM::StoreOp>(user)) {
        if (storeOp.getValue() == res) {
          tempAllocaAddr = storeOp.getAddr();
          break;
        }
      }
    }
    if (!tempAllocaAddr)
      return;

    // Step 2: Find GEP(temp_alloca, 0, i) → load → store(val, output_alloca).
    // With -cir-lower-fold-zero-offsets, field 0 is a load of the temp alloca
    // itself.
    for (mlir::Operation *user : tempAllocaAddr.getUsers()) {
      if (auto loadOp = mlir::dyn_cast<mlir::LLVM::LoadOp>(user)) {
        if (loadOp.getAddr() == tempAllocaAddr && numOutputs > 0 &&
            moduleTranslation.convertType(loadOp.getType()) ==
                structTy->getElementType(0))
          findAsmGotoOutputStore(loadOp.getResult(), moduleTranslation,
                                 outputStores[0]);
        continue;
      }
      auto gepOp = mlir::dyn_cast<mlir::LLVM::GEPOp>(user);
      if (!gepOp)
        continue;

      // Expect: getelementptr {struct}, ptr %temp, 0, <field_idx>
      auto rawIndices = gepOp.getRawConstantIndices();
      if (rawIndices.size() != 2 || rawIndices[0] != 0)
        continue;
      int32_t fieldIdx = rawIndices[1];
      if (fieldIdx < 0 || static_cast<unsigned>(fieldIdx) >= numOutputs)
        continue;

      // Find load from GEP result.
      for (mlir::Operation *gepUser : gepOp.getResult().getUsers()) {
        auto loadOp = mlir::dyn_cast<mlir::LLVM::LoadOp>(gepUser);
        if (!loadOp)
          continue;
        findAsmGotoOutputStore(loadOp.getResult(), moduleTranslation,
                               outputStores[fieldIdx]);
      }
    }
  }

  llvm::Value *applyAsmGotoOutputTransforms(
      llvm::IRBuilder<> &splitBuilder, llvm::Value *value,
      ArrayRef<AsmGotoOutputTransform> transforms) const {
    for (const AsmGotoOutputTransform &transform : transforms) {
      switch (transform.kind) {
      case AsmGotoOutputTransformKind::Bitcast:
        value = splitBuilder.CreateBitCast(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::SExt:
        value = splitBuilder.CreateSExt(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::ZExt:
        value = splitBuilder.CreateZExt(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::Trunc:
        value = splitBuilder.CreateTrunc(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::IntToPtr:
        value = splitBuilder.CreateIntToPtr(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::PtrToInt:
        value = splitBuilder.CreatePtrToInt(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::FPTrunc:
        value = splitBuilder.CreateFPTrunc(value, transform.type);
        break;
      case AsmGotoOutputTransformKind::FPExt:
        value = splitBuilder.CreateFPExt(value, transform.type);
        break;
      }
    }
    return value;
  }

  /// Emit stores in a split block for each register output.
  void
  emitSplitBlockStores(llvm::IRBuilder<> &splitBuilder, llvm::CallBrInst *cbr,
                       ArrayRef<AsmGotoOutputStoreInfo> outputStores) const {
    for (unsigned j = 0, numOuts = outputStores.size(); j < numOuts; ++j) {
      if (!outputStores[j].addr)
        continue;

      llvm::Value *value =
          outputStores.size() == 1
              ? static_cast<llvm::Value *>(cbr)
              : splitBuilder.CreateExtractValue(cbr, j, "asmresult");
      value = applyAsmGotoOutputTransforms(splitBuilder, value,
                                           outputStores[j].transforms);
      splitBuilder.CreateStore(value, outputStores[j].addr);
    }
  }

  void emitOpenCLKernelMetadata(
      cir::OpenCLKernelMetadataAttr clKernelMetadata, llvm::Function *llvmFunc,
      mlir::LLVM::ModuleTranslation &moduleTranslation) const {
    auto &vmCtx = moduleTranslation.getLLVMContext();

    auto lowerArrayAttr = [&](mlir::ArrayAttr arrayAttr) {
      llvm::SmallVector<llvm::Metadata *, 3> attrMDArgs;
      for (mlir::Attribute attr : arrayAttr) {
        int64_t value = mlir::cast<mlir::IntegerAttr>(attr).getInt();
        attrMDArgs.push_back(
            llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
                llvm::IntegerType::get(vmCtx, 32), llvm::APInt(32, value))));
      }
      return llvm::MDNode::get(vmCtx, attrMDArgs);
    };

    if (auto workGroupSizeHint = clKernelMetadata.getWorkGroupSizeHint()) {
      llvmFunc->setMetadata("work_group_size_hint",
                            lowerArrayAttr(workGroupSizeHint));
    }

    if (auto reqdWorkGroupSize = clKernelMetadata.getReqdWorkGroupSize()) {
      llvmFunc->setMetadata("reqd_work_group_size",
                            lowerArrayAttr(reqdWorkGroupSize));
    }

    if (auto vecTypeHint = clKernelMetadata.getVecTypeHint()) {
      auto hintQTy = vecTypeHint.getValue();
      bool isSignedInteger = *clKernelMetadata.getVecTypeHintSignedness();
      llvm::Metadata *attrMDArgs[] = {
          llvm::ConstantAsMetadata::get(
              llvm::PoisonValue::get(moduleTranslation.convertType(hintQTy))),
          llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
              llvm::IntegerType::get(vmCtx, 32),
              llvm::APInt(32, (uint64_t)(isSignedInteger ? 1 : 0))))};
      llvmFunc->setMetadata("vec_type_hint",
                            llvm::MDNode::get(vmCtx, attrMDArgs));
    }

    if (auto intelReqdSubgroupSize =
            clKernelMetadata.getIntelReqdSubGroupSize()) {
      int64_t reqdSubgroupSize = intelReqdSubgroupSize.getInt();
      llvm::Metadata *attrMDArgs[] = {
          llvm::ConstantAsMetadata::get(
              llvm::ConstantInt::get(llvm::IntegerType::get(vmCtx, 32),
                                     llvm::APInt(32, reqdSubgroupSize))),
      };
      llvmFunc->setMetadata("intel_reqd_sub_group_size",
                            llvm::MDNode::get(vmCtx, attrMDArgs));
    }
  }

  void emitOpenCLKernelArgMetadata(
      cir::OpenCLKernelArgMetadataAttr clArgMetadata, llvm::Function *llvmFunc,
      mlir::LLVM::ModuleTranslation &moduleTranslation) const {
    auto &vmCtx = moduleTranslation.getLLVMContext();

    // MDNode for the kernel argument address space qualifiers.
    SmallVector<llvm::Metadata *, 8> addressQuals;

    // MDNode for the kernel argument access qualifiers (images only).
    SmallVector<llvm::Metadata *, 8> accessQuals;

    // MDNode for the kernel argument type names.
    SmallVector<llvm::Metadata *, 8> argTypeNames;

    // MDNode for the kernel argument base type names.
    SmallVector<llvm::Metadata *, 8> argBaseTypeNames;

    // MDNode for the kernel argument type qualifiers.
    SmallVector<llvm::Metadata *, 8> argTypeQuals;

    // MDNode for the kernel argument names.
    SmallVector<llvm::Metadata *, 8> argNames;

    auto lowerStringAttr = [&](mlir::Attribute strAttr) {
      return llvm::MDString::get(
          vmCtx, mlir::cast<mlir::StringAttr>(strAttr).getValue());
    };

    bool shouldEmitArgName = !!clArgMetadata.getName();

    auto addressSpaceValues =
        clArgMetadata.getAddrSpace().getAsValueRange<mlir::IntegerAttr>();

    for (auto &&[i, addrSpace] : llvm::enumerate(addressSpaceValues)) {
      // Address space qualifier.
      addressQuals.push_back(
          llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(
              llvm::IntegerType::get(vmCtx, 32), addrSpace)));

      // Access qualifier.
      accessQuals.push_back(lowerStringAttr(clArgMetadata.getAccessQual()[i]));

      // Type name.
      argTypeNames.push_back(lowerStringAttr(clArgMetadata.getType()[i]));

      // Base type name.
      argBaseTypeNames.push_back(
          lowerStringAttr(clArgMetadata.getBaseType()[i]));

      // Type qualifier.
      argTypeQuals.push_back(lowerStringAttr(clArgMetadata.getTypeQual()[i]));

      // Argument name.
      if (shouldEmitArgName)
        argNames.push_back(lowerStringAttr(clArgMetadata.getName()[i]));
    }

    llvmFunc->setMetadata("kernel_arg_addr_space",
                          llvm::MDNode::get(vmCtx, addressQuals));
    llvmFunc->setMetadata("kernel_arg_access_qual",
                          llvm::MDNode::get(vmCtx, accessQuals));
    llvmFunc->setMetadata("kernel_arg_type",
                          llvm::MDNode::get(vmCtx, argTypeNames));
    llvmFunc->setMetadata("kernel_arg_base_type",
                          llvm::MDNode::get(vmCtx, argBaseTypeNames));
    llvmFunc->setMetadata("kernel_arg_type_qual",
                          llvm::MDNode::get(vmCtx, argTypeQuals));
    if (shouldEmitArgName)
      llvmFunc->setMetadata("kernel_arg_name",
                            llvm::MDNode::get(vmCtx, argNames));
  }

  static llvm::UWTableKind convertUWTableKind(cir::UWTableKind kind) {
    switch (kind) {
    case cir::UWTableKind::None:
      return llvm::UWTableKind::None;
    case cir::UWTableKind::Sync:
      return llvm::UWTableKind::Sync;
    case cir::UWTableKind::Async:
      return llvm::UWTableKind::Async;
    }
    llvm_unreachable("unknown UWTableKind");
  }
};

void registerCIRDialectTranslation(mlir::DialectRegistry &registry) {
  registry.insert<cir::CIRDialect, mlir::omp::OpenMPDialect>();
  cir::omp::registerOpenMPExtensions(registry);
  registry.addExtension(+[](mlir::MLIRContext *ctx, cir::CIRDialect *dialect) {
    dialect->addInterfaces<CIRDialectLLVMIRTranslationInterface>();
  });
  mlir::registerOpenMPDialectTranslation(registry);
}

} // namespace direct
} // namespace cir

namespace mlir {
void registerCIRDialectTranslation(mlir::MLIRContext &context) {
  mlir::DialectRegistry registry;
  cir::direct::registerCIRDialectTranslation(registry);
  context.appendDialectRegistry(registry);
}
} // namespace mlir
