//===- CIRGenClassHierarchy.cpp - Emit the class hierarchy table ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Under -clangir-class-hierarchy, CIRGen describes each polymorphic class it
// converted as a `cir.class_info` op: its bases, the address points of its
// vtable group with the function each slot holds, and the class's own facts.
// See CIRClassHierarchy.h for the passes that read it.
//
//===----------------------------------------------------------------------===//

#include "CIRGenCXXABI.h"
#include "CIRGenModule.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/RecordLayout.h"
#include "clang/AST/VTableBuilder.h"
#include "clang/CIR/Dialect/IR/CIRClassHierarchy.h"

#include "llvm/ADT/STLExtras.h"

using namespace clang;
using namespace clang::CIRGen;

mlir::FlatSymbolRefAttr
CIRGenModule::getClassInfoSymbol(const CXXRecordDecl *rd) {
  rd = rd->getDefinition() ? rd->getDefinition() : rd;
  auto it = classInfoSymbols.find(rd);
  if (it != classInfoSymbols.end())
    return it->second;
  SmallString<128> name(cir::classInfoSymbolPrefix);
  llvm::raw_svector_ostream out(name);
  getCXXABI().getMangleContext().mangleCXXRTTIName(
      getASTContext().getCanonicalTagType(rd), out);
  auto sym = mlir::FlatSymbolRefAttr::get(&getMLIRContext(), name);
  classInfoSymbols[rd] = sym;
  classInfoOrder.push_back(rd);
  return sym;
}

static bool isTableClass(const CXXRecordDecl *rd) {
  return rd && rd->hasDefinition() && !rd->isDependentType() &&
         rd->isDynamicClass() && !rd->isInvalidDecl();
}

/// The `#cir.vtable_slot` for one function component of `rd`'s vtable.
static mlir::Attribute
buildSlot(CIRGenModule &cgm, const VTableLayout &layout,
          unsigned componentIndex,
          const llvm::DenseMap<unsigned, ThunkInfo> &thunks) {
  mlir::MLIRContext *ctx = &cgm.getMLIRContext();
  const VTableComponent &component = layout.vtable_components()[componentIndex];
  cir::VTableSlotKind kind;
  switch (component.getKind()) {
  case VTableComponent::CK_FunctionPointer:
    kind = cir::VTableSlotKind::Method;
    break;
  case VTableComponent::CK_CompleteDtorPointer:
    kind = cir::VTableSlotKind::CompleteDtor;
    break;
  case VTableComponent::CK_DeletingDtorPointer:
    kind = cir::VTableSlotKind::DeletingDtor;
    break;
  default:
    return cir::VTableSlotAttr::get(ctx, cir::VTableSlotKind::Unused, {}, {},
                                    false, false);
  }
  GlobalDecl gd = component.getGlobalDecl(
      cgm.getASTContext().getTargetInfo().emitVectorDeletingDtors(
          cgm.getASTContext().getLangOpts()));
  const auto *md = cast<CXXMethodDecl>(gd.getDecl());
  if (md->isPureVirtual())
    return cir::VTableSlotAttr::get(ctx, cir::VTableSlotKind::Pure, {}, {},
                                    false, false);
  if (md->isDeleted())
    return cir::VTableSlotAttr::get(ctx, cir::VTableSlotKind::Deleted, {}, {},
                                    false, false);

  mlir::Type fnType;
  if (cgm.getTypes().isFuncTypeConvertible(
          md->getType()->castAs<FunctionType>()))
    fnType = cgm.getTypes().getFunctionTypeForVTable(gd);

  auto thunk = thunks.find(componentIndex);
  if (thunk != thunks.end()) {
    // The name maybeEmitThunk gives the thunk.
    SmallString<256> name;
    llvm::raw_svector_ostream out(name);
    MangleContext &mangler = cgm.getCXXABI().getMangleContext();
    auto mangle = [&](bool elide) {
      if (const auto *dd = dyn_cast<CXXDestructorDecl>(md))
        mangler.mangleCXXDtorThunk(dd, gd.getDtorType(), thunk->second, elide,
                                   out);
      else
        mangler.mangleThunk(md, thunk->second, elide, out);
    };
    mangle(/*elide=*/false);
    if (cgm.getASTContext().useAbbreviatedThunkName(gd, name.str())) {
      name.clear();
      mangle(/*elide=*/true);
    }
    return cir::VTableSlotAttr::get(ctx, kind,
                                    mlir::FlatSymbolRefAttr::get(ctx, name),
                                    fnType, /*is_thunk=*/true,
                                    /*may_be_absent=*/true);
  }

  cir::GlobalLinkageKind linkage = cgm.getFunctionLinkage(gd);
  bool mayBeAbsent = cir::isLinkOnceLinkage(linkage) ||
                     cir::isAvailableExternallyLinkage(linkage) ||
                     cir::isLocalLinkage(linkage);
  return cir::VTableSlotAttr::get(
      ctx, kind, mlir::FlatSymbolRefAttr::get(ctx, cgm.getMangledName(gd)),
      fnType, /*is_thunk=*/false, mayBeAbsent);
}

void CIRGenModule::emitClassHierarchy() {
  if (!cir::isClassHierarchyEnabled() || !getLangOpts().CPlusPlus)
    return;
  if (!getASTContext().getTargetInfo().getCXXABI().isItaniumFamily())
    return;

  // Every polymorphic class CIRGen converted, then their bases.
  llvm::SmallVector<const CXXRecordDecl *> converted;
  for (auto &entry : getTypes().getRecordDeclTypes())
    if (const auto *rd = entry.first->getAsCXXRecordDecl())
      if (isTableClass(rd))
        converted.push_back(rd);
  // The map's order is not stable; the source order is.
  llvm::sort(converted, [](const CXXRecordDecl *a, const CXXRecordDecl *b) {
    return a->getID() < b->getID();
  });
  for (const CXXRecordDecl *rd : converted)
    (void)getClassInfoSymbol(rd);

  // A method's definition names its class: its `this` points to an object of
  // that class or of a class derived from it.
  for (const auto &entry : mangledDeclNames) {
    const auto *md = dyn_cast_or_null<CXXMethodDecl>(entry.first.getDecl());
    if (!md || !md->isInstance() || md->isExplicitObjectMemberFunction() ||
        isa<CXXConstructorDecl, CXXDestructorDecl>(md) ||
        !isTableClass(md->getParent()))
      continue;
    auto fn = mlir::dyn_cast_or_null<cir::FuncOp>(getGlobalValue(entry.second));
    if (!fn || fn.isDeclaration() || fn.getFunctionType().getNumInputs() == 0)
      continue;
    auto thisTy =
        mlir::dyn_cast<cir::PointerType>(fn.getFunctionType().getInput(0));
    mlir::Type recordTy =
        convertType(getASTContext().getCanonicalTagType(md->getParent()));
    if (!thisTy || thisTy.getPointee() != recordTy)
      continue;
    fn->setAttr(cir::thisClassAttrName, getClassInfoSymbol(md->getParent()));
  }

  // Classes a virtual member function pointer names.
  llvm::DenseSet<mlir::Type> memberPointerClasses;
  theModule.walk([&](mlir::Operation *op) {
    op->getAttrDictionary().walk([&](cir::MethodAttr method) {
      if (method.getVtableOffset())
        memberPointerClasses.insert(method.getType().getClassTy());
    });
  });

  mlir::MLIRContext *ctx = &getMLIRContext();
  mlir::OpBuilder builder(ctx);
  builder.setInsertionPointToEnd(theModule.getBody());
  MangleContext &mangler = getCXXABI().getMangleContext();
  ItaniumVTableContext &vtContext = getItaniumVTableContext();

  for (size_t i = 0; i < classInfoOrder.size(); ++i) {
    const CXXRecordDecl *rd = classInfoOrder[i];
    if (!isTableClass(rd))
      continue;
    mlir::FlatSymbolRefAttr sym = classInfoSymbols[rd];
    CanQualType ty = getASTContext().getCanonicalTagType(rd);
    bool local = !isExternallyVisible(QualType(ty)->getLinkage());

    // Direct bases with a vtable pointer; a base without one has no virtual
    // function and no polymorphic base.
    const ASTRecordLayout &recordLayout =
        getASTContext().getASTRecordLayout(rd);
    llvm::SmallVector<mlir::Attribute> bases;
    for (const CXXBaseSpecifier &spec : rd->bases()) {
      const auto *base = spec.getType()->getAsCXXRecordDecl();
      if (!isTableClass(base))
        continue;
      int64_t offset =
          spec.isVirtual()
              ? recordLayout.getVBaseClassOffset(base).getQuantity()
              : recordLayout.getBaseClassOffset(base).getQuantity();
      bases.push_back(cir::ClassBaseAttr::get(ctx, getClassInfoSymbol(base),
                                              offset, spec.isVirtual()));
    }

    // The address points, one per location, each listing the subobjects it
    // serves and the function slots after it.
    const VTableLayout &layout = vtContext.getVTableLayout(rd);
    llvm::DenseMap<unsigned, ThunkInfo> thunks;
    for (const auto &t : layout.vtable_thunks())
      thunks[t.first] = t.second;
    struct Point {
      unsigned vtableIndex, addressPointIndex;
      int64_t offset;
      llvm::SmallVector<const CXXRecordDecl *, 4> bases;
    };
    llvm::SmallVector<Point> points;
    for (const auto &entry : layout.getAddressPoints()) {
      unsigned vi = entry.second.VTableIndex;
      unsigned api = entry.second.AddressPointIndex;
      auto *p = llvm::find_if(points, [&](const Point &p) {
        return p.vtableIndex == vi && p.addressPointIndex == api;
      });
      if (p == points.end()) {
        points.push_back(
            {vi, api, entry.first.getBaseOffset().getQuantity(), {}});
        p = &points.back();
      }
      p->bases.push_back(entry.first.getBase());
    }
    llvm::sort(points, [](const Point &a, const Point &b) {
      return std::tie(a.vtableIndex, a.addressPointIndex) <
             std::tie(b.vtableIndex, b.addressPointIndex);
    });
    llvm::SmallVector<mlir::Attribute> addressPoints;
    for (Point &p : points) {
      // Most derived first: the class itself, then its primary bases.
      llvm::sort(p.bases, [&](const CXXRecordDecl *a, const CXXRecordDecl *b) {
        if (a == b)
          return false;
        if (a->isDerivedFrom(b))
          return true;
        if (b->isDerivedFrom(a))
          return false;
        return a->getID() < b->getID();
      });
      llvm::SmallVector<mlir::Attribute> baseSyms;
      for (const CXXRecordDecl *b : p.bases)
        baseSyms.push_back(getClassInfoSymbol(b));
      size_t start = layout.getVTableOffset(p.vtableIndex);
      size_t end = start + layout.getVTableSize(p.vtableIndex);
      int64_t offsetToTop = 0;
      if (p.addressPointIndex >= 2) {
        const VTableComponent &c =
            layout.vtable_components()[start + p.addressPointIndex - 2];
        if (c.getKind() == VTableComponent::CK_OffsetToTop)
          offsetToTop = c.getOffsetToTop().getQuantity();
      }
      llvm::SmallVector<mlir::Attribute> slots;
      for (size_t c = start + p.addressPointIndex; c < end; ++c)
        slots.push_back(buildSlot(*this, layout, c, thunks));
      addressPoints.push_back(cir::VTableAddressPointAttr::get(
          ctx, mlir::ArrayAttr::get(ctx, baseSyms), p.offset, p.vtableIndex,
          p.addressPointIndex, offsetToTop, mlir::ArrayAttr::get(ctx, slots)));
    }

    SmallString<128> vtableName, typeinfoName;
    {
      llvm::raw_svector_ostream out(vtableName);
      mangler.mangleCXXVTable(rd, out);
    }
    {
      llvm::raw_svector_ostream out(typeinfoName);
      mangler.mangleCXXRTTI(QualType(ty), out);
    }

    mlir::Location loc = getLoc(rd->getSourceRange());
    auto info = cir::ClassInfoOp::create(
        builder, loc, sym.getValue(),
        local ? cir::GlobalLinkageKind::InternalLinkage
              : cir::GlobalLinkageKind::LinkOnceODRLinkage,
        convertType(QualType(ty)), createStableMetadataIdentifierKeyForType(ty),
        mlir::ArrayAttr::get(ctx, bases),
        mlir::ArrayAttr::get(ctx, addressPoints),
        mlir::FlatSymbolRefAttr::get(ctx, vtableName),
        getLangOpts().RTTIData ? mlir::FlatSymbolRefAttr::get(ctx, typeinfoName)
                               : mlir::FlatSymbolRefAttr(),
        mlir::FlatSymbolRefAttr(), local, rd->isEffectivelyFinal(),
        rd->isAbstract(), rd->getNumVBases() != 0, hasHiddenLTOVisibility(rd),
        memberPointerClasses.contains(convertType(QualType(ty))));
    if (const CXXMethodDecl *key = getASTContext().getCurrentKeyFunction(rd)) {
      GlobalDecl keyGD =
          isa<CXXDestructorDecl>(key)
              ? GlobalDecl(cast<CXXDestructorDecl>(key), Dtor_Complete)
              : GlobalDecl(key);
      info.setKeyFunctionAttr(
          mlir::FlatSymbolRefAttr::get(ctx, getMangledName(keyGD)));
    }
  }
  // A global of class type (or an array of them) is a complete object of
  // that class, whatever type its constant initializer gave the global.
  for (const auto &entry : mangledDeclNames) {
    const auto *vd = dyn_cast_or_null<VarDecl>(entry.first.getDecl());
    if (!vd)
      continue;
    const CXXRecordDecl *rd =
        getASTContext().getBaseElementType(vd->getType())->getAsCXXRecordDecl();
    if (!isTableClass(rd) || !classInfoSymbols.count(rd->getDefinition()))
      continue;
    if (auto global =
            mlir::dyn_cast_or_null<cir::GlobalOp>(getGlobalValue(entry.second)))
      global->setAttr(cir::dynamicTypeAttrName, getClassInfoSymbol(rd));
  }

  theModule->setAttr(cir::classHierarchyAttrName, mlir::UnitAttr::get(ctx));
}
