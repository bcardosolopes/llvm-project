//===- DebugImporter.cpp - LLVM to MLIR Debug conversion ------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "DebugImporter.h"
#include "mlir/Dialect/LLVMIR/LLVMAttrs.h"
#include "mlir/IR/Attributes.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Location.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SetOperations.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Metadata.h"

using namespace mlir;
using namespace mlir::LLVM;
using namespace mlir::LLVM::detail;

namespace {
constexpr StringLiteral kDILocationAtomGroupKey = "llvm.di_atom_group";
constexpr StringLiteral kDILocationAtomRankKey = "llvm.di_atom_rank";

static DictionaryAttr getSourceAtomMetadataAttr(MLIRContext *context,
                                                uint64_t atomGroup,
                                                uint8_t atomRank) {
  if (!atomGroup && !atomRank)
    return {};

  Builder builder(context);
  NamedAttrList attrs;
  if (atomGroup) {
    attrs.append(kDILocationAtomGroupKey,
                 builder.getI64IntegerAttr(static_cast<int64_t>(atomGroup)));
  }
  if (atomRank) {
    attrs.append(kDILocationAtomRankKey,
                 builder.getIntegerAttr(builder.getIntegerType(8), atomRank));
  }
  return builder.getDictionaryAttr(attrs);
}
} // namespace

DebugImporter::DebugImporter(
    ModuleOp mlirModule,
    std::function<StringRef(llvm::GlobalValue *)> getSymbolName,
    bool dropDICompositeTypeElements, bool flatCompositeTypes,
    bool compactLocations, bool passImport)
    : cache([&](llvm::DINode *node) { return createRecSelf(node); }),
      context(mlirModule.getContext()), mlirModule(mlirModule),
      getSymbolName(std::move(getSymbolName)),
      dropDICompositeTypeElements(dropDICompositeTypeElements),
      flatCompositeTypes(flatCompositeTypes),
      compactLocations(compactLocations), passImport(passImport) {}

Location DebugImporter::translateFuncLocation(llvm::Function *func) {
  llvm::DISubprogram *subprogram = func->getSubprogram();
  if (!subprogram)
    return UnknownLoc::get(context);

  // Add a fused location to link the subprogram information. The compact
  // location holds only the subprogram, so that, like the full location, it
  // exports as no location when a transform copies it onto an operation.
  if (compactLocations)
    return FusedLocWith<DISubprogramAttr>::get({UnknownLoc::get(context)},
                                               translate(subprogram), context);
  StringAttr fileName = StringAttr::get(context, subprogram->getFilename());
  return FusedLocWith<DISubprogramAttr>::get(
      {FileLineColLoc::get(fileName, subprogram->getLine(), /*column=*/0)},
      translate(subprogram), context);
}

//===----------------------------------------------------------------------===//
// Attributes
//===----------------------------------------------------------------------===//

DIAssignIDAttr DebugImporter::translate(llvm::DIAssignID *node) {
  if (!node)
    return nullptr;
  // The node holds nothing, so the cache is the whole job: a store and the
  // `#dbg_assign` that describes it must come back naming one identity.
  DIAssignIDAttr &attr = assignIDToAttr[node];
  if (!attr)
    attr = DIAssignIDAttr::get(context,
                               DistinctAttr::create(UnitAttr::get(context)));
  return attr;
}

DIBasicTypeAttr DebugImporter::translateImpl(llvm::DIBasicType *node) {
  return DIBasicTypeAttr::get(context, node->getTag(), node->getName(),
                              node->getSizeInBits(), node->getEncoding());
}

DICompileUnitAttr DebugImporter::translateImpl(llvm::DICompileUnit *node) {
  std::optional<DIEmissionKind> emissionKind =
      symbolizeDIEmissionKind(node->getEmissionKind());
  std::optional<DINameTableKind> nameTableKind = symbolizeDINameTableKind(
      static_cast<
          std::underlying_type_t<llvm::DICompileUnit::DebugNameTableKind>>(
          node->getNameTableKind()));
  return DICompileUnitAttr::get(
      context, getOrCreateDistinctID(node),
      node->getSourceLanguage().getUnversionedName(),
      translate(node->getFile()), getStringAttrOrNull(node->getRawProducer()),
      node->isOptimized(), emissionKind.value(), nameTableKind.value(),
      getStringAttrOrNull(node->getRawSplitDebugFilename()),
      getStringAttrOrNull(node->getRawFlags()), node->getRuntimeVersion(),
      node->getDWOId(), node->getSplitDebugInlining(),
      node->getDebugInfoForProfiling(), node->getRangesBaseAddress(),
      getStringAttrOrNull(node->getRawSysRoot()),
      getStringAttrOrNull(node->getRawSDK()));
}

SmallVector<DINodeAttr>
DebugImporter::translateAnnotations(llvm::DINodeArray rawAnnotations) {
  SmallVector<DINodeAttr> annotations;
  if (!rawAnnotations)
    return annotations;

  for (size_t i = 0, e = rawAnnotations->getNumOperands(); i < e; ++i) {
    auto *tuple = dyn_cast<llvm::MDTuple>(rawAnnotations->getOperand(i));
    if (!tuple || tuple->getNumOperands() != 2)
      continue;
    auto *name = dyn_cast<llvm::MDString>(tuple->getOperand(0));
    if (!name)
      continue;

    // The two value kinds DwarfUnit::addAnnotation can emit. Integers matter
    // as much as strings here: IRPGO debug info profile correlation stores a
    // CFG hash and a counter count alongside the function name, and losing
    // either of them makes the emitted DWARF useless to llvm-profdata.
    Attribute value;
    if (auto *str = dyn_cast<llvm::MDString>(tuple->getOperand(1))) {
      value = StringAttr::get(context, str->getString());
    } else if (auto *constant =
                   dyn_cast<llvm::ConstantAsMetadata>(tuple->getOperand(1))) {
      if (auto *integer = dyn_cast<llvm::ConstantInt>(constant->getValue()))
        value =
            IntegerAttr::get(IntegerType::get(context, integer->getBitWidth()),
                             integer->getValue());
    }
    if (!value)
      continue;

    annotations.push_back(DIAnnotationAttr::get(
        context, StringAttr::get(context, name->getString()), value));
  }
  return annotations;
}

DICompositeTypeAttr DebugImporter::translateImpl(llvm::DICompositeType *node) {
  std::optional<DIFlags> flags = symbolizeDIFlags(node->getFlags());
  SmallVector<DINodeAttr> elements;

  // A vector always requires an element.
  bool isVectorType = flags && bitEnumContainsAll(*flags, DIFlags::Vector);
  if (isVectorType || !dropDICompositeTypeElements) {
    for (llvm::DINode *element : node->getElements()) {
      assert(element && "expected a non-null element type");
      elements.push_back(translate(element));
    }
  }
  // Drop the elements parameter if any of the elements are invalid.
  if (llvm::is_contained(elements, nullptr))
    elements.clear();
  DITypeAttr baseType = translate(node->getBaseType());
  // Arrays require a base type, otherwise the debug metadata is considered to
  // be malformed.
  if (node->getTag() == llvm::dwarf::DW_TAG_array_type && !baseType)
    return nullptr;
  SmallVector<DINodeAttr> annotations =
      translateAnnotations(node->getAnnotations());
  return DICompositeTypeAttr::get(
      context,
      /*recId=*/{}, /*isRecSelf=*/false, node->getTag(),
      getStringAttrOrNull(node->getRawName()), translate(node->getFile()),
      node->getLine(), translate(node->getScope()), baseType,
      flags.value_or(DIFlags::Zero), node->getSizeInBits(),
      node->getAlignInBits(), translateExpression(node->getDataLocationExp()),
      translateExpression(node->getRankExp()),
      translateExpression(node->getAllocatedExp()),
      translateExpression(node->getAssociatedExp()), annotations, elements,
      getStringAttrOrNull(node->getRawIdentifier()),
      translateNodes(node->getTemplateParams().get()),
      translate(node->getVTableHolder()),
      // A type named by its identifier has no id of this import, so that each
      // import's copy of it is the same attribute.
      isNamedByIdentifier(node) ? DistinctAttr() : getOrCreateDistinctID(node),
      /*uniqued=*/!node->isDistinct(),
      translate(static_cast<llvm::DIType *>(node->getDiscriminator())),
      passImport ? node->getEnumKind() : std::nullopt);
}

/// The integer or float attribute for a constant LLVM keeps in a debug info
/// node, or null for any other value.
static Attribute translateConstantMetadata(MLIRContext *context,
                                           llvm::Metadata *metadata,
                                           bool passImport = false) {
  auto *constant = dyn_cast_or_null<llvm::ConstantAsMetadata>(metadata);
  if (!constant)
    return nullptr;
  // The address of a deleted global whose debug uses LLVM salvaged (poison
  // since LLVM 22, undef before), with `passImport` only.
  if (passImport && isa<llvm::UndefValue>(constant->getValue()) &&
      constant->getType()->isPointerTy() &&
      constant->getType()->getPointerAddressSpace() == 0) {
    if (isa<llvm::PoisonValue>(constant->getValue()))
      return PoisonAttr::get(context);
    return UndefAttr::get(context);
  }
  if (auto *integer = dyn_cast<llvm::ConstantInt>(constant->getValue()))
    return IntegerAttr::get(IntegerType::get(context, integer->getBitWidth()),
                            integer->getValue());
  if (auto *fp = dyn_cast<llvm::ConstantFP>(constant->getValue())) {
    const llvm::fltSemantics &semantics = fp->getValueAPF().getSemantics();
    Type type;
    if (&semantics == &llvm::APFloat::IEEEhalf())
      type = Float16Type::get(context);
    else if (&semantics == &llvm::APFloat::BFloat())
      type = BFloat16Type::get(context);
    else if (&semantics == &llvm::APFloat::IEEEsingle())
      type = Float32Type::get(context);
    else if (&semantics == &llvm::APFloat::IEEEdouble())
      type = Float64Type::get(context);
    else if (&semantics == &llvm::APFloat::x87DoubleExtended())
      type = Float80Type::get(context);
    else if (&semantics == &llvm::APFloat::IEEEquad())
      type = Float128Type::get(context);
    else
      return nullptr;
    return FloatAttr::get(type, fp->getValueAPF());
  }
  return nullptr;
}

/// Whether `node` is on a cycle of base types made only of derived types, such
/// as a pointer to itself. No `rec_self` attribute can break such a cycle,
/// because only composite types and subprograms have one.
static bool isOnDerivedTypeCycle(llvm::DIDerivedType *node) {
  llvm::SmallPtrSet<llvm::DIDerivedType *, 4> visited;
  for (auto *type = dyn_cast_or_null<llvm::DIDerivedType>(node->getBaseType());
       type && visited.insert(type).second;
       type = dyn_cast_or_null<llvm::DIDerivedType>(type->getBaseType()))
    if (type == node)
      return true;
  return false;
}

DIDerivedTypeAttr DebugImporter::translateImpl(llvm::DIDerivedType *node) {
  // A type on a cycle of derived types imports without its base type.
  llvm::DIType *rawBaseType =
      isOnDerivedTypeCycle(node) ? nullptr : node->getBaseType();
  // Return nullptr if the base type is invalid.
  DITypeAttr baseType = translate(rawBaseType);
  if (rawBaseType && !baseType)
    return nullptr;
  DINodeAttr extraData =
      translate(dyn_cast_or_null<llvm::DINode>(node->getExtraData()));
  return DIDerivedTypeAttr::get(
      context, node->getTag(), getStringAttrOrNull(node->getRawName()),
      baseType, node->getSizeInBits(), node->getAlignInBits(),
      node->getOffsetInBits(), node->getDWARFAddressSpace(), extraData,
      translate(node->getFile()), node->getLine(),
      // Any DIType is an LLVM scope, but only some are scopes in MLIR.
      dyn_cast_or_null<DIScopeAttr>(
          translate(static_cast<llvm::DINode *>(node->getScope()))),
      symbolizeDIFlags(node->getFlags()).value_or(DIFlags::Zero),
      translateConstantMetadata(context, node->getExtraData()),
      translateAnnotations(node->getAnnotations()));
}

SmallVector<DINodeAttr> DebugImporter::translateNodes(llvm::MDTuple *nodes) {
  SmallVector<DINodeAttr> result;
  if (!nodes)
    return result;
  for (const llvm::MDOperand &operand : nodes->operands())
    if (auto *node = dyn_cast_or_null<llvm::DINode>(operand.get()))
      if (DINodeAttr attr = translate(node))
        result.push_back(attr);
  return result;
}

DITemplateTypeParameterAttr
DebugImporter::translateImpl(llvm::DITemplateTypeParameter *node) {
  return DITemplateTypeParameterAttr::get(
      context, getStringAttrOrNull(node->getRawName()),
      translate(node->getType()), node->isDefault());
}

DITemplateValueParameterAttr
DebugImporter::translateImpl(llvm::DITemplateValueParameter *node) {
  Attribute value;
  StringAttr global;
  SmallVector<DINodeAttr> elements;
  llvm::Metadata *raw = node->getValue();
  if (auto *pack = dyn_cast_or_null<llvm::MDTuple>(raw))
    elements = translateNodes(pack);
  // A DW_TAG_template_value_parameter whose value is a string names the
  // global whose address it is: clang's debug-information builder writes it
  // so when it describes code without making LLVM IR for it (ClangIR).
  else if (auto *name = dyn_cast_or_null<llvm::MDString>(raw);
           name &&
           node->getTag() == llvm::dwarf::DW_TAG_template_value_parameter)
    global = StringAttr::get(context, name->getString());
  else if (auto *name = dyn_cast_or_null<llvm::MDString>(raw))
    value = StringAttr::get(context, name->getString());
  else if (auto *object =
               llvm::mdconst::dyn_extract_or_null<llvm::GlobalValue>(raw)) {
    global = StringAttr::get(context, getSymbolName(object));
    if (passImport)
      templateValueGlobals.insert(global);
  } else
    value = translateConstantMetadata(context, raw, passImport);
  return DITemplateValueParameterAttr::get(
      context, node->getTag(), getStringAttrOrNull(node->getRawName()),
      translate(node->getType()), node->isDefault(), value, global, elements,
      passImport && node->isDistinct() ? getOrCreateDistinctID(node)
                                       : DistinctAttr());
}

DIEnumeratorAttr DebugImporter::translateImpl(llvm::DIEnumerator *node) {
  const llvm::APInt &value = node->getValue();
  // The name is required; LLVM stores an empty one as null.
  return DIEnumeratorAttr::get(
      context, StringAttr::get(context, node->getName()),
      IntegerAttr::get(IntegerType::get(context, value.getBitWidth()), value),
      node->isUnsigned());
}

DIStringTypeAttr DebugImporter::translateImpl(llvm::DIStringType *node) {
  return DIStringTypeAttr::get(
      context, node->getTag(), getStringAttrOrNull(node->getRawName()),
      node->getSizeInBits(), node->getAlignInBits(),
      translate(node->getStringLength()),
      translateExpression(node->getStringLengthExp()),
      translateExpression(node->getStringLocationExp()), node->getEncoding());
}

DIFileAttr DebugImporter::translateImpl(llvm::DIFile *node) {
  return DIFileAttr::get(context, node->getFilename(), node->getDirectory());
}

DILabelAttr DebugImporter::translateImpl(llvm::DILabel *node) {
  // Return nullptr if the scope or type is a cyclic dependency.
  DIScopeAttr scope = translate(node->getScope());
  if (node->getScope() && !scope)
    return nullptr;
  return DILabelAttr::get(
      context, scope, getStringAttrOrNull(node->getRawName()),
      translate(node->getFile()), node->getLine(),
      passImport ? node->getColumn() : 0, passImport && node->isArtificial(),
      passImport ? node->getCoroSuspendIdx() : std::nullopt);
}

DILexicalBlockAttr DebugImporter::translateImpl(llvm::DILexicalBlock *node) {
  // Return nullptr if the scope or type is a cyclic dependency.
  DIScopeAttr scope = translate(node->getScope());
  if (node->getScope() && !scope)
    return nullptr;
  mlir::DistinctAttr id;
  if (node->isDistinct())
    id = getOrCreateDistinctID(node);
  return DILexicalBlockAttr::get(context, scope, translate(node->getFile()),
                                 node->getLine(), node->getColumn(), id);
}

DILexicalBlockFileAttr
DebugImporter::translateImpl(llvm::DILexicalBlockFile *node) {
  // Return nullptr if the scope or type is a cyclic dependency.
  DIScopeAttr scope = translate(node->getScope());
  if (node->getScope() && !scope)
    return nullptr;
  mlir::DistinctAttr id;
  if (passImport && node->isDistinct())
    id = getOrCreateDistinctID(node);
  return DILexicalBlockFileAttr::get(context, scope, translate(node->getFile()),
                                     node->getDiscriminator(), id);
}

DIGlobalVariableAttr
DebugImporter::translateImpl(llvm::DIGlobalVariable *node) {
  // Names of DIGlobalVariables can be empty. MLIR models them as null, instead
  // of empty strings, so this special handling is necessary.
  auto convertToStringAttr = [&](StringRef name) -> StringAttr {
    if (name.empty())
      return {};
    return StringAttr::get(context, name);
  };
  SmallVector<DINodeAttr> annotations =
      translateAnnotations(node->getAnnotations());
  return DIGlobalVariableAttr::get(
      context, translate(node->getScope()),
      convertToStringAttr(node->getName()),
      convertToStringAttr(node->getLinkageName()), translate(node->getFile()),
      node->getLine(), translate(node->getType()), node->isLocalToUnit(),
      node->isDefinition(), node->getAlignInBits(), annotations,
      translateNodes(node->getTemplateParams()),
      translate(node->getStaticDataMemberDeclaration()),
      passImport && node->isDistinct() ? getOrCreateDistinctID(node)
                                       : DistinctAttr(),
      /*uniqued=*/passImport && !node->isDistinct());
}

DILocalVariableAttr DebugImporter::translateImpl(llvm::DILocalVariable *node) {
  // Return nullptr if the scope or type is a cyclic dependency.
  DIScopeAttr scope = translate(node->getScope());
  if (node->getScope() && !scope)
    return nullptr;
  return DILocalVariableAttr::get(
      context, scope, getStringAttrOrNull(node->getRawName()),
      translate(node->getFile()), node->getLine(), node->getArg(),
      node->getAlignInBits(), translate(node->getType()),
      symbolizeDIFlags(node->getFlags()).value_or(DIFlags::Zero));
}

DIVariableAttr DebugImporter::translateImpl(llvm::DIVariable *node) {
  return cast<DIVariableAttr>(translate(static_cast<llvm::DINode *>(node)));
}

DIScopeAttr DebugImporter::translateImpl(llvm::DIScope *node) {
  return cast<DIScopeAttr>(translate(static_cast<llvm::DINode *>(node)));
}

DIModuleAttr DebugImporter::translateImpl(llvm::DIModule *node) {
  return DIModuleAttr::get(
      context, translate(node->getFile()), translate(node->getScope()),
      getStringAttrOrNull(node->getRawName()),
      getStringAttrOrNull(node->getRawConfigurationMacros()),
      getStringAttrOrNull(node->getRawIncludePath()),
      getStringAttrOrNull(node->getRawAPINotesFile()), node->getLineNo(),
      node->getIsDecl());
}

DINamespaceAttr DebugImporter::translateImpl(llvm::DINamespace *node) {
  return DINamespaceAttr::get(context, getStringAttrOrNull(node->getRawName()),
                              translate(node->getScope()),
                              node->getExportSymbols());
}

DIImportedEntityAttr
DebugImporter::translateImpl(llvm::DIImportedEntity *node) {
  SmallVector<DINodeAttr> elements;
  for (llvm::DINode *element : node->getElements()) {
    assert(element && "expected a non-null element type");
    elements.push_back(translate(element));
  }

  // The attribute needs a scope and an entity. Swift writes the module a
  // compile unit imports implicitly without a scope; such an entity gets the
  // compile unit's file, which DWARF places under the unit as it does an
  // entity without a scope. One without an entity is dropped, as a node that
  // does not translate is.
  DIScopeAttr scope = translate(node->getScope());
  if (!scope && importScope)
    scope = translate(importScope);
  DINodeAttr entity = translate(node->getEntity());
  if (!scope || !entity)
    return nullptr;
  return DIImportedEntityAttr::get(
      context, node->getTag(), scope, entity, translate(node->getFile()),
      node->getLine(), getStringAttrOrNull(node->getRawName()), elements);
}

/// Returns the bits of `flags` that have a `DIFlags` case. A bit without one
/// is dropped on its own instead of clearing every other bit with it.
static DIFlags translateKnownDIFlags(llvm::DINode::DIFlags flags) {
  uint32_t rawFlags = static_cast<uint32_t>(flags);
  uint32_t knownFlags = 0;
  for (unsigned bit = 0; bit < 32; ++bit) {
    uint32_t mask = uint32_t(1) << bit;
    if ((rawFlags & mask) && symbolizeDIFlags(mask))
      knownFlags |= mask;
  }
  return *symbolizeDIFlags(knownFlags);
}

DISubprogramAttr DebugImporter::translateImpl(llvm::DISubprogram *node) {
  // Only definitions require a distinct identifier.
  mlir::DistinctAttr id;
  if (node->isDistinct())
    id = getOrCreateDistinctID(node);

  // Return nullptr if the scope or type is invalid.
  DIScopeAttr scope = translate(node->getScope());
  if (node->getScope() && !scope)
    return nullptr;
  std::optional<DISubprogramFlags> subprogramFlags =
      symbolizeDISubprogramFlags(node->getSubprogram()->getSPFlags());
  assert(subprogramFlags && "expected valid subprogram flags");
  DISubroutineTypeAttr type = translate(node->getType());
  if (node->getType() && !type)
    return nullptr;

  // Convert the retained nodes but drop all of them if one of them is invalid.
  SmallVector<DINodeAttr> retainedNodes;
  for (llvm::DINode *retainedNode : node->getRetainedNodes())
    retainedNodes.push_back(translate(retainedNode));
  if (llvm::is_contained(retainedNodes, nullptr))
    retainedNodes.clear();

  SmallVector<DINodeAttr> annotations =
      translateAnnotations(node->getAnnotations());

  // A member function's definition points at its declaration in the class.
  // Without it, DWARF emission places the definition inside the class, which
  // can be in another compile unit than the function's code.
  DISubprogramAttr declaration = translate(node->getDeclaration());
  if (node->getDeclaration() && !declaration)
    return nullptr;

  return DISubprogramAttr::get(
      context, id, translate(node->getUnit()), scope,
      getStringAttrOrNull(node->getRawName()),
      getStringAttrOrNull(node->getRawLinkageName()),
      translate(node->getFile()), node->getLine(), node->getScopeLine(),
      translateKnownDIFlags(node->getFlags()), *subprogramFlags, type,
      retainedNodes, annotations, node->getKeyInstructionsEnabled(),
      declaration, translateNodes(node->getTemplateParams().get()),
      translate(node->getContainingType()), node->getVirtualIndex(),
      node->getThisAdjustment(), translateNodes(node->getThrownTypes().get()));
}

DISubrangeAttr DebugImporter::translateImpl(llvm::DISubrange *node) {
  auto getAttrOrNull = [&](llvm::DISubrange::BoundType data) -> Attribute {
    if (data.isNull())
      return nullptr;
    if (auto *constInt = dyn_cast<llvm::ConstantInt *>(data))
      return IntegerAttr::get(IntegerType::get(context, 64),
                              constInt->getSExtValue());
    if (auto *expr = dyn_cast<llvm::DIExpression *>(data))
      return translateExpression(expr);
    if (auto *var = dyn_cast<llvm::DIVariable *>(data)) {
      if (auto *local = dyn_cast<llvm::DILocalVariable>(var))
        return translate(local);
      if (auto *global = dyn_cast<llvm::DIGlobalVariable>(var))
        return translate(global);
      return nullptr;
    }
    return nullptr;
  };
  Attribute count = getAttrOrNull(node->getCount());
  Attribute upperBound = getAttrOrNull(node->getUpperBound());
  // Either count or the upper bound needs to be present. Otherwise, the
  // metadata is invalid. The conversion might fail due to unsupported DI nodes.
  if (!count && !upperBound)
    return {};
  return DISubrangeAttr::get(context, count,
                             getAttrOrNull(node->getLowerBound()), upperBound,
                             getAttrOrNull(node->getStride()));
}

DICommonBlockAttr DebugImporter::translateImpl(llvm::DICommonBlock *node) {
  return DICommonBlockAttr::get(context, translate(node->getScope()),
                                translate(node->getDecl()),
                                getStringAttrOrNull(node->getRawName()),
                                translate(node->getFile()), node->getLineNo());
}

DIGenericSubrangeAttr
DebugImporter::translateImpl(llvm::DIGenericSubrange *node) {
  auto getAttrOrNull =
      [&](llvm::DIGenericSubrange::BoundType data) -> Attribute {
    if (data.isNull())
      return nullptr;
    if (auto *expr = dyn_cast<llvm::DIExpression *>(data))
      return translateExpression(expr);
    if (auto *var = dyn_cast<llvm::DIVariable *>(data)) {
      if (auto *local = dyn_cast<llvm::DILocalVariable>(var))
        return translate(local);
      if (auto *global = dyn_cast<llvm::DIGlobalVariable>(var))
        return translate(global);
      return nullptr;
    }
    return nullptr;
  };
  Attribute count = getAttrOrNull(node->getCount());
  Attribute upperBound = getAttrOrNull(node->getUpperBound());
  Attribute lowerBound = getAttrOrNull(node->getLowerBound());
  Attribute stride = getAttrOrNull(node->getStride());
  // Either count or the upper bound needs to be present. Otherwise, the
  // metadata is invalid.
  if (!count && !upperBound)
    return {};
  return DIGenericSubrangeAttr::get(context, count, lowerBound, upperBound,
                                    stride);
}

DISubroutineTypeAttr
DebugImporter::translateImpl(llvm::DISubroutineType *node) {
  SmallVector<DITypeAttr> types;
  for (llvm::DIType *type : node->getTypeArray()) {
    if (!type) {
      // A nullptr entry may appear at the beginning or the end of the
      // subroutine types list modeling either a void result type or the type of
      // a variadic argument. Translate the nullptr to an explicit
      // DINullTypeAttr since the attribute list cannot contain a nullptr entry.
      types.push_back(DINullTypeAttr::get(context));
      continue;
    }
    types.push_back(translate(type));
  }
  // Return nullptr if any of the types is invalid.
  if (llvm::is_contained(types, nullptr))
    return nullptr;
  return DISubroutineTypeAttr::get(
      context, node->getCC(),
      symbolizeDIFlags(node->getFlags()).value_or(DIFlags::Zero), types);
}

DITypeAttr DebugImporter::translateImpl(llvm::DIType *node) {
  return cast<DITypeAttr>(translate(static_cast<llvm::DINode *>(node)));
}

DINodeAttr DebugImporter::translate(llvm::DINode *node) {
  if (!node)
    return nullptr;

  if (flatCompositeTypes)
    if (auto *composite = dyn_cast<llvm::DICompositeType>(node)) {
      if (composite != definingComposite) {
        // An array whose base type has no translation has none either, so no
        // `rec_self` attribute may name it. An array reached again from its
        // own base type is named without a second check.
        if (composite->getTag() == llvm::dwarf::DW_TAG_array_type &&
            arraysBeingChecked.insert(composite).second) {
          bool hasBaseType = translate(composite->getBaseType()) != nullptr;
          arraysBeingChecked.erase(composite);
          if (!hasBaseType)
            return nullptr;
        }
        namedComposites.insert(composite);
        return cast<DINodeAttr>(
            DICompositeTypeAttr::getRecSelf(getOrCreateRecId(composite)));
      }
      // Translate the definition in full; references to the type from inside
      // it become `rec_self` attributes.
      definingComposite = nullptr;
    }

  // Check for a cached instance.
  auto cacheEntry = cache.lookupOrInit(node);
  if (std::optional<DINodeAttr> result = cacheEntry.get())
    return *result;

  // Convert the debug metadata if possible.
  auto translateNode = [this](llvm::DINode *node) -> DINodeAttr {
    if (auto *casted = dyn_cast<llvm::DIBasicType>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DICommonBlock>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DICompileUnit>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DICompositeType>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIDerivedType>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIEnumerator>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DITemplateTypeParameter>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DITemplateValueParameter>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIStringType>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIFile>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIGlobalVariable>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIImportedEntity>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DILabel>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DILexicalBlock>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DILexicalBlockFile>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DILocalVariable>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIModule>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DINamespace>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DISubprogram>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DISubrange>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DIGenericSubrange>(node))
      return translateImpl(casted);
    if (auto *casted = dyn_cast<llvm::DISubroutineType>(node))
      return translateImpl(casted);
    return nullptr;
  };
  if (DINodeAttr attr = translateNode(node)) {
    // If this node was repeated, lookup its recursive ID and assign it to the
    // base result.
    if (cacheEntry.wasRepeated()) {
      Attribute recId = nodeToRecId.lookup(node);
      auto recType = cast<DIRecursiveTypeAttrInterface>(attr);
      attr = cast<DINodeAttr>(recType.withRecId(recId));
    }
    cacheEntry.resolve(attr);
    return attr;
  }
  cacheEntry.resolve(nullptr);
  return nullptr;
}

/// Get the `getRecSelf` constructor for the translated type of `node` if its
/// translated DITypeAttr supports recursion. Otherwise, returns nullptr.
static function_ref<DIRecursiveTypeAttrInterface(Attribute)>
getRecSelfConstructor(llvm::DINode *node) {
  using CtorType = function_ref<DIRecursiveTypeAttrInterface(Attribute)>;
  return TypeSwitch<llvm::DINode *, CtorType>(node)
      .Case([&](llvm::DICompositeType *) {
        return CtorType(DICompositeTypeAttr::getRecSelf);
      })
      .Case([&](llvm::DISubprogram *) {
        return CtorType(DISubprogramAttr::getRecSelf);
      })
      .Default(CtorType());
}

std::optional<DINodeAttr> DebugImporter::createRecSelf(llvm::DINode *node) {
  auto recSelfCtor = getRecSelfConstructor(node);
  if (!recSelfCtor)
    return std::nullopt;

  // The original node may have already been assigned a recursive ID from
  // a different self-reference. Use that if possible.
  DIRecursiveTypeAttrInterface recSelf = recSelfCtor(getOrCreateRecId(node));
  return cast<DINodeAttr>(recSelf);
}

bool DebugImporter::isNamedByIdentifier(llvm::DINode *node) const {
  auto *composite = dyn_cast<llvm::DICompositeType>(node);
  return flatCompositeTypes && composite && composite->getRawIdentifier();
}

Attribute DebugImporter::getOrCreateRecId(llvm::DINode *node) {
  Attribute &recId = nodeToRecId[node];
  if (recId)
    return recId;
  if (isNamedByIdentifier(node)) {
    // A declaration is named apart from the definition, which it must not
    // stand in for. So is a copy with a tag other than struct (a class that
    // another unit declares as a struct, say), which LTO's ODR type uniquing
    // keeps as a type of its own.
    auto *composite = cast<llvm::DICompositeType>(node);
    SmallString<64> name(composite->getIdentifier());
    if (composite->getTag() != llvm::dwarf::DW_TAG_structure_type)
      name.append({" ", llvm::dwarf::TagString(composite->getTag())});
    if (composite->isForwardDecl())
      name.append(" (declaration)");
    recId = StringAttr::get(context, name);
  } else {
    recId = DistinctAttr::create(UnitAttr::get(context));
  }
  return recId;
}

SmallVector<Attribute> DebugImporter::translateCompositeTypes() {
  SmallVector<Attribute> types;
  // Translating a type names more of them, which are translated in turn.
  for (size_t i = 0; i < namedComposites.size(); ++i) {
    llvm::DICompositeType *node = namedComposites[i];
    definingComposite = node;
    auto type = dyn_cast_or_null<DICompositeTypeAttr>(translate(node));
    definingComposite = nullptr;
    if (type)
      types.push_back(type.withRecId(getOrCreateRecId(node)));
  }
  return types;
}

//===----------------------------------------------------------------------===//
// Locations
//===----------------------------------------------------------------------===//

Location DebugImporter::translateLoc(llvm::DILocation *loc) {
  if (!loc)
    return UnknownLoc::get(context);

  // Get the file location of the instruction.
  Location result = FileLineColLoc::get(
      context, compactLocations ? StringRef() : loc->getFilename(),
      loc->getLine(), loc->getColumn());

  // Add scope information.
  assert(loc->getScope() && "expected non-null scope");
  result = FusedLocWith<DIScopeAttr>::get({result}, translate(loc->getScope()),
                                          context);

  // Add call site information, if available.
  if (llvm::DILocation *inlinedAt = loc->getInlinedAt()) {
    Location caller = translateLoc(inlinedAt);
    // Each inlined copy has its own distinct call site, even when two copies
    // are inlined at one position. Fusing the caller with one distinct id per
    // call site keeps the copies apart; the exporter turns the id back into a
    // distinct call site.
    if (inlinedAt->isDistinct()) {
      DistinctAttr &id = inlinedAtIds[inlinedAt];
      if (!id)
        id = DistinctAttr::create(UnitAttr::get(context));
      caller = FusedLoc::get({caller}, id, context);
    }
    result = CallSiteLoc::get(result, caller);
  }

  if (DictionaryAttr sourceAtomMetadata = getSourceAtomMetadataAttr(
          context, loc->getAtomGroup(), loc->getAtomRank()))
    result = FusedLoc::get({result}, sourceAtomMetadata, context);

  return result;
}

DIExpressionAttr DebugImporter::translateExpression(llvm::DIExpression *node) {
  if (!node)
    return nullptr;

  SmallVector<DIExpressionElemAttr> ops;

  // Begin processing the operations.
  for (const llvm::DIExpression::ExprOperand &op : node->expr_ops()) {
    SmallVector<uint64_t> operands;
    operands.reserve(op.getNumArgs());
    for (const auto &i : llvm::seq(op.getNumArgs()))
      operands.push_back(op.getArg(i));
    const auto attr = DIExpressionElemAttr::get(context, op.getOp(), operands);
    ops.push_back(attr);
  }
  return DIExpressionAttr::get(context, ops);
}

DIGlobalVariableExpressionAttr DebugImporter::translateGlobalVariableExpression(
    llvm::DIGlobalVariableExpression *node) {
  return DIGlobalVariableExpressionAttr::get(
      context, translate(node->getVariable()),
      translateExpression(node->getExpression()));
}

StringAttr DebugImporter::getStringAttrOrNull(llvm::MDString *stringNode) {
  if (!stringNode)
    return StringAttr();
  return StringAttr::get(context, stringNode->getString());
}

DistinctAttr DebugImporter::getOrCreateDistinctID(llvm::DINode *node) {
  DistinctAttr &id = nodeToDistinctAttr[node];
  if (!id)
    id = DistinctAttr::create(UnitAttr::get(context));
  return id;
}
