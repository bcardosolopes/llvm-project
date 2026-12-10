//===--- CIRDebugTypes.cpp - Classic debug types for ClangIR --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// ClangIR builds the debug info of a module while it lowers CIR to LLVM IR.
// emitCIRClassicDebugTypes replaces the record and enumeration types in that
// debug info with the types CGDebugInfo builds for the same declarations, so
// that their members and the compile units that hold their definitions follow
// the rules of classic CodeGen. The declarations of methods and static data
// members that subprograms and global variables refer to come from CGDebugInfo
// too.
//
//===----------------------------------------------------------------------===//

#include "CGCXXABI.h"
#include "CGDebugInfo.h"
#include "CodeGenModule.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/TrackingMDRef.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/ValueMapper.h"

using namespace clang;
using namespace CodeGen;

static llvm::cl::opt<bool> PrintCIRDebugTypeStats(
    "cir-classic-debug-types-stats", llvm::cl::Hidden,
    llvm::cl::desc("Print how many ClangIR debug types were replaced with the "
                   "types of classic CodeGen, and which were not"));

namespace {

/// Every record and enumeration of the translation unit that is not a
/// template pattern, template instantiations included.
class TagDeclCollector : public RecursiveASTVisitor<TagDeclCollector> {
public:
  bool shouldVisitTemplateInstantiations() const { return true; }
  bool shouldVisitImplicitCode() const { return true; }

  bool VisitTagDecl(TagDecl *D) {
    if (!isa<RecordDecl, EnumDecl>(D) || D->isDependentType() ||
        D->isInvalidDecl())
      return true;
    if (const auto *RD = dyn_cast<CXXRecordDecl>(D);
        RD && RD->isInjectedClassName())
      return true;
    const TagDecl *Key = D->getDefinition();
    if (!Key)
      Key = D->getCanonicalDecl();
    if (Seen.insert(Key).second)
      Decls.push_back(Key);
    return true;
  }

  // Sema records the template arguments as written on an implicit
  // instantiation of a member variable template of a class template, and
  // RecursiveASTVisitor asserts that an implicit instantiation has none.
  // Walk what the visitor would walk: the arguments, the type and the
  // initializer.
  bool TraverseVarTemplateSpecializationDecl(VarTemplateSpecializationDecl *D) {
    const ASTTemplateArgumentListInfo *Args = D->getTemplateArgsAsWritten();
    if (!Args ||
        D->getTemplateSpecializationKind() != TSK_ImplicitInstantiation)
      return RecursiveASTVisitor::TraverseVarTemplateSpecializationDecl(D);
    for (const TemplateArgumentLoc &Arg : Args->arguments())
      if (!TraverseTemplateArgumentLoc(Arg))
        return false;
    if (TypeSourceInfo *TSI = D->getTypeSourceInfo()) {
      if (!TraverseTypeLoc(TSI->getTypeLoc()))
        return false;
    } else if (!TraverseType(D->getType())) {
      return false;
    }
    return TraverseStmt(D->getInit());
  }

  llvm::DenseSet<const TagDecl *> Seen;
  std::vector<const TagDecl *> Decls;
};

bool isTagComposite(const llvm::DICompositeType *Comp) {
  switch (Comp->getTag()) {
  case llvm::dwarf::DW_TAG_structure_type:
  case llvm::dwarf::DW_TAG_class_type:
  case llvm::dwarf::DW_TAG_union_type:
  case llvm::dwarf::DW_TAG_enumeration_type:
    return true;
  default:
    return false;
  }
}

/// Calls `Fn` on every metadata node the module refers to, directly or through
/// other nodes. With `Descend`, only the operands of the nodes it accepts are
/// followed.
void forEachModuleMDNode(
    llvm::Module &M, llvm::function_ref<void(llvm::MDNode *)> Fn,
    llvm::function_ref<bool(const llvm::MDNode *)> Descend = nullptr) {
  llvm::DenseSet<const llvm::MDNode *> Visited;
  llvm::SmallVector<llvm::MDNode *, 64> Worklist;
  auto Push = [&](llvm::Metadata *MD) {
    if (auto *N = llvm::dyn_cast_or_null<llvm::MDNode>(MD))
      if (Visited.insert(N).second)
        Worklist.push_back(N);
  };
  llvm::SmallVector<std::pair<unsigned, llvm::MDNode *>, 4> Attachments;
  auto PushAttachments = [&](auto &Object) {
    Attachments.clear();
    Object.getAllMetadata(Attachments);
    for (auto &[Kind, N] : Attachments)
      Push(N);
  };
  for (llvm::NamedMDNode &NMD : M.named_metadata())
    for (llvm::MDNode *N : NMD.operands())
      Push(N);
  for (llvm::GlobalVariable &GV : M.globals())
    PushAttachments(GV);
  for (llvm::Function &F : M) {
    PushAttachments(F);
    for (llvm::BasicBlock &BB : F)
      for (llvm::Instruction &I : BB) {
        PushAttachments(I);
        Push(I.getDebugLoc().getAsMDNode());
        for (llvm::DbgRecord &DR : I.getDbgRecordRange()) {
          Push(DR.getDebugLoc().getAsMDNode());
          if (auto *DVR = llvm::dyn_cast<llvm::DbgVariableRecord>(&DR))
            Push(DVR->getRawVariable());
          else if (auto *DLR = llvm::dyn_cast<llvm::DbgLabelRecord>(&DR))
            Push(DLR->getLabel());
        }
      }
  }
  while (!Worklist.empty()) {
    llvm::MDNode *N = Worklist.pop_back_val();
    Fn(N);
    if (Descend && !Descend(N))
      continue;
    for (const llvm::MDOperand &Op : N->operands())
      Push(Op.get());
  }
}

/// Remaps the debug metadata of `M` through `Mapper`.
void remapModuleMetadata(llvm::Module &M, llvm::ValueMapper &Mapper) {
  llvm::SmallVector<std::pair<unsigned, llvm::MDNode *>, 4> Attachments;
  auto Remap = [&](auto &Object) {
    Attachments.clear();
    Object.getAllMetadata(Attachments);
    for (auto &[Kind, N] : Attachments) {
      llvm::MDNode *New = Mapper.mapMDNode(*N);
      if (New != N)
        Object.setMetadata(Kind, New);
    }
  };
  if (llvm::NamedMDNode *CUs = M.getNamedMetadata("llvm.dbg.cu"))
    for (unsigned I = 0, E = CUs->getNumOperands(); I != E; ++I)
      CUs->setOperand(I, Mapper.mapMDNode(*CUs->getOperand(I)));
  for (llvm::GlobalVariable &GV : M.globals())
    Remap(GV);
  for (llvm::Function &F : M) {
    Remap(F);
    for (llvm::BasicBlock &BB : F)
      for (llvm::Instruction &I : BB) {
        Remap(I);
        Mapper.remapDbgRecordRange(&M, I.getDbgRecordRange());
      }
  }
}

/// Maps a global of `Scratch` that metadata names to the global of `M` with
/// the same name. A declaration stands in for a global that `M` lacks, unless
/// the global is local to the translation unit: no other object can define
/// it, so the metadata drops the reference, as when a pass deletes a global.
class ScratchGlobalMaterializer final : public llvm::ValueMaterializer {
public:
  ScratchGlobalMaterializer(llvm::Module &Scratch, llvm::Module &M,
                            CodeGenModule &CGM)
      : Scratch(Scratch), M(M), CGM(CGM) {}

  llvm::Value *materialize(llvm::Value *V) override {
    auto *GV = llvm::dyn_cast<llvm::GlobalValue>(V);
    if (!GV)
      return nullptr;
    if (GV->getParent() != &Scratch)
      return GV;
    if (llvm::GlobalValue *Target = M.getNamedValue(GV->getName()))
      return Target;
    if (!GV->hasName() || hasLocalDefinition(*GV))
      return nullptr;
    llvm::GlobalValue::LinkageTypes Linkage =
        GV->hasExternalWeakLinkage() ? llvm::GlobalValue::ExternalWeakLinkage
                                     : llvm::GlobalValue::ExternalLinkage;
    if (auto *Fn = llvm::dyn_cast<llvm::Function>(GV))
      return llvm::Function::Create(Fn->getFunctionType(), Linkage,
                                    Fn->getName(), M);
    return new llvm::GlobalVariable(M, GV->getValueType(), /*isConstant=*/false,
                                    Linkage, /*Initializer=*/nullptr,
                                    GV->getName());
  }

private:
  /// CodeGenModule gives a declaration external linkage, so the linkage of
  /// the definition comes from the declaration that the global stands for.
  bool hasLocalDefinition(const llvm::GlobalValue &GV) const {
    if (GV.hasLocalLinkage())
      return true;
    GlobalDecl GD;
    if (!CGM.lookupRepresentativeDecl(GV.getName(), GD))
      return false;
    if (const auto *VD = dyn_cast<VarDecl>(GD.getDecl()))
      return llvm::GlobalValue::isLocalLinkage(
          CGM.getLLVMLinkageVarDefinition(VD));
    if (isa<FunctionDecl>(GD.getDecl()))
      return llvm::GlobalValue::isLocalLinkage(CGM.getFunctionLinkage(GD));
    return false;
  }

  llvm::Module &Scratch;
  llvm::Module &M;
  CodeGenModule &CGM;
};

} // namespace

namespace clang {
namespace CodeGen {

void emitCIRClassicDebugTypes(
    ASTContext &ASTCtx, DiagnosticsEngine &Diags,
    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> FS,
    const HeaderSearchOptions &HeaderSearchOpts,
    const PreprocessorOptions &PreprocessorOpts,
    const CodeGenOptions &CodeGenOpts, llvm::Module &M,
    const llvm::StringMap<GlobalDecl> &DeclsByMangledName,
    const llvm::DenseSet<const RecordDecl *> &LaidOutRecords) {
  if (!CodeGenOpts.hasReducedDebugInfo())
    return;
  llvm::NamedMDNode *CUs = M.getNamedMetadata("llvm.dbg.cu");
  if (!CUs || CUs->getNumOperands() == 0)
    return;
  auto *CU = llvm::cast<llvm::DICompileUnit>(CUs->getOperand(0));

  // CGDebugInfo makes a compile unit of its own, so give it a module of its
  // own. Types are context-level metadata, so they can move to `M`.
  llvm::Module Scratch(M.getModuleIdentifier(), M.getContext());
  Scratch.setTargetTriple(M.getTargetTriple());
  Scratch.setDataLayout(M.getDataLayout());
  CodeGenOptions Opts = CodeGenOpts;
  Opts.ProfileInstrumentUsePath.clear();
  Opts.ProfileRemappingFile.clear();
  Opts.CoverageMapping = false;
  CodeGenModule CGM(ASTCtx, std::move(FS), HeaderSearchOpts, PreprocessorOpts,
                    Opts, Scratch, Diags);
  CGDebugInfo *DI = CGM.getModuleDebugInfo();
  if (!DI)
    return;

  // ClangIR's record and enumeration types, by line.
  llvm::SmallVector<llvm::DICompositeType *> Composites;
  llvm::DenseMap<unsigned, llvm::SmallVector<llvm::DICompositeType *, 2>>
      CompositesByLine;
  // ClangIR's subprograms, those of functions inlined everywhere included.
  llvm::SmallVector<std::pair<llvm::DISubprogram *, const FunctionDecl *>>
      Subprograms;
  // ClangIR's parameters.
  llvm::SmallVector<std::pair<llvm::DILocalVariable *, llvm::DISubprogram *>>
      LocalVariables;
  forEachModuleMDNode(M, [&](llvm::MDNode *N) {
    if (auto *Comp = llvm::dyn_cast<llvm::DICompositeType>(N)) {
      if (!isTagComposite(Comp))
        return;
      Composites.push_back(Comp);
      if (Comp->getLine() != 0)
        CompositesByLine[Comp->getLine()].push_back(Comp);
    } else if (auto *Var = llvm::dyn_cast<llvm::DILocalVariable>(N)) {
      if (Var->getArg())
        if (llvm::DISubprogram *SP = Var->getScope()->getSubprogram())
          LocalVariables.emplace_back(Var, SP);
    } else if (auto *SP = llvm::dyn_cast<llvm::DISubprogram>(N)) {
      if (!SP->isDefinition() || !SP->isDistinct())
        return;
      StringRef Name = SP->getLinkageName();
      if (Name.empty())
        Name = SP->getName();
      auto It = DeclsByMangledName.find(Name);
      if (It == DeclsByMangledName.end())
        return;
      if (const auto *FD = dyn_cast_or_null<FunctionDecl>(It->second.getDecl()))
        Subprograms.emplace_back(SP, FD);
    }
  });

  // A type local to a function is in the scope of its subprogram.
  for (auto &[SP, FD] : Subprograms) {
    DI->setFunctionScope(FD, SP);
    if (const FunctionDecl *Def = FD->getDefinition())
      DI->setFunctionScope(Def, SP);
  }

  TagDeclCollector Collector;
  Collector.TraverseDecl(ASTCtx.getTranslationUnitDecl());

  // The names a ClangIR type for `TD` can have: CGDebugInfo's, and, for a
  // template specialization, the one without default template arguments.
  llvm::DenseMap<const TagDecl *, std::pair<StringRef, std::string>> NameCache;
  auto NamesOf = [&](const TagDecl *TD) -> std::pair<StringRef, std::string> & {
    auto [It, Inserted] = NameCache.try_emplace(TD);
    if (!Inserted)
      return It->second;
    It->second.first = TD->getName();
    if (const auto *RD = dyn_cast<RecordDecl>(TD)) {
      It->second.first = DI->getRecordName(RD);
      if (isa<ClassTemplateSpecializationDecl>(RD)) {
        PrintingPolicy Policy = ASTCtx.getPrintingPolicy();
        Policy.SplitTemplateClosers = true;
        llvm::raw_string_ostream OS(It->second.second);
        RD->getNameForDiagnostic(OS, Policy, /*Qualified=*/false);
      }
    }
    return It->second;
  };
  auto NameMatches = [&](const llvm::DICompositeType *Comp, const TagDecl *TD) {
    auto &[Name, CIRName] = NamesOf(TD);
    return Comp->getName() == Name ||
           (!CIRName.empty() && Comp->getName() == CIRName);
  };
  // Whether the scopes of `Comp` name the contexts of `TD`. ClangIR can leave
  // out an inline namespace.
  auto ScopeMatches = [&](const llvm::DICompositeType *Comp,
                          const TagDecl *TD) {
    const llvm::DIScope *S = Comp->getScope();
    const DeclContext *DC = TD->getDeclContext();
    while (true) {
      while (DC && (isa<LinkageSpecDecl>(DC) || isa<ExportDecl>(DC)))
        DC = DC->getParent();
      if (!DC || isa<TranslationUnitDecl>(DC))
        return !S || isa<llvm::DICompileUnit, llvm::DIFile>(S);
      // ClangIR can leave out the scope of a type.
      if (!S)
        return true;
      if (const auto *NS = dyn_cast<NamespaceDecl>(DC)) {
        const auto *DNS = dyn_cast_or_null<llvm::DINamespace>(S);
        if (DNS && DNS->getName() == NS->getName()) {
          S = DNS->getScope();
        } else if (!NS->isInline()) {
          return false;
        }
        DC = DC->getParent();
        continue;
      }
      if (const auto *RD = dyn_cast<RecordDecl>(DC)) {
        const auto *Parent = dyn_cast<llvm::DICompositeType>(S);
        if (!Parent || !NameMatches(Parent, RD))
          return false;
        S = Parent->getScope();
        DC = DC->getParent();
        continue;
      }
      // A type local to a function.
      return true;
    }
  };

  // The identifier CGDebugInfo gives the type of `TD` when the type has
  // linkage, and the same mangled name for one without.
  MangleContext &Mangler = CGM.getCXXABI().getMangleContext();
  llvm::DenseMap<const TagDecl *, std::string> IdentifierCache;
  auto IdentifierOf = [&](const TagDecl *TD) -> StringRef {
    auto [It, Inserted] = IdentifierCache.try_emplace(TD);
    if (Inserted && ASTCtx.getLangOpts().CPlusPlus) {
      llvm::raw_string_ostream OS(It->second);
      Mangler.mangleCXXRTTIName(ASTCtx.getCanonicalTagType(TD), OS);
    }
    return It->second;
  };

  // Match each ClangIR type to the declaration with its name, file and line,
  // and with its scopes if the name, file and line leave more than one. A
  // type still left with more than one is not replaced.
  llvm::MapVector<llvm::DICompositeType *,
                  llvm::SmallVector<const TagDecl *, 1>>
      Candidates;
  llvm::DenseMap<llvm::DICompositeType *, const TagDecl *> Identified;
  for (const TagDecl *TD : Collector.Decls) {
    llvm::SmallVector<SourceLocation, 2> Locs;
    llvm::SmallVector<unsigned, 2> Lines;
    for (const TagDecl *Redecl : TD->redecls())
      if (unsigned Line = DI->getDeclLine(Redecl->getLocation());
          !llvm::is_contained(Lines, Line)) {
        Lines.push_back(Line);
        Locs.push_back(Redecl->getLocation());
      }
    for (auto [Line, Loc] : llvm::zip(Lines, Locs)) {
      auto It = CompositesByLine.find(Line);
      if (It == CompositesByLine.end())
        continue;
      StringRef File;
      for (llvm::DICompositeType *Comp : It->second) {
        if ((Comp->getTag() == llvm::dwarf::DW_TAG_enumeration_type) !=
            isa<EnumDecl>(TD))
          continue;
        // An identifier decides alone: ClangIR can give such a type a name
        // and a file of its own.
        if (StringRef Id = Comp->getIdentifier(); !Id.empty()) {
          if (Id == IdentifierOf(TD))
            Identified[Comp] = TD;
          continue;
        }
        if (!NameMatches(Comp, TD))
          continue;
        if (File.empty())
          File = DI->getDeclFile(Loc)->getFilename();
        if (llvm::sys::path::filename(Comp->getFilename()) !=
            llvm::sys::path::filename(File))
          continue;
        auto &Decls = Candidates[Comp];
        if (!llvm::is_contained(Decls, TD))
          Decls.push_back(TD);
      }
    }
  }
  // A type with an identifier but at a line no declaration of its type is at.
  llvm::SmallVector<llvm::DICompositeType *> Unidentified;
  for (llvm::DICompositeType *Comp : Composites)
    if (!Comp->getIdentifier().empty() && !Identified.contains(Comp))
      Unidentified.push_back(Comp);
  if (!Unidentified.empty()) {
    llvm::StringMap<const TagDecl *> DeclsByIdentifier;
    for (const TagDecl *TD : Collector.Decls)
      if (StringRef Id = IdentifierOf(TD); !Id.empty())
        DeclsByIdentifier.try_emplace(Id, TD);
    for (llvm::DICompositeType *Comp : Unidentified)
      if (const TagDecl *TD = DeclsByIdentifier.lookup(Comp->getIdentifier());
          TD && (Comp->getTag() == llvm::dwarf::DW_TAG_enumeration_type) ==
                    isa<EnumDecl>(TD))
        Identified[Comp] = TD;
  }

  llvm::MapVector<llvm::DICompositeType *, const TagDecl *> DeclOfComposite;
  llvm::DenseSet<llvm::DICompositeType *> Ambiguous;
  for (llvm::DICompositeType *Comp : Composites)
    if (const TagDecl *TD = Identified.lookup(Comp))
      DeclOfComposite[Comp] = TD;
  for (auto &[Comp, Decls] : Candidates) {
    if (Decls.size() > 1)
      llvm::erase_if(
          Decls, [&](const TagDecl *TD) { return !ScopeMatches(Comp, TD); });
    if (Decls.size() > 1)
      llvm::erase_if(Decls, [&](const TagDecl *TD) {
        // An enumeration counts as laid out with the record it is in.
        const auto *RD = dyn_cast<RecordDecl>(TD);
        if (!RD)
          RD = dyn_cast<RecordDecl>(TD->getDeclContext());
        return RD && !LaidOutRecords.contains(RD);
      });
    if (Decls.size() == 1)
      DeclOfComposite[Comp] = Decls.front();
    else
      Ambiguous.insert(Comp);
  }

  // A ClangIR type that the name, file and line leave unmatched or
  // ambiguous is often the type of a field, a base, a variable or a
  // parameter whose declaration is known. Follow those from what is matched.
  llvm::SmallVector<std::pair<llvm::DICompositeType *, const TagDecl *>>
      Worklist(DeclOfComposite.begin(), DeclOfComposite.end());
  auto Assign = [&](llvm::DICompositeType *Comp, const TagDecl *TD) {
    if (const TagDecl *Def = TD->getDefinition())
      TD = Def;
    if (!DeclOfComposite.try_emplace(Comp, TD).second)
      return;
    Ambiguous.erase(Comp);
    Worklist.emplace_back(Comp, TD);
  };
  // Walks `Ty` and `QT` in step through typedefs, qualifiers, pointers,
  // references and arrays, and assigns the record or enumeration it reaches.
  auto Follow = [&](const llvm::DIType *Ty, QualType QT) {
    while (Ty && !QT.isNull()) {
      QT = QT.getCanonicalType();
      if (const auto *Derived = llvm::dyn_cast<llvm::DIDerivedType>(Ty)) {
        switch (Derived->getTag()) {
        case llvm::dwarf::DW_TAG_typedef:
        case llvm::dwarf::DW_TAG_const_type:
        case llvm::dwarf::DW_TAG_volatile_type:
        case llvm::dwarf::DW_TAG_restrict_type:
        case llvm::dwarf::DW_TAG_atomic_type:
          break;
        case llvm::dwarf::DW_TAG_pointer_type:
        case llvm::dwarf::DW_TAG_reference_type:
        case llvm::dwarf::DW_TAG_rvalue_reference_type:
          if (!QT->isPointerType() && !QT->isReferenceType())
            return;
          QT = QT->getPointeeType();
          break;
        default:
          return;
        }
        Ty = Derived->getBaseType();
        continue;
      }
      const auto *Comp = llvm::dyn_cast<llvm::DICompositeType>(Ty);
      if (!Comp)
        return;
      if (Comp->getTag() == llvm::dwarf::DW_TAG_array_type) {
        const ArrayType *AT = ASTCtx.getAsArrayType(QT);
        if (!AT)
          return;
        QT = AT->getElementType();
        Ty = Comp->getBaseType();
        continue;
      }
      if (!isTagComposite(Comp))
        return;
      if (const TagDecl *TD = QT->getAsTagDecl();
          TD && !TD->isDependentType() &&
          (Comp->getTag() == llvm::dwarf::DW_TAG_enumeration_type) ==
              isa<EnumDecl>(TD))
        Assign(const_cast<llvm::DICompositeType *>(Comp), TD);
      return;
    }
  };
  auto FollowSubprogram = [&](const llvm::DISubprogram *SP,
                              const FunctionDecl *FD) {
    llvm::DISubroutineType *SPType = SP->getType();
    const auto *Proto = FD->getType()->getAs<FunctionProtoType>();
    if (!SPType || !Proto)
      return;
    llvm::DITypeRefArray Types = SPType->getTypeArray();
    if (Types.size() == 0)
      return;
    Follow(Types[0], Proto->getReturnType());
    unsigned First = 1;
    if (const auto *MD = dyn_cast<CXXMethodDecl>(FD);
        MD && MD->isImplicitObjectMemberFunction())
      ++First;
    for (unsigned I = 0, E = Proto->getNumParams();
         I != E && First + I < Types.size(); ++I)
      Follow(Types[First + I], Proto->getParamType(I));
  };
  for (auto &[SP, FD] : Subprograms)
    FollowSubprogram(SP, FD);
  llvm::DenseMap<const llvm::DISubprogram *, const FunctionDecl *> DeclOfSP(
      Subprograms.begin(), Subprograms.end());
  for (auto &[Var, SP] : LocalVariables) {
    const FunctionDecl *FD = DeclOfSP.lookup(SP);
    if (!FD)
      continue;
    if (unsigned Arg = Var->getArg()) {
      unsigned Index = Arg - 1;
      if (const auto *MD = dyn_cast<CXXMethodDecl>(FD);
          MD && MD->isImplicitObjectMemberFunction()) {
        if (Index == 0)
          continue;
        --Index;
      }
      if (Index < FD->getNumParams())
        Follow(Var->getType(), FD->getParamDecl(Index)->getType());
    }
  }
  for (llvm::GlobalVariable &GV : M.globals()) {
    llvm::SmallVector<llvm::DIGlobalVariableExpression *, 2> Exprs;
    GV.getDebugInfo(Exprs);
    auto It = DeclsByMangledName.find(GV.getName().split(".__uniq.").first);
    if (Exprs.empty() || It == DeclsByMangledName.end())
      continue;
    if (const auto *VD = dyn_cast_or_null<VarDecl>(It->second.getDecl()))
      for (llvm::DIGlobalVariableExpression *GVE : Exprs)
        if (const llvm::DIGlobalVariable *Var = GVE->getVariable())
          Follow(Var->getType(), VD->getType());
  }
  while (!Worklist.empty()) {
    auto [Comp, TD] = Worklist.pop_back_val();
    const auto *RD = dyn_cast<RecordDecl>(TD);
    if (!RD || !RD->isCompleteDefinition())
      continue;
    const auto *CXXRD = dyn_cast<CXXRecordDecl>(RD);
    for (const llvm::DINode *Element : Comp->getElements()) {
      const auto *Member = llvm::dyn_cast_or_null<llvm::DIDerivedType>(Element);
      if (!Member)
        continue;
      if (Member->getTag() == llvm::dwarf::DW_TAG_member &&
          !Member->isStaticMember() && !Member->getName().empty()) {
        for (const FieldDecl *Field : RD->fields())
          if (Field->getName() == Member->getName()) {
            Follow(Member->getBaseType(), Field->getType());
            break;
          }
      } else if (Member->getTag() == llvm::dwarf::DW_TAG_inheritance && CXXRD) {
        // The base whose record has the name of the base type.
        const auto *Base = llvm::dyn_cast_or_null<llvm::DICompositeType>(
            Member->getBaseType());
        if (!Base)
          continue;
        const CXXRecordDecl *Found = nullptr;
        unsigned Count = 0;
        for (const CXXBaseSpecifier &Spec : CXXRD->bases())
          if (const CXXRecordDecl *BaseDecl =
                  Spec.getType()->getAsCXXRecordDecl();
              BaseDecl && NameMatches(Base, BaseDecl)) {
            Found = BaseDecl;
            ++Count;
          }
        if (Count == 1)
          Assign(const_cast<llvm::DICompositeType *>(Base), Found);
      }
    }
  }

  // Tell CGDebugInfo what classic CodeGen would have told it while emitting
  // this module: which vtables, explicit instantiations, method definitions
  // and static data member definitions it has.
  llvm::SmallVector<llvm::DIGlobalVariableExpression *, 2> GVEs;
  for (const TagDecl *TD : Collector.Decls) {
    const auto *RD = dyn_cast<CXXRecordDecl>(TD);
    if (!RD || !RD->isCompleteDefinition())
      continue;
    if (const auto *Spec = dyn_cast<ClassTemplateSpecializationDecl>(RD))
      if (Spec->getSpecializationKind() == TSK_ExplicitInstantiationDefinition)
        DI->completeTemplateDefinition(*Spec);
    if (!RD->isDynamicClass())
      continue;
    llvm::SmallString<128> VTableName;
    llvm::raw_svector_ostream OS(VTableName);
    Mangler.mangleCXXVTable(RD, OS);
    llvm::GlobalVariable *VTable = M.getGlobalVariable(VTableName, true);
    if (!VTable || !VTable->hasInitializer())
      continue;
    DI->completeClassData(RD);
    GVEs.clear();
    VTable->getDebugInfo(GVEs);
    if (GVEs.empty())
      DI->emitVTableSymbol(VTable, RD);
  }

  llvm::SmallVector<std::pair<llvm::DISubprogram *, llvm::TrackingMDNodeRef>>
      MethodDecls;
  for (auto &[SP, FD] : Subprograms)
    if (const auto *MD = dyn_cast<CXXMethodDecl>(FD))
      if (llvm::DISubprogram *Decl = DI->getMethodDeclaration(MD))
        MethodDecls.emplace_back(SP, llvm::TrackingMDNodeRef(Decl));

  // The type of each global variable, and the declaration of a static data
  // member, as CGDebugInfo describes them.
  struct GlobalVarInfo {
    llvm::DIGlobalVariable *Var;
    llvm::TrackingMDNodeRef Type;
    llvm::TrackingMDNodeRef Member;
  };
  llvm::SmallVector<GlobalVarInfo> GlobalVars;
  for (llvm::GlobalVariable &GV : M.globals()) {
    GVEs.clear();
    GV.getDebugInfo(GVEs);
    if (GVEs.empty())
      continue;
    // UniqueInternalLinkageNames suffixes the name of an internal global.
    auto It = DeclsByMangledName.find(GV.getName().split(".__uniq.").first);
    if (It == DeclsByMangledName.end())
      continue;
    const auto *VD = dyn_cast_or_null<VarDecl>(It->second.getDecl());
    if (!VD)
      continue;
    QualType T = VD->getType();
    // As CGDebugInfo::collectVarDeclProps does.
    if (T->isIncompleteArrayType())
      T = ASTCtx.getConstantArrayType(
          ASTCtx.getAsArrayType(T)->getElementType(), llvm::APInt(32, 1),
          nullptr, ArraySizeModifier::Normal, 0);
    llvm::DIType *Type = DI->getOrCreateRecordType(T, VD->getLocation());
    llvm::DIDerivedType *Member = DI->getStaticDataMemberDeclaration(VD);
    for (llvm::DIGlobalVariableExpression *GVE : GVEs)
      if (llvm::DIGlobalVariable *Var = GVE->getVariable();
          Var && Var->isDistinct() && Var->getName() == VD->getName())
        GlobalVars.push_back({Var, llvm::TrackingMDNodeRef(Type),
                              llvm::TrackingMDNodeRef(Member)});
  }

  llvm::SmallVector<std::pair<llvm::DICompositeType *, llvm::TrackingMDNodeRef>>
      Types;
  // A ClangIR type that only other replaced types refer to goes away with
  // them, so it needs no classic type. Asking CGDebugInfo for it anyway would
  // make it build, and retain, definitions that classic CodeGen never builds.
  llvm::DenseSet<const llvm::DICompositeType *> Needed;
  auto IsReplaced = [&](const llvm::MDNode *N) {
    const auto *Comp = llvm::dyn_cast<llvm::DICompositeType>(N);
    return Comp &&
           DeclOfComposite.count(const_cast<llvm::DICompositeType *>(Comp));
  };
  forEachModuleMDNode(
      M,
      [&](llvm::MDNode *N) {
        if (IsReplaced(N))
          Needed.insert(llvm::cast<llvm::DICompositeType>(N));
      },
      [&](const llvm::MDNode *N) { return !IsReplaced(N); });
  for (auto &[Comp, TD] : DeclOfComposite)
    if (Needed.contains(Comp))
      Types.emplace_back(
          Comp, llvm::TrackingMDNodeRef(DI->getOrCreateRecordType(
                    ASTCtx.getCanonicalTagType(TD), TD->getLocation())));

  // Resolves the forward declarations CGDebugInfo made into what they became.
  DI->finalize();

  // Move what CGDebugInfo made into `M`: its compile unit becomes ClangIR's,
  // and a global that a template parameter names, directly or through a
  // constant, becomes the one in `M`.
  auto *ScratchCU = llvm::cast<llvm::DICompileUnit>(
      Scratch.getNamedMetadata("llvm.dbg.cu")->getOperand(0));
  llvm::ValueToValueMapTy MoveMap;
  MoveMap.MD()[ScratchCU].reset(CU);
  ScratchGlobalMaterializer Materializer(Scratch, M, CGM);
  llvm::ValueMapper Mover(MoveMap,
                          llvm::RF_ReuseAndMutateDistinctMDs |
                              llvm::RF_IgnoreMissingLocals |
                              llvm::RF_NullMapMissingGlobalValues,
                          /*TypeMapper=*/nullptr, &Materializer);
  auto Move = [&](llvm::TrackingMDNodeRef &Ref) {
    if (Ref)
      Ref.reset(Mover.mapMDNode(*Ref));
  };
  for (auto &[SP, Ref] : MethodDecls)
    Move(Ref);
  for (GlobalVarInfo &Info : GlobalVars) {
    Move(Info.Type);
    Move(Info.Member);
  }
  for (auto &[Comp, Ref] : Types)
    Move(Ref);
  llvm::SmallVector<llvm::Metadata *> Enums(CU->getEnumTypes().begin(),
                                            CU->getEnumTypes().end());
  for (llvm::DICompositeType *Enum : ScratchCU->getEnumTypes())
    Enums.push_back(Mover.mapMDNode(*Enum));
  llvm::SmallVector<llvm::Metadata *> Retained(CU->getRetainedTypes().begin(),
                                               CU->getRetainedTypes().end());
  for (llvm::Metadata *Ty : ScratchCU->getRetainedTypes())
    if (auto *N = llvm::dyn_cast_or_null<llvm::MDNode>(Ty))
      Retained.push_back(Mover.mapMDNode(*N));

  // Point ClangIR's subprograms and global variables at CGDebugInfo's
  // declarations, then replace ClangIR's types everywhere.
  for (auto &[SP, Ref] : MethodDecls)
    if (auto *Decl = llvm::dyn_cast_or_null<llvm::DISubprogram>(Ref.get()))
      SP->replaceDeclaration(Decl);
  for (GlobalVarInfo &Info : GlobalVars) {
    // DIGlobalVariable has no setters; its type is operand 3 and the
    // declaration of a static data member operand 6.
    llvm::MDNode *Var = Info.Var;
    if (Info.Type)
      Var->replaceOperandWith(3, Info.Type.get());
    if (Info.Member)
      Var->replaceOperandWith(6, Info.Member.get());
  }

  llvm::ValueToValueMapTy TypeMap;
  // The vtable symbols CGDebugInfo attached to globals of `M`.
  TypeMap.MD()[ScratchCU].reset(CU);
  unsigned Replaced = 0;
  for (auto &[Comp, Ref] : Types) {
    auto *Ty = llvm::dyn_cast_or_null<llvm::DIType>(Ref.get());
    // A preferred name makes CGDebugInfo answer with a typedef.
    if (auto *Typedef = llvm::dyn_cast_or_null<llvm::DIDerivedType>(Ty))
      if (Typedef->getTag() == llvm::dwarf::DW_TAG_typedef)
        Ty = Typedef->getBaseType();
    if (!Ty || Ty == Comp)
      continue;
    TypeMap.MD()[Comp].reset(Ty);
    ++Replaced;
  }
  llvm::ValueMapper TypeMapper(TypeMap, llvm::RF_ReuseAndMutateDistinctMDs |
                                            llvm::RF_IgnoreMissingLocals);
  for (llvm::Metadata *&Enum : Enums)
    if (auto *N = llvm::dyn_cast_or_null<llvm::MDNode>(Enum))
      Enum = TypeMapper.mapMDNode(*N);
  for (llvm::Metadata *&Ty : Retained)
    if (auto *N = llvm::dyn_cast_or_null<llvm::MDNode>(Ty))
      Ty = TypeMapper.mapMDNode(*N);
  remapModuleMetadata(M, TypeMapper);

  // The compile unit lists each enumeration once.
  llvm::SetVector<llvm::Metadata *> UniqueEnums(Enums.begin(), Enums.end());
  llvm::SetVector<llvm::Metadata *> UniqueRetained(Retained.begin(),
                                                   Retained.end());
  auto *FinalCU = llvm::cast<llvm::DICompileUnit>(CUs->getOperand(0));
  llvm::SetVector<llvm::Metadata *> Globals(
      FinalCU->getGlobalVariables().begin(),
      FinalCU->getGlobalVariables().end());
  for (llvm::GlobalVariable &GV : M.globals()) {
    GVEs.clear();
    GV.getDebugInfo(GVEs);
    Globals.insert(GVEs.begin(), GVEs.end());
  }
  FinalCU->replaceGlobalVariables(
      llvm::MDTuple::get(M.getContext(), Globals.getArrayRef()));
  FinalCU->replaceEnumTypes(
      llvm::MDTuple::get(M.getContext(), UniqueEnums.getArrayRef()));
  FinalCU->replaceRetainedTypes(
      llvm::MDTuple::get(M.getContext(), UniqueRetained.getArrayRef()));

  if (PrintCIRDebugTypeStats) {
    llvm::errs() << "cir-classic-debug-types: " << M.getModuleIdentifier()
                 << ": " << Composites.size() << " ClangIR types, " << Replaced
                 << " replaced, " << Ambiguous.size() << " ambiguous, "
                 << MethodDecls.size() << " method declarations, "
                 << GlobalVars.size() << " global variables\n";
    for (llvm::DICompositeType *Comp : Composites)
      if (!DeclOfComposite.contains(Comp))
        llvm::errs() << "cir-classic-debug-types: kept "
                     << (Ambiguous.contains(Comp) ? "ambiguous" : "unmatched")
                     << " '" << Comp->getName() << "' at "
                     << Comp->getFilename() << ":" << Comp->getLine() << "\n";
  }
}

} // namespace CodeGen
} // namespace clang
