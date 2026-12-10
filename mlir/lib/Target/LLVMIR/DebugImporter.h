//===- DebugImporter.h - LLVM to MLIR Debug conversion -------*- C++ -*----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the translation between LLVMIR debug information and
// the corresponding MLIR representation.
//
//===----------------------------------------------------------------------===//

#ifndef MLIR_LIB_TARGET_LLVMIR_DEBUGIMPORTER_H_
#define MLIR_LIB_TARGET_LLVMIR_DEBUGIMPORTER_H_

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/Support/CyclicReplacerCache.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include <functional>

namespace mlir {
class Operation;

namespace LLVM {
class LLVMFuncOp;

namespace detail {

class DebugImporter {
public:
  /// `getSymbolName` returns the symbol name the import gives a global.
  DebugImporter(ModuleOp mlirModule,
                std::function<StringRef(llvm::GlobalValue *)> getSymbolName,
                bool dropDICompositeTypeElements,
                bool flatCompositeTypes = false, bool compactLocations = false,
                bool passImport = false);

  /// With flat composite types, translates in full each composite type that a
  /// translation so far named, and each one those name, and returns them, each
  /// with its recId. Without, returns nothing.
  SmallVector<Attribute> translateCompositeTypes();

  /// Translates the given LLVM debug location to an MLIR location.
  Location translateLoc(llvm::DILocation *loc);

  /// Translates the LLVM DWARF expression metadata to MLIR.
  DIExpressionAttr translateExpression(llvm::DIExpression *node);

  /// Translates the LLVM DWARF global variable expression metadata to MLIR.
  DIGlobalVariableExpressionAttr
  translateGlobalVariableExpression(llvm::DIGlobalVariableExpression *node);

  /// Translates the debug information for the given function into a Location.
  /// Returns UnknownLoc if `func` has no debug information attached to it.
  Location translateFuncLocation(llvm::Function *func);

  /// Translates the given LLVM debug metadata to MLIR.
  DINodeAttr translate(llvm::DINode *node);

  /// Translates the nodes of a list, leaving out any that do not translate.
  SmallVector<DINodeAttr> translateNodes(llvm::MDTuple *nodes);

  /// The scope an imported entity without one gets while the entities of a
  /// compile unit translate: the unit's file. Null outside that.
  void setImportScope(llvm::DIFile *file) { importScope = file; }

  /// The globals the template value parameters translated so far name.
  const SetVector<StringAttr> &getTemplateValueGlobals() const {
    return templateValueGlobals;
  }

  /// Translates the given LLVM assignment-tracking identity. Not part of the
  /// `DINode` dispatch above: `llvm::DIAssignID` derives from `MDNode`.
  DIAssignIDAttr translate(llvm::DIAssignID *node);

  /// Infers the metadata type and translates it to MLIR.
  template <typename DINodeT>
  auto translate(DINodeT *node) {
    // Infer the MLIR type from the LLVM metadata type.
    using MLIRTypeT = decltype(translateImpl(node));
    return cast_or_null<MLIRTypeT>(
        translate(static_cast<llvm::DINode *>(node)));
  }

private:
  SetVector<StringAttr> templateValueGlobals;
  /// Translates the given LLVM debug metadata to the corresponding attribute.
  DIBasicTypeAttr translateImpl(llvm::DIBasicType *node);
  DICompileUnitAttr translateImpl(llvm::DICompileUnit *node);
  DICompositeTypeAttr translateImpl(llvm::DICompositeType *node);
  DIDerivedTypeAttr translateImpl(llvm::DIDerivedType *node);
  DIEnumeratorAttr translateImpl(llvm::DIEnumerator *node);
  DITemplateTypeParameterAttr
  translateImpl(llvm::DITemplateTypeParameter *node);
  DITemplateValueParameterAttr
  translateImpl(llvm::DITemplateValueParameter *node);
  DIStringTypeAttr translateImpl(llvm::DIStringType *node);
  DIFileAttr translateImpl(llvm::DIFile *node);
  DILabelAttr translateImpl(llvm::DILabel *node);
  DILexicalBlockAttr translateImpl(llvm::DILexicalBlock *node);
  DILexicalBlockFileAttr translateImpl(llvm::DILexicalBlockFile *node);
  DIGlobalVariableAttr translateImpl(llvm::DIGlobalVariable *node);
  DILocalVariableAttr translateImpl(llvm::DILocalVariable *node);
  DIVariableAttr translateImpl(llvm::DIVariable *node);
  DIModuleAttr translateImpl(llvm::DIModule *node);
  DINamespaceAttr translateImpl(llvm::DINamespace *node);
  DIImportedEntityAttr translateImpl(llvm::DIImportedEntity *node);
  DIScopeAttr translateImpl(llvm::DIScope *node);
  DISubprogramAttr translateImpl(llvm::DISubprogram *node);
  DISubrangeAttr translateImpl(llvm::DISubrange *node);
  DIGenericSubrangeAttr translateImpl(llvm::DIGenericSubrange *node);
  DICommonBlockAttr translateImpl(llvm::DICommonBlock *node);
  DISubroutineTypeAttr translateImpl(llvm::DISubroutineType *node);
  DITypeAttr translateImpl(llvm::DIType *node);

  /// Constructs a StringAttr from the MDString if it is non-null. Returns a
  /// null attribute otherwise.
  StringAttr getStringAttrOrNull(llvm::MDString *stringNode);

  /// Translates a debug info `annotations` array. Entries that are not a
  /// {MDString, MDString-or-constant-integer} pair are dropped.
  SmallVector<DINodeAttr> translateAnnotations(llvm::DINodeArray annotations);

  /// Get the DistinctAttr used to represent `node` if one was already created
  /// for it, or create a new one if not.
  DistinctAttr getOrCreateDistinctID(llvm::DINode *node);

  /// The id of each distinct call site location an inlined location names.
  DenseMap<llvm::DILocation *, DistinctAttr> inlinedAtIds;

  std::optional<DINodeAttr> createRecSelf(llvm::DINode *node);

  /// The recursive id that names `node`, created on first use. With flat
  /// composite types, a composite type with an ODR identifier is named by the
  /// identifier and its tag, so that every import of the type names it alike.
  Attribute getOrCreateRecId(llvm::DINode *node);

  /// Whether `node` is named by its ODR identifier rather than by an id of
  /// this import.
  bool isNamedByIdentifier(llvm::DINode *node) const;

  /// A mapping between distinct LLVM debug metadata nodes and the corresponding
  /// distinct id attribute.
  DenseMap<llvm::DINode *, DistinctAttr> nodeToDistinctAttr;

  /// A mapping between assignment-tracking identities and their attribute.
  /// `llvm::DIAssignID` is an `MDNode`, not a `DINode`, so it gets its own
  /// cache rather than riding the one above. Sharing matters here more than it
  /// does for the others: assignment tracking works precisely by a store and
  /// its `#dbg_assign` naming the same identity.
  DenseMap<llvm::DIAssignID *, DIAssignIDAttr> assignIDToAttr;

  /// A mapping between DINodes that are recursive, and their assigned recId.
  /// This is kept so that repeated occurrences of the same node can reuse the
  /// same ID and be deduplicated.
  DenseMap<llvm::DINode *, Attribute> nodeToRecId;

  CyclicReplacerCache<llvm::DINode *, DINodeAttr> cache;

  MLIRContext *context;
  ModuleOp mlirModule;
  llvm::DIFile *importScope = nullptr;

  /// Returns the symbol name the import gives a global, which for a nameless
  /// global variable is a generated one.
  std::function<StringRef(llvm::GlobalValue *)> getSymbolName;

  /// An option to control if DICompositeTypes should always be imported without
  /// converting their elements. If set, the option avoids the recursive
  /// traversal of composite type debug information, which can be expensive for
  /// adversarial inputs.
  bool dropDICompositeTypeElements;

  /// Whether a composite type is translated in full only once, as its own
  /// definition, and is otherwise named by a `rec_self` attribute.
  bool flatCompositeTypes;
  /// The composite type whose definition is being translated, until the
  /// translation starts.
  llvm::DICompositeType *definingComposite = nullptr;
  /// The composite types named so far, in the order they were first named.
  llvm::SetVector<llvm::DICompositeType *> namedComposites;
  /// The arrays whose base type is being translated to check it.
  llvm::SmallPtrSet<llvm::DICompositeType *, 4> arraysBeingChecked;

  /// Whether locations carry only what the export reads.
  bool compactLocations;

  /// The pass import (ModuleImport's `passImport`): a distinct
  /// DILexicalBlockFile keeps its identity (an `id`), and the import keeps
  /// `ptr undef` template values and the globals template value parameters
  /// name.
  bool passImport;
};

} // namespace detail
} // namespace LLVM
} // namespace mlir

#endif // MLIR_LIB_TARGET_LLVMIR_DEBUGIMPORTER_H_
