//===- DebugTranslation.h - MLIR to LLVM Debug conversion -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the translation between an MLIR debug information and
// the corresponding LLVMIR representation.
//
//===----------------------------------------------------------------------===//

#ifndef MLIR_LIB_TARGET_LLVMIR_DEBUGTRANSLATION_H_
#define MLIR_LIB_TARGET_LLVMIR_DEBUGTRANSLATION_H_

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Location.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/DIBuilder.h"
#include "llvm/IR/TrackingMDRef.h"

namespace mlir {
class Operation;

namespace LLVM {
class LLVMFuncOp;

namespace detail {
class DebugTranslation {
public:
  DebugTranslation(Operation *module, llvm::Module &llvmModule);

  /// Adds the necessary module flags to the module, if not yet present.
  void addModuleFlagsIfNotPresent();

  /// Translate the given location to an llvm debug location.
  llvm::DILocation *translateLoc(Location loc, llvm::DILocalScope *scope);

  /// Translates the given DWARF expression metadata to to LLVM.
  llvm::DIExpression *translateExpression(LLVM::DIExpressionAttr attr);

  /// The node translated for `attr`: for a distinct ID, for the attribute
  /// that carries it; if any.
  llvm::MDNode *lookupNode(Attribute attr) const {
    if (auto id = dyn_cast<DistinctAttr>(attr)) {
      auto it = distinctAttrToNode.find(id);
      return it == distinctAttrToNode.end() ? nullptr : it->second.get();
    }
    auto it = attrToNode.find(attr);
    return it == attrToNode.end()
               ? nullptr
               : dyn_cast_or_null<llvm::MDNode>(it->second.get());
  }

  /// Translates the given DWARF global variable expression to LLVM.
  llvm::DIGlobalVariableExpression *
  translateGlobalVariableExpression(LLVM::DIGlobalVariableExpressionAttr attr);

  /// Translate the debug information for the given function.
  void translate(LLVMFuncOp func, llvm::Function &llvmFunc);

  /// Translate the given LLVM debug metadata to LLVM.
  llvm::DINode *translate(DINodeAttr attr);

  /// Gives each template value parameter translated before the global it
  /// names that global's address, or no value if the module has no such
  /// global. Call once every function and global has been translated.
  void resolveTemplateValues();

  /// Resolves the cycles of uniqued nodes translated so far.
  void resolvePendingCycles();

  /// Translates the given assignment-tracking identity. Separate from the
  /// `DINodeAttr` dispatch: `llvm::DIAssignID` derives from `MDNode`, not
  /// `DINode`.
  llvm::DIAssignID *translate(DIAssignIDAttr attr);

  /// Translate the given derived LLVM debug metadata to LLVM.
  template <typename DIAttrT>
  auto translate(DIAttrT attr) {
    // Infer the LLVM type from the attribute type.
    using LLVMTypeT = std::remove_pointer_t<decltype(translateImpl(attr))>;
    return cast_or_null<LLVMTypeT>(translate(DINodeAttr(attr)));
  }

  /// `translateModuleToLLVMIR`'s `movedPassTranslation`.
  bool movedPassTranslation = false;
  /// When set, the member declarations of ODR types translated, in the order
  /// their nodes were made: the LLVM context unifies such a declaration with
  /// the first one of its scope and name (llvm::MDNodeSubsetEqualImpl), so
  /// the first one made names the others (`llvm.di_record_odr_members`).
  std::vector<Attribute> *odrMembersMade = nullptr;
  /// The compile units whose globals list a record replaced
  /// (`addCompileUnitLists` under `movedPassTranslation`).
  llvm::SmallPtrSet<llvm::DICompileUnit *, 8> globalsRecorded;

private:
  /// Translate the given location to an llvm debug location with the given
  /// scope and inlinedAt parameters.
  llvm::DILocation *translateLoc(Location loc, llvm::DILocalScope *scope,
                                 llvm::DILocation *inlinedAt);

  /// Create an llvm debug file for the given file path.
  llvm::DIFile *translateFile(StringRef fileName);

  /// Translate the given attribute to the corresponding llvm debug metadata.
  llvm::DIType *translateImpl(DINullTypeAttr attr);
  llvm::DIBasicType *translateImpl(DIBasicTypeAttr attr);
  llvm::DICompileUnit *translateImpl(DICompileUnitAttr attr);
  llvm::DICompositeType *translateImpl(DICompositeTypeAttr attr);
  llvm::DIDerivedType *translateImpl(DIDerivedTypeAttr attr);
  llvm::DIEnumerator *translateImpl(DIEnumeratorAttr attr);
  llvm::DITemplateTypeParameter *
  translateImpl(DITemplateTypeParameterAttr attr);
  llvm::DITemplateValueParameter *
  translateImpl(DITemplateValueParameterAttr attr);
  llvm::DIStringType *translateImpl(DIStringTypeAttr attr);
  llvm::DIFile *translateImpl(DIFileAttr attr);
  llvm::DIImportedEntity *translateImpl(DIImportedEntityAttr attr);
  llvm::DILabel *translateImpl(DILabelAttr attr);
  llvm::DILexicalBlock *translateImpl(DILexicalBlockAttr attr);
  llvm::DILexicalBlockFile *translateImpl(DILexicalBlockFileAttr attr);
  llvm::DILocalScope *translateImpl(DILocalScopeAttr attr);
  llvm::DILocalVariable *translateImpl(DILocalVariableAttr attr);
  llvm::DIGlobalVariable *translateImpl(DIGlobalVariableAttr attr);
  llvm::DIVariable *translateImpl(DIVariableAttr attr);
  llvm::DIModule *translateImpl(DIModuleAttr attr);
  llvm::DINamespace *translateImpl(DINamespaceAttr attr);
  llvm::DIScope *translateImpl(DIScopeAttr attr);
  llvm::DISubprogram *translateImpl(DISubprogramAttr attr);
  llvm::DIGenericSubrange *translateImpl(DIGenericSubrangeAttr attr);
  llvm::DISubrange *translateImpl(DISubrangeAttr attr);
  llvm::DICommonBlock *translateImpl(DICommonBlockAttr attr);
  llvm::DISubroutineType *translateImpl(DISubroutineTypeAttr attr);
  llvm::DIType *translateImpl(DITypeAttr attr);

  /// Attributes that support self recursion need to implement an additional
  /// method to hook into `translateRecursive`.
  /// - `<temp llvm type> translateTemporaryImpl(<mlir type>)`:
  ///   Create a temporary translation of the DI attr without recursively
  ///   translating any nested DI attrs.
  llvm::DINode *translateRecursive(DIRecursiveTypeAttrInterface attr);

  /// Whether `scope` is in a subprogram of a Rust compile unit.
  bool isInRustSubprogram(DIScopeAttr scope) const;

  /// Translate the given attribute to a temporary llvm debug metadata of the
  /// corresponding type.
  llvm::TempDICompositeType translateTemporaryImpl(DICompositeTypeAttr attr);
  llvm::TempDISubprogram translateTemporaryImpl(DISubprogramAttr attr);

  /// Constructs a string metadata node from the string attribute. Returns
  /// nullptr if `stringAttr` is null or contains and empty string.
  llvm::MDString *getMDStringOrNull(StringAttr stringAttr);

  /// Constructs a tuple metadata node from the `elements`. Returns nullptr if
  /// `elements` is empty.
  llvm::MDTuple *getMDTupleOrNull(ArrayRef<DINodeAttr> elements);

  /// Constructs a DIExpression metadata node from the DIExpressionAttr. Returns
  /// nullptr if `DIExpressionAttr` is null.
  llvm::DIExpression *getExpressionAttrOrNull(DIExpressionAttr attr);

  /// A mapping between mlir location+scope and the corresponding llvm debug
  /// metadata.
  DenseMap<std::tuple<Location, llvm::DILocalScope *, const llvm::DILocation *>,
           llvm::DILocation *>
      locationToLoc;

  /// The distinct call site created for each distinct location id and the
  /// uniqued position it stands for.
  DenseMap<std::pair<DistinctAttr, const llvm::DILocation *>,
           llvm::DILocation *>
      distinctCallSites;

  /// A mapping between debug attribute and the corresponding llvm debug
  /// metadata. A uniqued node translated while a recursive type is still a
  /// placeholder is deleted if replacing the placeholder makes it equal to an
  /// existing node; tracking makes the entry follow the replacement.
  DenseMap<Attribute, llvm::TrackingMDNodeRef> attrToNode;

  /// A mapping between recursive ID and the translated DINode.
  llvm::MapVector<Attribute, llvm::DINode *> recursiveNodeMap;

  /// The subprograms whose recursive translation is in progress, by recId:
  /// what a `rec_self` subprogram in them stands for.
  DenseMap<Attribute, DISubprogramAttr> subprogramsInTranslation;

  /// The module's `llvm.di_composite_types` by recId: the composite types a
  /// `rec_self` attribute names outside their own definition.
  DenseMap<Attribute, DICompositeTypeAttr> compositeTypes;

  /// Uniqued nodes of a recursive translation still in progress, whose cycles
  /// are resolved when it completes. Tracked like `attrToNode`, since one can
  /// be replaced by an equal node before then.
  SmallVector<llvm::TrackingMDNodeRef> unresolvedCycles;

  /// A mapping between a distinct ID and the translated LLVM metadata node.
  /// This helps identify attrs that should translate into the same LLVM debug
  /// node. Tracked like `attrToNode`, for the uniqued composite types it holds.
  DenseMap<DistinctAttr, llvm::TrackingMDNodeRef> distinctAttrToNode;

  /// A mapping between an assignment-tracking identity and its node. One node
  /// per identity, so a store and the `#dbg_assign` describing it come out
  /// sharing it.
  DenseMap<DIAssignIDAttr, llvm::DIAssignID *> assignIDToNode;

  /// A mapping between filename and llvm debug file.
  /// TODO: Change this to DenseMap<Identifier, ...> when we can
  /// access the Identifier filename in FileLineColLoc.
  llvm::StringMap<llvm::DIFile *> fileMap;

  /// A string containing the current working directory of the compiler.
  SmallString<256> currentWorkingDir;

  /// Flag indicating if debug information should be emitted.
  bool debugEmissionIsEnabled;

  /// Debug information fields.
  llvm::Module &llvmModule;

  /// Template value parameters translated before the global they name, and
  /// whether each is distinct.
  struct PendingTemplateValue {
    llvm::TempDITemplateValueParameter placeholder;
    StringAttr global;
    bool distinct;
  };
  SmallVector<PendingTemplateValue> pendingTemplateValues;
  /// The globals whose template value parameters have no value
  /// (`llvm.dbg.dropped_template_value_globals`).
  DenseSet<StringAttr> droppedTemplateValueGlobals;
  llvm::LLVMContext &llvmCtx;
};

} // namespace detail
} // namespace LLVM
} // namespace mlir

#endif // MLIR_LIB_TARGET_LLVMIR_DEBUGTRANSLATION_H_
