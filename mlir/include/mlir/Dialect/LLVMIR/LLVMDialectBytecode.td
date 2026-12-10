//===-- LLVMDialectBytecode.td - LLVM bytecode defs --------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This is the LLVM bytecode reader/writer definition file.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_DIALECT_BYTECODE
#define LLVM_DIALECT_BYTECODE

include "mlir/IR/BytecodeBase.td"

//===----------------------------------------------------------------------===//
// Bytecode classes for attributes and types.
//===----------------------------------------------------------------------===//

def String :
  WithParser <"succeeded($_reader.readString($_var))",
  WithBuilder<"$_args",
  WithPrinter<"$_writer.writeOwnedString($_getter)",
  WithType   <"StringRef">>>>;

class Attr<string type> : WithType<type, Attribute>;

class OptionalAttribute<string type> :
  WithParser <"succeeded($_reader.readOptionalAttribute($_var))",
  WithPrinter<"$_writer.writeOptionalAttribute($_getter)",
  WithType<type, Attribute>>>;

class OptionalInt<string type> :
  WithParser <"succeeded(readOptionalInt($_reader, $_var))",
  WithPrinter<"writeOptionalInt($_writer, $_getter)",
  WithType<"std::optional<" # type # ">", VarInt>>>;

class OptionalArrayRef<string eltType> :
  WithParser <"succeeded(readOptionalArrayRef<"
    # eltType # ">($_reader, $_var))",
  WithPrinter<"writeOptionalArrayRef<"
    # eltType # ">($_writer, $_getter)",
  WithType<"SmallVector<"
    # eltType # ">", Attribute>>>;

class EnumClassFlag<string flag, string getter> :
    WithParser<"succeeded($_reader.readVarInt($_var))",
    WithBuilder<"(" # flag # ")$_args",
    WithPrinter<"$_writer.writeVarInt((uint64_t)$_name." # getter # ")",
    WithType<"uint64_t", VarInt>>>>;

//===----------------------------------------------------------------------===//
// General notes
// - For each attribute or type entry, the argument names should match
//   LLVMAttrDefs.td
// - The mnemonics are either LLVM or builtin MLIR attributes and types, but
//   regular C++ types are also allowed to match builders and parsers.
// - DIScopeAttr and DINodeAttr are empty base classes, custom encoding not
//   needed.
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// AliasScopeDomainAttr
//===----------------------------------------------------------------------===//

def AliasScopeDomainAttr : DialectAttribute<(attr
  Attr<"Attribute">:$id,
  OptionalAttribute<"StringAttr">:$description
)>;

//===----------------------------------------------------------------------===//
// AliasScopeAttr
//===----------------------------------------------------------------------===//

def AliasScopeAttr : DialectAttribute<(attr
  Attr<"Attribute">:$id,
  Attr<"AliasScopeDomainAttr">:$domain,
  OptionalAttribute<"StringAttr">:$description
)>;

//===----------------------------------------------------------------------===//
// DIBasicTypeAttr
//===----------------------------------------------------------------------===//

def DIBasicTypeAttr : DialectAttribute<(attr
  VarInt:$tag,
  String:$name,
  VarInt:$sizeInBits,
  VarInt:$encoding
)>;

//===----------------------------------------------------------------------===//
// DIExpressionAttr, DIExpressionElemAttr
//===----------------------------------------------------------------------===//

def DIExpressionElemAttr : DialectAttribute<(attr
  VarInt:$opcode,
  OptionalArrayRef<"uint64_t">:$arguments
)>;

def DIExpressionAttr : DialectAttribute<(attr
  OptionalArrayRef<"DIExpressionElemAttr">:$operations
)>;

//===----------------------------------------------------------------------===//
// DIFileAttr
//===----------------------------------------------------------------------===//

def DIFileAttr : DialectAttribute<(attr
  String:$name,
  String:$directory
)>;

//===----------------------------------------------------------------------===//
// DILocalVariableAttr
//===----------------------------------------------------------------------===//

def DILocalVariableAttr : DialectAttribute<(attr
  Attr<"DIScopeAttr">:$scope,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  VarInt:$arg,
  VarInt:$alignInBits,
  OptionalAttribute<"DITypeAttr">:$type,
  EnumClassFlag<"DIFlags", "getFlags()">:$_rawflags,
  LocalVar<"DIFlags", "(DIFlags)_rawflags">:$flags
)> {
  // DILocalVariableAttr direct getter uses a `StringRef` for `name`. Since the
  // more direct getter is prefered during bytecode reading, force the base one
  // and prevent crashes for empty `StringAttr`.
  let cBuilder = "$_resultType::get(context, $_args)";
}

//===----------------------------------------------------------------------===//
// DISubroutineTypeAttr
//===----------------------------------------------------------------------===//

def DISubroutineTypeAttr : DialectAttribute<(attr
  VarInt:$callingConvention,
  EnumClassFlag<"DIFlags", "getFlags()">:$_rawflags,
  LocalVar<"DIFlags", "(DIFlags)_rawflags">:$flags,
  OptionalArrayRef<"DITypeAttr">:$types
)>;

//===----------------------------------------------------------------------===//
// DICompileUnitAttr
//===----------------------------------------------------------------------===//

def DICompileUnitAttr : DialectAttribute<(attr
  Attr<"DistinctAttr">:$id,
  VarInt:$sourceLanguage,
  Attr<"DIFileAttr">:$file,
  OptionalAttribute<"StringAttr">:$producer,
  Bool:$isOptimized,
  EnumClassFlag<"DIEmissionKind", "getEmissionKind()">:$_rawEmissionKind,
  LocalVar<"DIEmissionKind", "(DIEmissionKind)_rawEmissionKind">:$emissionKind,
  EnumClassFlag<"DINameTableKind", "getNameTableKind()">:$_rawNameTableKind,
  LocalVar<"DINameTableKind",
           "(DINameTableKind)_rawNameTableKind">:$nameTableKind,
  OptionalAttribute<"StringAttr">:$splitDebugFilename,
  OptionalAttribute<"StringAttr">:$flags,
  VarInt:$runtimeVersion,
  VarInt:$dwoId,
  Bool:$splitDebugInlining,
  Bool:$debugInfoForProfiling,
  Bool:$rangesBaseAddress,
  OptionalAttribute<"StringAttr">:$sysroot,
  OptionalAttribute<"StringAttr">:$sdk
)>;

def DICompileUnitListsAttr : DialectAttribute<(attr
  Attr<"DICompileUnitAttr">:$compileUnit,
  OptionalArrayRef<"DINodeAttr">:$importedEntities,
  OptionalArrayRef<"DINodeAttr">:$enums,
  OptionalArrayRef<"DINodeAttr">:$retainedTypes,
  OptionalArrayRef<"DIGlobalVariableExpressionAttr">:$globals
)>;

//===----------------------------------------------------------------------===//
// DISubprogramAttr
//===----------------------------------------------------------------------===//

def DISubprogramAttr : DialectAttribute<(attr
  OptionalAttribute<"Attribute">:$recId,
  Bool:$isRecSelf,
  OptionalAttribute<"DistinctAttr">:$id,
  OptionalAttribute<"DICompileUnitAttr">:$compileUnit,
  OptionalAttribute<"DIScopeAttr">:$scope,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"StringAttr">:$linkageName,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  VarInt:$scopeLine,
  EnumClassFlag<"DIFlags", "getFlags()">:$_rawDIFlags,
  LocalVar<"DIFlags", "(DIFlags)_rawDIFlags">:$flags,
  EnumClassFlag<"DISubprogramFlags", "getSubprogramFlags()">:$_rawflags,
  LocalVar<"DISubprogramFlags", "(DISubprogramFlags)_rawflags">:$subprogramFlags,
  OptionalAttribute<"DISubroutineTypeAttr">:$type,
  OptionalArrayRef<"DINodeAttr">:$retainedNodes,
  OptionalArrayRef<"DINodeAttr">:$annotations,
  Bool:$keyInstructions,
  OptionalAttribute<"DIScopeAttr">:$declaration,
  OptionalArrayRef<"DINodeAttr">:$templateParams,
  OptionalAttribute<"DITypeAttr">:$containingType,
  VarInt:$virtualIndex,
  SignedVarInt:$thisAdjustment,
  OptionalArrayRef<"DINodeAttr">:$thrownTypes
)>;

//===----------------------------------------------------------------------===//
// DICompositeTypeAttr
//===----------------------------------------------------------------------===//

// Without an `enumKind` (every one outside the pass import) as before the
// `enumKind`, so a container without one is written as it was.
let cType = "DICompositeTypeAttr" in {
def DICompositeTypeAttr : DialectAttribute<(attr
  OptionalAttribute<"Attribute">:$recId,
  Bool:$isRecSelf,
  VarInt:$tag,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  OptionalAttribute<"DIScopeAttr">:$scope,
  OptionalAttribute<"DITypeAttr">:$baseType,
  EnumClassFlag<"DIFlags", "getFlags()">:$_rawflags,
  LocalVar<"DIFlags", "(DIFlags)_rawflags">:$flags,
  VarInt:$sizeInBits,
  VarInt:$alignInBits,
  OptionalAttribute<"DIExpressionAttr">:$dataLocation,
  OptionalAttribute<"DIExpressionAttr">:$rank,
  OptionalAttribute<"DIExpressionAttr">:$allocated,
  OptionalAttribute<"DIExpressionAttr">:$associated,
  OptionalArrayRef<"DINodeAttr">:$annotations,
  OptionalArrayRef<"DINodeAttr">:$elements,
  OptionalAttribute<"StringAttr">:$identifier,
  OptionalArrayRef<"DINodeAttr">:$templateParams,
  OptionalAttribute<"DITypeAttr">:$vtableHolder,
  OptionalAttribute<"DistinctAttr">:$id,
  Bool:$uniqued,
  OptionalAttribute<"DITypeAttr">:$discriminator
)> {
  let cBuilder = "$_resultType::get(context, $_args, std::nullopt)";
  let printerPredicate = "!$_val.getEnumKind()";
}

def DICompositeTypeWithEnumKindAttr : DialectAttribute<(attr
  OptionalAttribute<"Attribute">:$recId,
  Bool:$isRecSelf,
  VarInt:$tag,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  OptionalAttribute<"DIScopeAttr">:$scope,
  OptionalAttribute<"DITypeAttr">:$baseType,
  EnumClassFlag<"DIFlags", "getFlags()">:$_rawflags,
  LocalVar<"DIFlags", "(DIFlags)_rawflags">:$flags,
  VarInt:$sizeInBits,
  VarInt:$alignInBits,
  OptionalAttribute<"DIExpressionAttr">:$dataLocation,
  OptionalAttribute<"DIExpressionAttr">:$rank,
  OptionalAttribute<"DIExpressionAttr">:$allocated,
  OptionalAttribute<"DIExpressionAttr">:$associated,
  OptionalArrayRef<"DINodeAttr">:$annotations,
  OptionalArrayRef<"DINodeAttr">:$elements,
  OptionalAttribute<"StringAttr">:$identifier,
  OptionalArrayRef<"DINodeAttr">:$templateParams,
  OptionalAttribute<"DITypeAttr">:$vtableHolder,
  OptionalAttribute<"DistinctAttr">:$id,
  Bool:$uniqued,
  OptionalAttribute<"DITypeAttr">:$discriminator,
  OptionalInt<"uint32_t">:$enumKind
)> {
  let printerPredicate = "$_val.getEnumKind().has_value()";
}
}

//===----------------------------------------------------------------------===//
// DIDerivedTypeAttr
//===----------------------------------------------------------------------===//

def DIDerivedTypeAttr : DialectAttribute<(attr
  VarInt:$tag,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DITypeAttr">:$baseType,
  VarInt:$sizeInBits,
  VarInt:$alignInBits,
  VarInt:$offsetInBits,
  OptionalInt<"unsigned">:$dwarfAddressSpace,
  OptionalAttribute<"DINodeAttr">:$extraData,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  OptionalAttribute<"DIScopeAttr">:$scope,
  EnumClassFlag<"DIFlags", "getFlags()">:$_rawflags,
  LocalVar<"DIFlags", "(DIFlags)_rawflags">:$flags,
  OptionalAttribute<"Attribute">:$extraValue,
  OptionalArrayRef<"DINodeAttr">:$annotations
)>;

//===----------------------------------------------------------------------===//
// DIImportedEntityAttr
//===----------------------------------------------------------------------===//

def DIImportedEntityAttr : DialectAttribute<(attr
  VarInt:$tag,
  Attr<"DIScopeAttr">:$scope,
  Attr<"DINodeAttr">:$entity,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  OptionalAttribute<"StringAttr">:$name,
  OptionalArrayRef<"DINodeAttr">:$elements
)>;

//===----------------------------------------------------------------------===//
// DITemplateTypeParameterAttr, DITemplateValueParameterAttr
//===----------------------------------------------------------------------===//

def DITemplateTypeParameterAttr : DialectAttribute<(attr
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DITypeAttr">:$type,
  Bool:$isDefault
)>;

// Without an `id` (every one but the pass import's distinct ones) as before
// the `id`, so a container without one is written as it was.
let cType = "DITemplateValueParameterAttr" in {
def DITemplateValueParameterAttr : DialectAttribute<(attr
  VarInt:$tag,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DITypeAttr">:$type,
  Bool:$isDefault,
  OptionalAttribute<"Attribute">:$value,
  OptionalAttribute<"StringAttr">:$global,
  OptionalArrayRef<"DINodeAttr">:$elements
)> {
  let printerPredicate = "!$_val.getId()";
}

def DITemplateValueParameterWithIdAttr : DialectAttribute<(attr
  VarInt:$tag,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DITypeAttr">:$type,
  Bool:$isDefault,
  OptionalAttribute<"Attribute">:$value,
  OptionalAttribute<"StringAttr">:$global,
  OptionalArrayRef<"DINodeAttr">:$elements,
  Attr<"DistinctAttr">:$id
)> {
  let printerPredicate = "$_val.getId()";
}
}

//===----------------------------------------------------------------------===//
// DIEnumeratorAttr
//===----------------------------------------------------------------------===//

def DIEnumeratorAttr : DialectAttribute<(attr
  Attr<"StringAttr">:$name,
  Attr<"IntegerAttr">:$value,
  Bool:$isUnsigned
)>;

//===----------------------------------------------------------------------===//
// DIGlobalVariableAttr, DIGlobalVariableExpressionAttr
//===----------------------------------------------------------------------===//

// Without an `id` or `uniqued` (every one outside the pass import) as before
// them, so a container without them is written as it was.
let cType = "DIGlobalVariableAttr" in {
def DIGlobalVariableAttr : DialectAttribute<(attr
  OptionalAttribute<"DIScopeAttr">:$scope,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"StringAttr">:$linkageName,
  Attr<"DIFileAttr">:$file,
  VarInt:$line,
  Attr<"DITypeAttr">:$type,
  Bool:$isLocalToUnit,
  Bool:$isDefined,
  VarInt:$alignInBits,
  OptionalArrayRef<"DINodeAttr">:$annotations,
  OptionalArrayRef<"DINodeAttr">:$templateParams,
  OptionalAttribute<"DITypeAttr">:$declaration
)> {
  let printerPredicate = "!$_val.getId() && !$_val.getUniqued()";
}

def DIGlobalVariableWithIdentityAttr : DialectAttribute<(attr
  OptionalAttribute<"DIScopeAttr">:$scope,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"StringAttr">:$linkageName,
  Attr<"DIFileAttr">:$file,
  VarInt:$line,
  Attr<"DITypeAttr">:$type,
  Bool:$isLocalToUnit,
  Bool:$isDefined,
  VarInt:$alignInBits,
  OptionalArrayRef<"DINodeAttr">:$annotations,
  OptionalArrayRef<"DINodeAttr">:$templateParams,
  OptionalAttribute<"DITypeAttr">:$declaration,
  OptionalAttribute<"DistinctAttr">:$id,
  Bool:$uniqued
)> {
  let printerPredicate = "$_val.getId() || $_val.getUniqued()";
}
}

def DIGlobalVariableExpressionAttr : DialectAttribute<(attr
  Attr<"DIGlobalVariableAttr">:$var,
  OptionalAttribute<"DIExpressionAttr">:$expr
)>;

//===----------------------------------------------------------------------===//
// DILabelAttr
//===----------------------------------------------------------------------===//

// Without LLVM 22's `column`, `isArtificial` and `coroSuspendIdx` (every one
// outside the pass import) as before them, so a container without them is
// written as it was.
let cType = "DILabelAttr" in {
def DILabelAttr : DialectAttribute<(attr
  Attr<"DIScopeAttr">:$scope,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line
)> {
  // DILabelAttr direct getter uses a `StringRef` for `name`. Since the
  // more direct getter is prefered during bytecode reading, force the base one
  // and prevent crashes for empty `StringAttr`.
  let cBuilder = "$_resultType::get(context, $_args, /*column=*/0, " #
                 "/*isArtificial=*/false, /*coroSuspendIdx=*/std::nullopt)";
  let printerPredicate = "!$_val.getColumn() && !$_val.getIsArtificial() && " #
                         "!$_val.getCoroSuspendIdx()";
}

def DILabelWithLLVM22FieldsAttr : DialectAttribute<(attr
  Attr<"DIScopeAttr">:$scope,
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  VarInt:$column,
  Bool:$isArtificial,
  OptionalInt<"unsigned">:$coroSuspendIdx
)> {
  let cBuilder = "$_resultType::get(context, $_args)";
  let printerPredicate = "$_val.getColumn() || $_val.getIsArtificial() || " #
                         "$_val.getCoroSuspendIdx().has_value()";
}
}

//===----------------------------------------------------------------------===//
// DILexicalBlockAttr, DILexicalBlockFileAttr
//===----------------------------------------------------------------------===//

def DILexicalBlockAttr : DialectAttribute<(attr
  Attr<"DIScopeAttr">:$scope,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$line,
  VarInt:$column,
  OptionalAttribute<"DistinctAttr">:$id
)>;

// Without an `id` (every one but the pass import's distinct ones) as before
// the `id`, so a container without one is written as it was.
let cType = "DILexicalBlockFileAttr" in {
def DILexicalBlockFileAttr : DialectAttribute<(attr
  Attr<"DIScopeAttr">:$scope,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$discriminator
)> {
  let cBuilder = "$_resultType::get(context, $_args, DistinctAttr())";
  let printerPredicate = "!$_val.getId()";
}

def DILexicalBlockFileWithIdAttr : DialectAttribute<(attr
  Attr<"DIScopeAttr">:$scope,
  OptionalAttribute<"DIFileAttr">:$file,
  VarInt:$discriminator,
  Attr<"DistinctAttr">:$id
)> {
  let printerPredicate = "$_val.getId()";
}
}

//===----------------------------------------------------------------------===//
// DINamespaceAttr
//===----------------------------------------------------------------------===//

def DINamespaceAttr : DialectAttribute<(attr
  OptionalAttribute<"StringAttr">:$name,
  OptionalAttribute<"DIScopeAttr">:$scope,
  Bool:$exportSymbols
)>;

//===----------------------------------------------------------------------===//
// DISubrangeAttr
//===----------------------------------------------------------------------===//

def DISubrangeAttr : DialectAttribute<(attr
  OptionalAttribute<"Attribute">:$count,
  OptionalAttribute<"Attribute">:$lowerBound,
  OptionalAttribute<"Attribute">:$upperBound,
  OptionalAttribute<"Attribute">:$stride
)>;

//===----------------------------------------------------------------------===//
// LoopAnnotationAttr
//===----------------------------------------------------------------------===//

def LoopAnnotationAttr : DialectAttribute<(attr
  OptionalAttribute<"BoolAttr">:$disableNonforced,
  OptionalAttribute<"LoopVectorizeAttr">:$vectorize,
  OptionalAttribute<"LoopInterleaveAttr">:$interleave,
  OptionalAttribute<"LoopUnrollAttr">:$unroll,
  OptionalAttribute<"LoopUnrollAndJamAttr">:$unrollAndJam,
  OptionalAttribute<"LoopLICMAttr">:$licm,
  OptionalAttribute<"LoopDistributeAttr">:$distribute,
  OptionalAttribute<"LoopPipelineAttr">:$pipeline,
  OptionalAttribute<"LoopPeeledAttr">:$peeled,
  OptionalAttribute<"LoopUnswitchAttr">:$unswitch,
  OptionalAttribute<"BoolAttr">:$mustProgress,
  OptionalAttribute<"BoolAttr">:$isVectorized,
  OptionalAttribute<"IntegerAttr">:$codeAlign,
  OptionalAttribute<"LocationAttr">:$startLoc,
  OptionalAttribute<"LocationAttr">:$endLoc,
  OptionalArrayRef<"AccessGroupAttr">:$parallelAccesses,
  // Appended, not prepended: these are decoded positionally, so a new field in
  // the middle would change how every later one reads.
  OptionalAttribute<"DistinctAttr">:$id,
  OptionalAttribute<"IntegerAttr">:$estimatedTripCount
)>;

//===----------------------------------------------------------------------===//
// Attributes & Types with custom bytecode handling.
//===----------------------------------------------------------------------===//

// All the attributes with custom bytecode handling.
def LLVMDialectAttributes : DialectAttributes<"LLVM"> {
  let elems = [
    AliasScopeDomainAttr,
    AliasScopeAttr,
    DIBasicTypeAttr,
    DICompileUnitAttr,
    DICompositeTypeAttr,
    DIDerivedTypeAttr,
    DIExpressionElemAttr,
    DIExpressionAttr,
    DIFileAttr,
    DIGlobalVariableAttr,
    DIGlobalVariableExpressionAttr,
    DIImportedEntityAttr,
    DILabelAttr,
    DILexicalBlockAttr,
    DILexicalBlockFileAttr,
    DILocalVariableAttr,
    DINamespaceAttr,
    DISubprogramAttr,
    DISubrangeAttr,
    DISubroutineTypeAttr,
    LoopAnnotationAttr,
    DIEnumeratorAttr,
    DITemplateTypeParameterAttr,
    DITemplateValueParameterAttr,
    DICompileUnitListsAttr,
    DILexicalBlockFileWithIdAttr,
    DITemplateValueParameterWithIdAttr,
    DIGlobalVariableWithIdentityAttr,
    DICompositeTypeWithEnumKindAttr,
    DILabelWithLLVM22FieldsAttr
    // Referenced attributes currently missing support:
    // AccessGroupAttr, LoopVectorizeAttr, LoopInterleaveAttr, LoopUnrollAttr,
    // LoopUnrollAndJamAttr, LoopLICMAttr, LoopDistributeAttr, LoopPipelineAttr,
    // LoopPeeledAttr, LoopUnswitchAttr
  ];
}

def LLVMDialectTypes : DialectTypes<"LLVM"> {
  let elems = [];
}

#endif // LLVM_DIALECT_BYTECODE
