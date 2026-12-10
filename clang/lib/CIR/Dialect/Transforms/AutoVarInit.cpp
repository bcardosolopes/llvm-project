//===- AutoVarInit.cpp - The fill of -ftrivial-auto-var-init --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// `-ftrivial-auto-var-init` makes CIRGen fill each local declared without an
// initializer: a scalar or a vector with a `cir.store` of a constant, a
// record, an array or a union with a `cir.libc.memset` of the whole local
// through a bitcast of its address to a void pointer, both marked
// `cir.auto_init` (CIRGenDecl.cpp, emitStoresForConstant). Passes read those
// writes as any other: the store as a second store into the local, the
// bitcast as a use of the local's address. `cir::getAutoVarInit` recognizes
// them, so that a pass can read the fill as the local's initial value.
//
// It recognizes only the fill of a whole local of a fixed size, with no
// attribute but CIRGen's, of constants: a volatile local, a local of a
// dynamic size and a pattern that is not one byte keep other writes.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/Transforms/AutoVarInit.h"

#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/IR/BuiltinOps.h"
#include "llvm/ADT/STLExtras.h"

#include <optional>

using namespace mlir;

namespace {

constexpr llvm::StringLiteral kAutoInitAttrName = "cir.auto_init";
constexpr llvm::StringLiteral kDstAlignAttrName = "cir.dst_align";

/// The `cir.alloca` of a fixed size whose result is `addr`, or null.
cir::AllocaOp fixedSizeLocal(Value addr) {
  auto alloca = addr.getDefiningOp<cir::AllocaOp>();
  if (!alloca || alloca.getDynAllocSize())
    return {};
  return alloca;
}

/// Whether every discardable attribute of `op` is one of `names`.
bool hasOnlyAttrs(Operation *op, llvm::ArrayRef<llvm::StringRef> names) {
  return llvm::all_of(op->getDiscardableAttrs(), [&](NamedAttribute attr) {
    return llvm::is_contained(names, attr.getName().getValue());
  });
}

/// Whether `store` is CIRGen's fill of a whole local of a fixed size.
bool isAutoVarInitStore(cir::StoreOp store) {
  if (!store->hasAttr(kAutoInitAttrName) ||
      !hasOnlyAttrs(store, {kAutoInitAttrName}) || store.getIsVolatile() ||
      store.getIsNontemporal() || store.getSyncScopeAttr() ||
      store.getMemOrderAttr() || store.getTbaaAttr())
    return false;
  cir::AllocaOp local = fixedSizeLocal(store.getAddr());
  if (!local || store.getValue() == store.getAddr())
    return false;
  auto constant = store.getValue().getDefiningOp<cir::ConstantOp>();
  return constant && constant.getType() == local.getAllocaType();
}

/// The byte of `memset` if it is CIRGen's fill of all the bytes of a local
/// of a fixed size through the bitcast `cast` of the local.
std::optional<uint64_t> autoVarInitMemSetByte(cir::MemSetOp memset,
                                              cir::CastOp cast) {
  if (!memset->hasAttr(kAutoInitAttrName) ||
      !hasOnlyAttrs(memset, {kAutoInitAttrName, kDstAlignAttrName}) ||
      memset.getDst() != cast.getResult())
    return std::nullopt;
  cir::AllocaOp local = fixedSizeLocal(cast.getSrc());
  auto ptrType = mlir::cast<cir::PointerType>(cast.getSrc().getType());
  MLIRContext *context = cast.getContext();
  if (!local || cast.getType() !=
                    cir::PointerType::get(context, cir::VoidType::get(context),
                                          ptrType.getAddrSpace()))
    return std::nullopt;
  auto fill = memset.getVal().getDefiningOp<cir::ConstantOp>();
  auto len = memset.getLen().getDefiningOp<cir::ConstantOp>();
  auto module = cast->getParentOfType<ModuleOp>();
  if (!fill || !len || !module)
    return std::nullopt;
  auto fillAttr = mlir::dyn_cast<cir::IntAttr>(fill.getValueAttr());
  auto lenAttr = mlir::dyn_cast<cir::IntAttr>(len.getValueAttr());
  if (!fillAttr || !lenAttr ||
      lenAttr.getValue().getZExtValue() !=
          cir::CIRDataLayout(module)
              .getTypeAllocSize(local.getAllocaType())
              .getFixedValue())
    return std::nullopt;
  return fillAttr.getValue().getZExtValue() & 0xff;
}

} // namespace

cir::AutoVarInitWrite cir::getAutoVarInit(OpOperand &use) {
  AutoVarInitWrite write;
  Operation *user = use.getOwner();
  if (!fixedSizeLocal(use.get()))
    return write;
  if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
    if (store.getAddr() == use.get() && isAutoVarInitStore(store)) {
      write.write = store;
      write.value = store.getValue();
    }
    return write;
  }
  auto cast = mlir::dyn_cast<cir::CastOp>(user);
  if (!cast || cast.getKind() != cir::CastKind::bitcast ||
      !cir::hasOneNonDebugUse(cast.getResult()))
    return write;
  auto memset = mlir::dyn_cast<cir::MemSetOp>(
      *cir::nonDebugUsers(cast.getResult()).begin());
  if (!memset)
    return write;
  if (std::optional<uint64_t> byte = autoVarInitMemSetByte(memset, cast)) {
    write.write = memset;
    write.cast = cast;
    write.fillByte = *byte;
  }
  return write;
}
