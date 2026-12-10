//===- CIRGenDebugInfo.cpp - Debug information written at CIRGen ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "CIRGenDebugInfo.h"

// Classic CodeGen's debug-information builder (clang/lib/CodeGen). Only this
// file includes it, and it includes no other CIRGen header, whose names would
// collide with classic CodeGen's.
#include "CGDebugInfo.h"
#include "CodeGenFunction.h"
#include "CodeGenModule.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/AttrTypeSubElements.h"
#include "mlir/IR/Builders.h"
#include "mlir/Target/LLVMIR/DebugInfoImport.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/Basic/CodeGenOptions.h"
#include "clang/Lex/HeaderSearchOptions.h"
#include "clang/Lex/PreprocessorOptions.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/TrackingMDRef.h"
#include "llvm/Support/VirtualFileSystem.h"

using namespace clang;
using namespace clang::CIRGen;

namespace {
/// On a slot: the indices of the declarations CIRGen recorded for it, until
/// `write` turns them into the slot's attributes.
constexpr llvm::StringLiteral kPendingLocal = "cir.debug_pending_local";
/// On a slot: its variables after the first, which DeclareRecordedLocalsPass
/// declares too.
constexpr llvm::StringLiteral kMoreLocalsAttr = "cir.debug_more_locals";
constexpr llvm::StringLiteral kScopeLineKey = "llvm.di_scope_line";
constexpr llvm::StringLiteral kScopeColumnKey = "llvm.di_scope_column";
constexpr llvm::StringLiteral kScopeChainKey = "llvm.di_scope_chain";
/// On a position: the index of the scope CGDebugInfo had current when CIRGen
/// made it, until `write` scopes the position.
constexpr llvm::StringLiteral kPositionScopeKey = "cir.debug_scope";

/// Tracking references: finalize() can replace a uniqued node that a
/// temporary type made.
struct Declare {
  Declare(llvm::DILocalVariable *variable, llvm::DIExpression *expression,
          llvm::DILocation *location)
      : variable(variable), expression(expression), location(location) {}
  llvm::TypedTrackingMDRef<llvm::DILocalVariable> variable;
  llvm::TypedTrackingMDRef<llvm::DIExpression> expression;
  llvm::TypedTrackingMDRef<llvm::DILocation> location;
};

struct Block {
  unsigned line;
  unsigned column;
  llvm::DILexicalBlockBase *block;
};

/// The options of the classic CodeGenModule that only builds debug
/// information: the compile's, without what makes CodeGenModule read files
/// or record coverage.
CodeGenOptions debugOnlyOptions(const CodeGenOptions &opts) {
  CodeGenOptions copy = opts;
  copy.setProfileUse(llvm::driver::ProfileInstrKind::ProfileNone);
  copy.ProfileInstrumentUsePath.clear();
  copy.ProfileRemappingFile.clear();
  copy.CoverageMapping = false;
  copy.MSSecureHotPatchFunctionsFile.clear();
  copy.MSSecureHotPatchFunctionsList.clear();
  return copy;
}

/// The operand of a `DIGlobalVariable` that holds its linkage name
/// (`DIGlobalVariable::getRawLinkageName`), which has no setter.
constexpr unsigned kGlobalVariableLinkageNameOperand = 5;

/// `name` with each `$_N` of `from` replaced by the one in the same place in
/// `to`, when `name` has the numbers of `from` in the same order, and `from`
/// and `to` differ in nothing else; empty otherwise.
std::string renumberLike(llvm::StringRef name, llvm::StringRef from,
                         llvm::StringRef to) {
  auto split = [](llvm::StringRef text,
                  llvm::SmallVectorImpl<llvm::StringRef> &numbers,
                  llvm::SmallVectorImpl<llvm::StringRef> &rest) {
    while (true) {
      size_t at = text.find("$_");
      if (at == llvm::StringRef::npos) {
        rest.push_back(text);
        return;
      }
      size_t end = at + 2;
      while (end < text.size() && llvm::isDigit(text[end]))
        ++end;
      rest.push_back(text.take_front(at));
      numbers.push_back(text.slice(at, end));
      text = text.drop_front(end);
    }
  };
  llvm::SmallVector<llvm::StringRef> nameNumbers, fromNumbers, toNumbers;
  llvm::SmallVector<llvm::StringRef> nameRest, fromRest, toRest;
  split(name, nameNumbers, nameRest);
  split(from, fromNumbers, fromRest);
  split(to, toNumbers, toRest);
  if (fromRest != toRest || nameNumbers != fromNumbers)
    return {};
  std::string result;
  for (size_t i = 0; i < nameNumbers.size(); ++i)
    result += (nameRest[i] + toNumbers[i]).str();
  result += nameRest.back();
  return result;
}

cir::AllocaOp findAlloca(mlir::Value addr) {
  while (addr) {
    if (auto alloca = addr.getDefiningOp<cir::AllocaOp>())
      return alloca;
    auto cast = addr.getDefiningOp<cir::CastOp>();
    if (!cast)
      return {};
    addr = cast.getSrc();
  }
  return {};
}
} // namespace

struct CIRGenDebugInfo::Impl {
  Impl(ASTContext &astContext, const CodeGenOptions &codeGenOpts,
       DiagnosticsEngine &diags,
       llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> fs,
       const HeaderSearchOptions &headerSearchOpts,
       const PreprocessorOptions &preprocessorOpts,
       llvm::StringRef mainFileName)
      : opts(debugOnlyOptions(codeGenOpts)) {
    // As classic CodeGen's module: named after the main file, with the
    // target's triple and data layout. It holds metadata only.
    const TargetInfo &target = astContext.getTargetInfo();
    module = std::make_unique<llvm::Module>(mainFileName, context);
    module->setTargetTriple(target.getTriple());
    module->setDataLayout(target.getDataLayoutString());
    codegen = std::make_unique<CodeGen::CodeGenModule>(
        astContext, std::move(fs), headerSearchOpts, preprocessorOpts, opts,
        *module, diags);
    di = codegen->getModuleDebugInfo();
    if (di)
      di->setTemplateArgSymbolsByName(true);
  }

  CodeGenOptions opts;
  llvm::LLVMContext context;
  std::unique_ptr<llvm::Module> module;
  std::unique_ptr<CodeGen::CodeGenModule> codegen;
  CodeGen::CGDebugInfo *di = nullptr;

  /// Subprograms by the symbol of their cir.func: definitions, and the
  /// declarations call sites name.
  llvm::StringMap<llvm::TypedTrackingMDRef<llvm::DISubprogram>> definitions;
  llvm::StringMap<llvm::TypedTrackingMDRef<llvm::DISubprogram>> declarations;
  /// Global variable expressions by the symbol of their cir.global.
  llvm::StringMap<llvm::SmallVector<
      llvm::TypedTrackingMDRef<llvm::DIGlobalVariableExpression>, 1>>
      globals;
  /// Functions whose description failed to end (an error in their body):
  /// their descriptions are unbalanced and not written.
  bool unbalanced = false;
  /// Local variable declarations, by the index a slot records.
  std::vector<Declare> locals;
  /// Each function's lexical blocks, by the symbol of its cir.func.
  llvm::StringMap<std::vector<Block>> blocks;
  /// The parameters a function made without a slot declares on its entry
  /// block's arguments, by function symbol: [argument index, declaration].
  llvm::StringMap<llvm::SmallVector<std::pair<unsigned, Declare>>> argValues;
  /// The variable each described global is, by symbol.
  llvm::StringMap<const VarDecl *> globalDecls;
  /// The scopes positions note, by index, and their indices.
  std::vector<llvm::DIScope *> scopes;
  llvm::DenseMap<llvm::DIScope *, unsigned> scopeIndex;
  /// The functions being described, innermost last.
  llvm::SmallVector<std::pair<std::string, llvm::DISubprogram *>, 2> functions;
  bool written = false;

  bool hasVariables() const { return di && opts.hasReducedDebugInfo(); }

  /// As classic CodeGen's EmitParmDecl: the variable of each parameter, which
  /// a coroutine's copy of it takes (CGDebugInfo::EmitDeclare).
  void noteParamVariable(const VarDecl &vd, llvm::DILocalVariable *variable) {
    if (const auto *parm = llvm::dyn_cast<ParmVarDecl>(&vd))
      di->getParamDbgMappings().insert({parm, variable});
  }

  void recordDeclare(cir::AllocaOp alloca, const Declare &declare) {
    mlir::MLIRContext *ctx = alloca.getContext();
    llvm::SmallVector<mlir::Attribute> indices;
    if (auto old = alloca->getAttrOfType<mlir::ArrayAttr>(kPendingLocal))
      indices.append(old.begin(), old.end());
    indices.push_back(
        mlir::IntegerAttr::get(mlir::IntegerType::get(ctx, 64), locals.size()));
    locals.push_back(declare);
    alloca->setAttr(kPendingLocal, mlir::ArrayAttr::get(ctx, indices));
  }
};

CIRGenDebugInfo::CIRGenDebugInfo(
    ASTContext &astContext, const CodeGenOptions &codeGenOpts,
    DiagnosticsEngine &diags,
    llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> fs,
    const HeaderSearchOptions &headerSearchOpts,
    const PreprocessorOptions &preprocessorOpts, llvm::StringRef mainFileName)
    : impl(std::make_unique<Impl>(astContext, codeGenOpts, diags, std::move(fs),
                                  headerSearchOpts, preprocessorOpts,
                                  mainFileName)) {}

CIRGenDebugInfo::~CIRGenDebugInfo() = default;

void CIRGenDebugInfo::beginFunction(GlobalDecl gd, SourceLocation loc,
                                    SourceLocation scopeLoc,
                                    QualType returnType,
                                    llvm::ArrayRef<const VarDecl *> args,
                                    cir::FuncOp fn, bool isThunk) {
  Impl &d = *impl;
  if (!d.di)
    return;
  // As classic StartFunction: the type rebuilt from the argument list, so
  // that implicit parameters such as `this` and the VTT show up.
  llvm::SmallVector<const VarDecl *, 16> argList(args.begin(), args.end());
  QualType fnType = d.di->getFunctionType(
      dyn_cast_or_null<FunctionDecl>(gd.getDecl()), returnType, argList);
  bool reused = false;
  llvm::DISubprogram *sp = d.di->beginFunctionDefinition(
      gd, loc, scopeLoc, fnType,
      {fn.getSymName(), cir::isLocalLinkage(fn.getLinkage())}, isThunk, reused);
  // As classic CodeGen: an earlier definition's subprogram is not attached
  // to a second function.
  if (!reused)
    d.definitions[fn.getSymName()].reset(sp);
  d.functions.emplace_back(fn.getSymName().str(), sp);
}

void CIRGenDebugInfo::endFunction(cir::FuncOp fn) {
  Impl &d = *impl;
  if (!d.di || d.functions.empty())
    return;
  // A function whose body failed to emit returns before its end: the compile
  // fails, and nothing more is described.
  if (d.functions.back().first != fn.getSymName()) {
    d.unbalanced = true;
    return;
  }
  d.di->endFunctionDefinition(d.functions.back().second);
  d.functions.pop_back();
}

void CIRGenDebugInfo::beginLexicalBlock(SourceRange range) {
  Impl &d = *impl;
  if (!d.di || d.functions.empty())
    return;
  llvm::DIScope *before = d.di->getCurrentScope();
  d.di->beginLexicalBlock(range.getBegin());
  llvm::DIScope *after = d.di->getCurrentScope();
  if (auto *block = dyn_cast_or_null<llvm::DILexicalBlock>(after);
      block && after != before)
    d.blocks[d.functions.back().first].push_back(
        {block->getLine(), block->getColumn(), block});
}

void CIRGenDebugInfo::endLexicalBlock(SourceRange range) {
  Impl &d = *impl;
  if (!d.di || d.functions.empty())
    return;
  d.di->endLexicalBlock(range.getEnd());
}

mlir::Location CIRGenDebugInfo::notePositionScope(mlir::Location loc) {
  Impl &d = *impl;
  if (!d.di || d.functions.empty())
    return loc;
  llvm::DIScope *scope = d.di->getCurrentScope();
  if (!scope)
    return loc;
  auto [it, inserted] = d.scopeIndex.try_emplace(scope, d.scopes.size());
  if (inserted)
    d.scopes.push_back(scope);
  mlir::MLIRContext *ctx = loc.getContext();
  auto index =
      mlir::IntegerAttr::get(mlir::IntegerType::get(ctx, 32), it->second);
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc))
    if (auto dict =
            mlir::dyn_cast_or_null<mlir::DictionaryAttr>(fused.getMetadata());
        dict && !dict.contains("llvm.di_atom_group")) {
      mlir::NamedAttrList attrs(dict);
      attrs.set(kPositionScopeKey, index);
      return mlir::FusedLoc::get(fused.getLocations(), attrs.getDictionary(ctx),
                                 ctx);
    }
  mlir::NamedAttrList attrs;
  attrs.set(kPositionScopeKey, index);
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc);
      fused && !fused.getMetadata())
    return mlir::FusedLoc::get(fused.getLocations(), attrs.getDictionary(ctx),
                               ctx);
  return mlir::FusedLoc::get({loc}, attrs.getDictionary(ctx), ctx);
}

void CIRGenDebugInfo::declareLocal(const VarDecl &vd, mlir::Value addr,
                                   bool usePointerValue) {
  Impl &d = *impl;
  if (!d.hasVariables() || d.functions.empty())
    return;
  cir::AllocaOp alloca = findAlloca(addr);
  if (!alloca)
    return;
  d.di->setLocation(vd.getLocation());
  d.di->declareAutoVariable(
      &vd, usePointerValue,
      [&](llvm::DILocalVariable *variable, llvm::DIExpression *expression,
          llvm::DILocation *location) {
        d.recordDeclare(alloca, Declare(variable, expression, location));
      });
}

void CIRGenDebugInfo::declareParam(const VarDecl &vd, mlir::Value addr,
                                   unsigned argNo, bool usePointerValue) {
  Impl &d = *impl;
  if (!d.hasVariables() || d.functions.empty())
    return;
  cir::AllocaOp alloca = findAlloca(addr);
  if (!alloca)
    return;
  d.di->declareArgVariable(
      &vd, argNo, usePointerValue,
      [&](llvm::DILocalVariable *variable, llvm::DIExpression *expression,
          llvm::DILocation *location) {
        d.recordDeclare(alloca, Declare(variable, expression, location));
        d.noteParamVariable(vd, variable);
      });
}

void CIRGenDebugInfo::noteCoroutineParamMoves(
    llvm::ArrayRef<const ParmVarDecl *> params,
    llvm::ArrayRef<const Stmt *> moves) {
  Impl &d = *impl;
  if (!d.di || params.size() != moves.size())
    return;
  for (auto [param, move] : llvm::zip(params, moves))
    d.di->getCoroutineParameterMappings().insert({param, move});
}

void CIRGenDebugInfo::declareParamValue(const VarDecl &vd, cir::FuncOp fn,
                                        unsigned argIndex, unsigned argNo) {
  Impl &d = *impl;
  if (!d.hasVariables() || d.functions.empty())
    return;
  d.di->declareArgVariable(
      &vd, argNo, /*UsePointerValue=*/false,
      [&](llvm::DILocalVariable *variable, llvm::DIExpression *expression,
          llvm::DILocation *location) {
        d.argValues[fn.getSymName()].push_back(
            {argIndex, Declare(variable, expression, location)});
        d.noteParamVariable(vd, variable);
      });
}

void CIRGenDebugInfo::describeGlobal(const VarDecl &vd, cir::GlobalOp global) {
  Impl &d = *impl;
  if (d.di)
    d.globalDecls.try_emplace(global.getSymName(), &vd);
  if (!d.hasVariables())
    return;
  // As classic EmitStaticVarDecl: a static local's scope follows its file.
  if (!d.functions.empty() && vd.isStaticLocal())
    d.di->setLocation(vd.getLocation());
  auto &expressions = d.globals[global.getSymName()];
  d.di->describeGlobalVariable(
      &vd, {global.getSymName(), cir::isLocalLinkage(global.getLinkage())},
      [&](llvm::DIGlobalVariableExpression *expression) {
        expressions.emplace_back(expression);
      });
}

void CIRGenDebugInfo::describeConstant(const ValueDecl &value,
                                       const APValue &init) {
  Impl &d = *impl;
  if (d.hasVariables())
    d.di->EmitGlobalVariable(&value, init);
}

void CIRGenDebugInfo::describeStringLiteral(const StringLiteral &literal,
                                            cir::GlobalOp global) {
  Impl &d = *impl;
  if (!d.di)
    return;
  if (llvm::DIGlobalVariableExpression *expression =
          d.di->describeStringLiteral(&literal))
    d.globals[global.getSymName()].emplace_back(expression);
}

void CIRGenDebugInfo::describeVTable(const CXXRecordDecl &rd,
                                     cir::GlobalOp vtable) {
  Impl &d = *impl;
  if (!d.di)
    return;
  if (llvm::DIGlobalVariableExpression *expression = d.di->describeVTableSymbol(
          &rd, {vtable.getSymName(), cir::isLocalLinkage(vtable.getLinkage())},
          vtable.isDeclarationForLinker()))
    d.globals[vtable.getSymName()].emplace_back(expression);
}

void CIRGenDebugInfo::describeCallee(GlobalDecl callee,
                                     llvm::StringRef calleeSymbol) {
  Impl &d = *impl;
  if (!d.di)
    return;
  const auto *fd = dyn_cast_or_null<FunctionDecl>(callee.getDecl());
  // As classic EmitCall: only when call-site information is emitted.
  if (!fd || fd->hasAttr<NoDebugAttr>() ||
      d.di->getCallSiteRelatedAttrs() == llvm::DINode::FlagZero)
    return;
  // getCallSiteDeclaration describes neither.
  if (fd->isStatic() || fd->isInlined())
    return;
  // A callee with a subprogram already keeps it: a definition's, or the
  // declaration an earlier call made.
  if (d.definitions.count(calleeSymbol) || d.declarations.count(calleeSymbol))
    return;
  CodeGen::CodeGenFunction calleeCGF(*d.codegen);
  calleeCGF.CurGD = callee;
  CodeGen::FunctionArgList args;
  QualType resultType = calleeCGF.BuildFunctionArgList(callee, args);
  if (llvm::DISubprogram *sp = d.di->getCallSiteDeclaration(
          d.di->getFunctionType(fd, resultType, args), callee))
    d.declarations[calleeSymbol].reset(sp);
}

void CIRGenDebugInfo::completeType(const TagDecl *td) {
  Impl &d = *impl;
  if (!d.di)
    return;
  if (const auto *ed = dyn_cast<EnumDecl>(td))
    d.di->completeType(ed);
  else if (const auto *rd = dyn_cast<RecordDecl>(td))
    if (!rd->isDependentType())
      d.di->completeType(rd);
}

void CIRGenDebugInfo::completeRequiredType(const RecordDecl *rd) {
  if (impl->di)
    impl->di->completeRequiredType(rd);
}

void CIRGenDebugInfo::completeClassData(const RecordDecl *rd) {
  if (impl->di)
    impl->di->completeClassData(rd);
}

void CIRGenDebugInfo::completeTemplateDefinition(
    const ClassTemplateSpecializationDecl &sd) {
  if (impl->di)
    impl->di->completeTemplateDefinition(sd);
}

void CIRGenDebugInfo::completeUnusedClass(const CXXRecordDecl &rd) {
  if (impl->di)
    impl->di->completeUnusedClass(rd);
}

void CIRGenDebugInfo::emitAndRetainType(QualType ty) {
  if (impl->di)
    impl->di->EmitAndRetainType(ty);
}

void CIRGenDebugInfo::emitExplicitCastType(QualType ty) {
  if (impl->di)
    impl->di->EmitExplicitCastType(ty);
}

void CIRGenDebugInfo::emitUsingDirective(const UsingDirectiveDecl &ud) {
  if (impl->di)
    impl->di->EmitUsingDirective(ud);
}

void CIRGenDebugInfo::emitUsingDecl(const UsingDecl &ud) {
  if (impl->di)
    impl->di->EmitUsingDecl(ud);
}

void CIRGenDebugInfo::emitUsingEnumDecl(const UsingEnumDecl &ud) {
  if (impl->di)
    impl->di->EmitUsingEnumDecl(ud);
}

void CIRGenDebugInfo::emitNamespaceAlias(const NamespaceAliasDecl &na) {
  if (impl->di)
    impl->di->EmitNamespaceAlias(na);
}

namespace {
/// Writes CIRGen's scope chains as lexical blocks: each position of a
/// function becomes `fused<scope>[position]`, the import's form, where the
/// scope is the lexical block the chain names or the function's subprogram.
class PositionScoper {
public:
  PositionScoper(mlir::LLVM::DIScopeAttr subprogram,
                 llvm::ArrayRef<std::pair<std::pair<unsigned, unsigned>,
                                          mlir::LLVM::DIScopeAttr>>
                     blocks,
                 std::function<mlir::LLVM::DIScopeAttr(unsigned)> noted)
      : subprogram(subprogram), noted(std::move(noted)) {
    // Of two blocks at one position, the inner one: classic CodeGen's
    // ConditionScope opens inside ForScope at the statement's start.
    for (const auto &[key, block] : blocks)
      blockAt[key] = block;
  }

  mlir::Location scope(mlir::Location loc) {
    auto it = cache.find(loc);
    if (it != cache.end())
      return it->second;
    mlir::Location result = compute(loc);
    cache.try_emplace(loc, result);
    return result;
  }

private:
  mlir::LLVM::DIScopeAttr scopeOfChain(mlir::DictionaryAttr dict) {
    if (auto chain = dict.getAs<mlir::ArrayAttr>(kScopeChainKey))
      for (unsigned i = 0; i + 1 < chain.size(); i += 2) {
        auto line = mlir::dyn_cast<mlir::IntegerAttr>(chain[i]);
        auto column = mlir::dyn_cast<mlir::IntegerAttr>(chain[i + 1]);
        if (!line || !column)
          continue;
        auto found = blockAt.find({static_cast<unsigned>(line.getInt()),
                                   static_cast<unsigned>(column.getInt())});
        if (found != blockAt.end())
          return found->second;
      }
    return subprogram;
  }

  mlir::Location compute(mlir::Location loc) {
    mlir::MLIRContext *ctx = loc.getContext();
    if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
      mlir::Attribute metadata = fused.getMetadata();
      auto dict = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(metadata);
      if (dict &&
          (dict.contains(kScopeLineKey) || dict.contains(kPositionScopeKey))) {
        mlir::LLVM::DIScopeAttr scope;
        if (auto index = dict.getAs<mlir::IntegerAttr>(kPositionScopeKey))
          scope = noted(index.getInt());
        if (!scope)
          scope = scopeOfChain(dict);
        mlir::NamedAttrList rest;
        for (mlir::NamedAttribute entry : dict)
          if (entry.getName() != kScopeLineKey &&
              entry.getName() != kScopeColumnKey &&
              entry.getName() != kScopeChainKey &&
              entry.getName() != kPositionScopeKey)
            rest.push_back(entry);
        mlir::Location scoped =
            mlir::FusedLoc::get(fused.getLocations(), scope, ctx);
        if (rest.empty())
          return scoped;
        return mlir::FusedLoc::get({scoped}, rest.getDictionary(ctx), ctx);
      }
      if (mlir::isa_and_present<mlir::LLVM::DIScopeAttr>(metadata))
        return loc;
      if (dict) {
        llvm::SmallVector<mlir::Location> inner;
        for (mlir::Location child : fused.getLocations())
          inner.push_back(scope(child));
        return mlir::FusedLoc::get(inner, dict, ctx);
      }
      return mlir::FusedLoc::get(fused.getLocations(), subprogram, ctx);
    }
    if (mlir::isa<mlir::FileLineColLoc>(loc))
      return mlir::FusedLoc::get({loc}, subprogram, ctx);
    if (auto callSite = mlir::dyn_cast<mlir::CallSiteLoc>(loc))
      return mlir::CallSiteLoc::get(scope(callSite.getCallee()),
                                    scope(callSite.getCaller()));
    if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc))
      return mlir::NameLoc::get(name.getName(), scope(name.getChildLoc()));
    return loc;
  }

  mlir::LLVM::DIScopeAttr subprogram;
  std::function<mlir::LLVM::DIScopeAttr(unsigned)> noted;
  llvm::DenseMap<std::pair<unsigned, unsigned>, mlir::LLVM::DIScopeAttr>
      blockAt;
  llvm::DenseMap<mlir::Location, mlir::Location> cache;
};

/// The compile unit's lists, as the harvest records them
/// (`cir.debug_harvested_cu_lists`).
void writeCompileUnitLists(mlir::ModuleOp fat, llvm::DICompileUnit *unit,
                           mlir::LLVM::DICompileUnitAttr attr,
                           mlir::LLVM::DebugInfoImporter &importer) {
  auto nodes = [&](llvm::MDTuple *tuple) {
    llvm::SmallVector<mlir::LLVM::DINodeAttr> translated;
    if (!tuple)
      return translated;
    for (const llvm::MDOperand &operand : tuple->operands())
      if (auto *node = llvm::dyn_cast_or_null<llvm::DINode>(operand.get()))
        if (mlir::LLVM::DINodeAttr nodeAttr = importer.translate(node))
          translated.push_back(nodeAttr);
    return translated;
  };
  llvm::SmallVector<mlir::LLVM::DIGlobalVariableExpressionAttr> globals;
  for (llvm::DIGlobalVariableExpression *expression :
       unit->getGlobalVariables())
    if (auto global = importer.translate(expression))
      globals.push_back(global);
  llvm::SmallVector<mlir::LLVM::DINodeAttr> imported =
      nodes(unit->getImportedEntities().get());
  llvm::SmallVector<mlir::LLVM::DINodeAttr> enums =
      nodes(unit->getEnumTypes().get());
  llvm::SmallVector<mlir::LLVM::DINodeAttr> retained =
      nodes(unit->getRetainedTypes().get());
  if (globals.empty() && imported.empty() && enums.empty() && retained.empty())
    return;
  fat->setAttr("cir.debug_harvested_cu_lists",
               mlir::LLVM::DICompileUnitListsAttr::get(
                   fat.getContext(), attr, imported, enums, retained, globals));
}

} // namespace

/// The functions LoweringPrepare made before the fat clone, for the dynamic
/// initialization and destruction of globals, described as classic CodeGen
/// describes the functions it makes for them (CGDeclCXX.cpp StartFunction):
/// artificial, named after the variable they initialize or, for the unit's
/// initialization function, by their symbol only.
void CIRGenDebugInfo::describeMadeFunctions(mlir::ModuleOp fat) {
  Impl &d = *impl;
  ASTContext &astContext = d.codegen->getContext();
  QualType voidFunction = astContext.getFunctionType(
      astContext.VoidTy, {}, FunctionProtoType::ExtProtoInfo());
  for (cir::FuncOp fn : fat.getOps<cir::FuncOp>()) {
    llvm::StringRef name = fn.getSymName();
    if (fn.isDeclaration() || d.definitions.count(name))
      continue;
    // The variable whose initialization or destruction the function runs:
    // the first described global its body names.
    auto variable = [&]() -> const VarDecl * {
      const VarDecl *found = nullptr;
      fn.walk([&](cir::GetGlobalOp global) {
        auto it = d.globalDecls.find(global.getName());
        if (it == d.globalDecls.end())
          return mlir::WalkResult::advance();
        found = it->second;
        return mlir::WalkResult::interrupt();
      });
      return found;
    };
    GlobalDecl gd;
    SourceLocation loc, scopeLoc;
    if (name.starts_with("__cxx_global_var_init")) {
      const VarDecl *vd = variable();
      if (!vd)
        continue;
      gd = GlobalDecl(vd, DynamicInitKind::Initializer);
    } else if (name.starts_with("__dtor_")) {
      const VarDecl *vd = variable();
      if (!vd)
        continue;
      gd = GlobalDecl(vd, DynamicInitKind::AtExit);
      loc = vd->getLocation();
      if (const Expr *init = vd->getInit())
        scopeLoc = init->getExprLoc();
    } else if (name.starts_with("__cxx_global_array_dtor")) {
      const VarDecl *vd = variable();
      if (!vd)
        continue;
      gd = GlobalDecl(vd, DynamicInitKind::GlobalArrayDestructor);
    } else if (!name.starts_with("_GLOBAL__sub_I_") &&
               !name.starts_with("_GLOBAL__D_")) {
      continue;
    }
    bool reused = false;
    llvm::DISubprogram *sp = d.di->beginFunctionDefinition(
        gd, loc, scopeLoc, voidFunction,
        {name, cir::isLocalLinkage(fn.getLinkage())}, /*CurFnIsThunk=*/false,
        reused);
    if (!reused)
      d.definitions[name].reset(sp);
    d.di->endFunctionDefinition(sp);
  }
}

void CIRGenDebugInfo::takeMangledNames(
    const llvm::MapVector<GlobalDecl, llvm::StringRef> &mangledNames) {
  Impl &d = *impl;
  // The description's CodeGenModule mangles with a context of its own, which
  // numbers unnamed types and lambdas (`$_N`) in the order it meets them,
  // not in CIRGen's: a linkage name with such a number can name another
  // function. Each name it gave a declaration becomes CIRGen's for it.
  llvm::StringMap<std::string> rename;
  for (const auto &[gd, name] : mangledNames) {
    if (!name.contains("$_"))
      continue;
    llvm::StringRef own = d.codegen->getMangledName(gd);
    if (own == name)
      continue;
    rename[own] = name.str();
    // A constructor's or destructor's declaration is described by its
    // unified name (C4, D4), which CIRGen does not mangle: it takes CIRGen's
    // numbers where the variant CIRGen mangled has them.
    GlobalDecl unified;
    if (const auto *ctor = dyn_cast<CXXConstructorDecl>(gd.getDecl()))
      unified = GlobalDecl(ctor, CXXCtorType::Ctor_Unified);
    else if (const auto *dtor = dyn_cast<CXXDestructorDecl>(gd.getDecl()))
      unified = GlobalDecl(dtor, CXXDtorType::Dtor_Unified);
    if (!unified || unified == gd)
      continue;
    llvm::StringRef ownUnified = d.codegen->getMangledName(unified);
    std::string theirs = renumberLike(ownUnified, own, name);
    if (!theirs.empty() && theirs != ownUnified)
      rename.try_emplace(ownUnified, std::move(theirs));
  }
  if (rename.empty())
    return;

  // The subprograms and global variables the description reaches: from the
  // compile unit, the definitions, the declarations calls name and the
  // globals' expressions, each held by a tracking reference, though a
  // rename does not replace the node (below).
  llvm::SmallVector<llvm::Metadata *> worklist;
  if (llvm::NamedMDNode *units = d.module->getNamedMetadata("llvm.dbg.cu"))
    for (llvm::MDNode *unit : units->operands())
      worklist.push_back(unit);
  for (auto &entry : d.definitions)
    worklist.push_back(entry.second.get());
  for (auto &entry : d.declarations)
    worklist.push_back(entry.second.get());
  for (auto &entry : d.globals)
    for (auto &expression : entry.second)
      worklist.push_back(expression.get());
  llvm::SmallPtrSet<llvm::Metadata *, 32> seen;
  std::vector<llvm::TrackingMDNodeRef> named;
  while (!worklist.empty()) {
    auto *node = llvm::dyn_cast_or_null<llvm::MDNode>(worklist.pop_back_val());
    if (!node || !seen.insert(node).second)
      continue;
    llvm::MDString *linkage = nullptr;
    if (auto *sp = llvm::dyn_cast<llvm::DISubprogram>(node))
      linkage = sp->getRawLinkageName();
    else if (auto *gv = llvm::dyn_cast<llvm::DIGlobalVariable>(node))
      linkage = gv->getRawLinkageName();
    if (linkage && rename.count(linkage->getString()))
      named.emplace_back(node);
    for (const llvm::MDOperand &op : node->operands())
      worklist.push_back(op.get());
  }
  llvm::SmallPtrSet<llvm::MDNode *, 32> renamed;
  for (llvm::TrackingMDNodeRef &ref : named) {
    llvm::MDNode *node = ref.get();
    if (!node || !renamed.insert(node).second)
      continue;
    auto *sp = llvm::dyn_cast<llvm::DISubprogram>(node);
    auto *gv = llvm::dyn_cast<llvm::DIGlobalVariable>(node);
    llvm::MDString *linkage = sp   ? sp->getRawLinkageName()
                              : gv ? gv->getRawLinkageName()
                                   : nullptr;
    if (!linkage)
      continue;
    auto it = rename.find(linkage->getString());
    if (it == rename.end())
      continue;
    llvm::MDString *name = llvm::MDString::get(d.context, it->second);
    if (sp)
      sp->replaceLinkageName(name);
    else
      gv->replaceOperandWith(kGlobalVariableLinkageNameOperand, name);
    // DIBuilder::finalize has resolved every node, so a uniqued node that
    // becomes equal to another is not merged into it: it becomes distinct,
    // and keeps the name.
    llvm::MDNode *now = ref.get();
    auto *nowSP = llvm::dyn_cast_or_null<llvm::DISubprogram>(now);
    auto *nowGV = llvm::dyn_cast_or_null<llvm::DIGlobalVariable>(now);
    [[maybe_unused]] llvm::MDString *got = nowSP   ? nowSP->getRawLinkageName()
                                           : nowGV ? nowGV->getRawLinkageName()
                                                   : nullptr;
    assert(got == name && "a linkage name was not renamed");
    if (now)
      renamed.insert(now);
  }
}

void CIRGenDebugInfo::write(
    mlir::ModuleOp fat,
    const llvm::MapVector<GlobalDecl, llvm::StringRef> &mangledNames) {
  Impl &d = *impl;
  if (!d.di || d.written || d.unbalanced)
    return;
  d.written = true;
  describeMadeFunctions(fat);
  d.di->finalize();
  takeMangledNames(mangledNames);

  mlir::MLIRContext *ctx = fat.getContext();
  ctx->getOrLoadDialect<mlir::LLVM::LLVMDialect>();
  // The classic module holds no global: a symbol is never translated.
  mlir::LLVM::DebugInfoImporter importer(
      fat, [](llvm::GlobalValue *global) { return global->getName(); },
      /*flatCompositeTypes=*/true);

  if (llvm::NamedMDNode *units = d.module->getNamedMetadata("llvm.dbg.cu"))
    if (units->getNumOperands() == 1)
      if (auto *unit =
              llvm::dyn_cast<llvm::DICompileUnit>(units->getOperand(0)))
        if (mlir::LLVM::DICompileUnitAttr attr = importer.translate(unit)) {
          fat->setAttr("cir.debug_harvested_cu", attr);
          writeCompileUnitLists(fat, unit, attr, importer);
        }

  for (cir::FuncOp fn : fat.getOps<cir::FuncOp>()) {
    llvm::DISubprogram *sp = d.definitions.lookup(fn.getSymName());
    if (!sp && fn.isDeclaration())
      sp = d.declarations.lookup(fn.getSymName());
    if (!sp)
      continue;
    mlir::LLVM::DISubprogramAttr spAttr = importer.translate(sp);
    if (!spAttr)
      continue;
    fn->setAttr("cir.debug_subprogram", spAttr);
    if (fn.isDeclaration() || !d.definitions.lookup(fn.getSymName()))
      continue;
    // The function's positions, scoped.
    llvm::SmallVector<
        std::pair<std::pair<unsigned, unsigned>, mlir::LLVM::DIScopeAttr>>
        blocks;
    auto found = d.blocks.find(fn.getSymName());
    if (found != d.blocks.end())
      for (const Block &block : found->second)
        if (auto attr = mlir::dyn_cast_or_null<mlir::LLVM::DIScopeAttr>(
                importer.translate(block.block)))
          blocks.push_back({{block.line, block.column}, attr});
    llvm::DenseMap<unsigned, mlir::LLVM::DIScopeAttr> notedScopes;
    PositionScoper scoper(spAttr, blocks, [&](unsigned index) {
      if (index >= d.scopes.size())
        return mlir::LLVM::DIScopeAttr();
      auto [it, inserted] = notedScopes.try_emplace(index);
      if (inserted) {
        llvm::DIScope *scope = d.scopes[index];
        // A scope of another function (an outlined body) is not this one's.
        llvm::DISubprogram *owner = nullptr;
        if (auto *local = dyn_cast<llvm::DILocalScope>(scope))
          owner = local->getSubprogram();
        if (owner == sp)
          it->second = mlir::dyn_cast_or_null<mlir::LLVM::DIScopeAttr>(
              importer.translate(scope));
      }
      return it->second;
    });
    fn.getBody().walk([&](mlir::Operation *op) {
      op->setLoc(scoper.scope(op->getLoc()));
      for (mlir::Region &region : op->getRegions())
        for (mlir::Block &block : region)
          for (mlir::BlockArgument argument : block.getArguments())
            argument.setLoc(scoper.scope(argument.getLoc()));
    });
    for (mlir::Block &block : fn.getBody())
      for (mlir::BlockArgument argument : block.getArguments())
        argument.setLoc(scoper.scope(argument.getLoc()));
  }

  // The attributes CIRGen leaves for a lowering that has no AST to describe
  // a global or function from (`cir.debug.builtin_name`, the
  // `cir.debug.record_*` and `cir.debug.field_*` lists, ...): what is written
  // here describes them, and the lowering would rewrite it from them.
  auto stripLoweringDescriptions = [](mlir::Operation *op) {
    llvm::SmallVector<mlir::StringAttr> names;
    for (mlir::NamedAttribute attr : op->getDiscardableAttrs())
      if (attr.getName().getValue().starts_with("cir.debug."))
        names.push_back(attr.getName());
    for (mlir::StringAttr name : names)
      op->removeDiscardableAttr(name);
  };
  for (cir::FuncOp fn : fat.getOps<cir::FuncOp>())
    stripLoweringDescriptions(fn);

  for (cir::GlobalOp global : fat.getOps<cir::GlobalOp>()) {
    // The lowering names a union global's LLVM type after the union
    // which is not debug information: that name stays.
    if (auto tag =
            global->getAttrOfType<mlir::IntegerAttr>("cir.debug.record_tag");
        tag && tag.getInt() == llvm::dwarf::DW_TAG_union_type)
      if (auto name =
              global->getAttrOfType<mlir::StringAttr>("cir.debug.record_name"))
        global->setAttr("cir.union_type_name", name);
    stripLoweringDescriptions(global);
    auto found = d.globals.find(global.getSymName());
    if (found == d.globals.end() || found->second.empty())
      continue;
    llvm::SmallVector<mlir::Attribute> attrs;
    for (llvm::DIGlobalVariableExpression *expression : found->second)
      if (mlir::Attribute attr = importer.translate(expression))
        attrs.push_back(attr);
    if (!attrs.empty())
      global->setAttr("cir.debug_global_exprs",
                      mlir::ArrayAttr::get(ctx, attrs));
  }

  // The parameters of functions made without slots: values of the entry
  // block's arguments.
  for (cir::FuncOp fn : fat.getOps<cir::FuncOp>()) {
    auto found = d.argValues.find(fn.getSymName());
    if (found == d.argValues.end() || fn.isDeclaration())
      continue;
    mlir::Block &entry = fn.getBody().front();
    mlir::OpBuilder builder(ctx);
    builder.setInsertionPointToStart(&entry);
    for (const auto &[argIndex, declare] : found->second) {
      if (argIndex >= entry.getNumArguments())
        continue;
      auto variable = mlir::dyn_cast_or_null<mlir::LLVM::DILocalVariableAttr>(
          importer.translate(declare.variable.get()));
      auto scope = mlir::dyn_cast_or_null<mlir::LLVM::DILocalScopeAttr>(
          importer.translate(declare.location.get()->getScope()));
      if (!variable || !scope)
        continue;
      mlir::Location loc = mlir::FusedLoc::get(
          ctx,
          {mlir::FileLineColLoc::get(
              mlir::StringAttr::get(ctx, declare.location->getFilename()),
              declare.location->getLine(), declare.location->getColumn())},
          scope);
      mlir::LLVM::DIExpressionAttr expression;
      if (declare.expression && declare.expression->getNumElements())
        expression = importer.translate(declare.expression.get());
      cir::DebugValueOp::create(builder, loc, entry.getArgument(argIndex),
                                variable, expression);
    }
  }

  llvm::SmallVector<cir::AllocaOp> slots;
  fat.walk([&](cir::AllocaOp alloca) {
    if (alloca->hasAttr(kPendingLocal))
      slots.push_back(alloca);
  });
  for (cir::AllocaOp alloca : slots) {
    auto indices = alloca->getAttrOfType<mlir::ArrayAttr>(kPendingLocal);
    alloca->removeAttr(kPendingLocal);
    auto fileLoc = alloca.getLoc()->findInstanceOf<mlir::FileLineColLoc>();
    llvm::SmallVector<std::tuple<mlir::LLVM::DILocalVariableAttr,
                                 mlir::Location, mlir::LLVM::DIExpressionAttr>>
        declares;
    for (mlir::Attribute index : indices) {
      const Declare &declare =
          d.locals[mlir::cast<mlir::IntegerAttr>(index).getInt()];
      auto variable = mlir::dyn_cast_or_null<mlir::LLVM::DILocalVariableAttr>(
          importer.translate(declare.variable.get()));
      auto scope = mlir::dyn_cast_or_null<mlir::LLVM::DILocalScopeAttr>(
          importer.translate(declare.location.get()->getScope()));
      if (!variable || !scope)
        continue;
      mlir::StringAttr file =
          fileLoc ? fileLoc.getFilename()
                  : mlir::StringAttr::get(ctx, declare.location->getFilename());
      mlir::Location loc = mlir::FusedLoc::get(
          ctx,
          {mlir::FileLineColLoc::get(file, declare.location->getLine(),
                                     declare.location->getColumn())},
          scope);
      mlir::LLVM::DIExpressionAttr expression;
      if (declare.expression && declare.expression->getNumElements())
        expression = importer.translate(declare.expression.get());
      // The slot's attributes carry its first variable, as the harvest's do;
      // DeclareRecordedLocalsPass declares it.
      if (declares.empty()) {
        alloca->setAttr("cir.debug_local", variable);
        alloca->setAttr("cir.debug_local_loc", loc);
        if (expression)
          alloca->setAttr("cir.debug_local_expr", expression);
      }
      declares.push_back({variable, loc, expression});
    }
    // The slot's other variables (structured bindings), each as
    // [variable, location, expression or unit].
    if (declares.size() > 1) {
      llvm::SmallVector<mlir::Attribute> more;
      for (const auto &[variable, loc, expression] : llvm::drop_begin(declares))
        more.push_back(mlir::ArrayAttr::get(
            ctx, {variable, mlir::LocationAttr(loc),
                  expression ? mlir::Attribute(expression)
                             : mlir::Attribute(mlir::UnitAttr::get(ctx))}));
      alloca->setAttr(kMoreLocalsAttr, mlir::ArrayAttr::get(ctx, more));
    }
  }

  // Flat composite types. Of two definitions under one identifier, the
  // fuller is kept, as the harvest keeps it.
  llvm::MapVector<mlir::Attribute, mlir::LLVM::DICompositeTypeAttr> types;
  auto size = [](mlir::LLVM::DICompositeTypeAttr type) {
    return type.getElements().size() + type.getTemplateParams().size();
  };
  for (mlir::Attribute attr : importer.translateCompositeTypes()) {
    auto type = mlir::cast<mlir::LLVM::DICompositeTypeAttr>(attr);
    auto [it, inserted] = types.try_emplace(type.getRecId(), type);
    if (!inserted && size(type) > size(it->second))
      it->second = type;
  }
  if (!types.empty()) {
    llvm::SmallVector<mlir::Attribute> list;
    for (auto &entry : types)
      list.push_back(entry.second);
    fat->setAttr(mlir::LLVM::LLVMDialect::getDebugCompositeTypesAttrName(),
                 mlir::ArrayAttr::get(ctx, list));
  }

  // Positions outside the described functions keep no note.
  strip(fat);
}

namespace {
/// `loc` without the scope notePositionScope noted, as CIRGen made it.
mlir::Location unnote(mlir::Location loc,
                      llvm::DenseMap<mlir::Location, mlir::Location> &cache) {
  auto it = cache.find(loc);
  if (it != cache.end())
    return it->second;
  mlir::Location result = loc;
  mlir::MLIRContext *ctx = loc.getContext();
  if (auto fused = mlir::dyn_cast<mlir::FusedLoc>(loc)) {
    llvm::SmallVector<mlir::Location> inner;
    for (mlir::Location child : fused.getLocations())
      inner.push_back(unnote(child, cache));
    mlir::Attribute metadata = fused.getMetadata();
    if (auto dict = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(metadata);
        dict && dict.contains(kPositionScopeKey)) {
      mlir::NamedAttrList attrs(dict);
      attrs.erase(kPositionScopeKey);
      metadata = attrs.empty() ? mlir::Attribute() : attrs.getDictionary(ctx);
    }
    result = mlir::FusedLoc::get(inner, metadata, ctx);
  } else if (auto callSite = mlir::dyn_cast<mlir::CallSiteLoc>(loc)) {
    result = mlir::CallSiteLoc::get(unnote(callSite.getCallee(), cache),
                                    unnote(callSite.getCaller(), cache));
  } else if (auto name = mlir::dyn_cast<mlir::NameLoc>(loc)) {
    result =
        mlir::NameLoc::get(name.getName(), unnote(name.getChildLoc(), cache));
  }
  cache.try_emplace(loc, result);
  return result;
}
} // namespace

void CIRGenDebugInfo::strip(mlir::ModuleOp module) {
  llvm::DenseMap<mlir::Location, mlir::Location> cache;
  module.walk([&](mlir::Operation *op) {
    if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(op))
      alloca->removeAttr(kPendingLocal);
    op->setLoc(unnote(op->getLoc(), cache));
    for (mlir::Region &region : op->getRegions())
      for (mlir::Block &block : region)
        for (mlir::BlockArgument argument : block.getArguments())
          argument.setLoc(unnote(argument.getLoc(), cache));
  });
  // The positions that attributes hold as well, such as the start and end of
  // a range-based for loop in its hint.
  mlir::AttrTypeReplacer replacer;
  replacer.addReplacement(
      [&](mlir::FusedLoc fused) -> std::optional<mlir::Attribute> {
        return mlir::Attribute(unnote(fused, cache));
      });
  replacer.recursivelyReplaceElementsIn(module, /*replaceAttrs=*/true,
                                        /*replaceLocs=*/true,
                                        /*replaceTypes=*/false);
}
