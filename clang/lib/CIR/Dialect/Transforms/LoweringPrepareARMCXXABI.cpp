//===- LoweringPrepareARMCXXABI.cpp - ARM ABI specific code --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file provides ARM (32-bit, AAPCS) C++ ABI specific code that is used
// during LLVM lowering prepare, currently limited to aggregate va_arg lowering.
// Scalar va_arg is left to the generic LLVM va_arg path (return {}).
//
//===----------------------------------------------------------------------===//

#include "LoweringPrepareItaniumCXXABI.h"
#include "LoweringPrepareVAArgStack.h"
#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/TargetParser/Triple.h"

using namespace cir;

namespace {
class LoweringPrepareARMCXXABI : public LoweringPrepareItaniumCXXABI {
public:
  mlir::Value lowerVAArg(cir::CIRBaseBuilderTy &builder, cir::VAArgOp op,
                         const cir::CIRDataLayout &datalayout) override;
};
} // namespace

/// `va_arg` of a fixed-length vector as classic ARMABIInfo::EmitVAArg reads
/// it: by the vector's AST size (padded to a power of 2), passed in the slots
/// directly with its alignment bounded to [4, 8], or by pointer when that size
/// is over 16 bytes and the vector is illegal. LLVM's own `va_arg` cannot
/// widen or scalarize many vectors on ARM (3 or 1 elements, half elements),
/// and takes a large illegal one as passed directly.
static mlir::Value lowerVectorVAArg(cir::CIRBaseBuilderTy &builder,
                                    cir::VAArgOp op, cir::VectorType vecTy,
                                    const cir::CIRDataLayout &datalayout) {
  mlir::Location loc = op.getLoc();
  uint64_t numElements = vecTy.getSize();
  uint64_t sizeBits =
      mlir::isa<cir::BoolType>(vecTy.getElementType())
          ? numElements
          : datalayout.getTypeSizeInBits(vecTy.getElementType()) * numElements;
  sizeBits = std::max<uint64_t>(8, sizeBits);
  if (!llvm::isPowerOf2_64(sizeBits))
    sizeBits = llvm::alignTo(sizeBits, llvm::bit_ceil(sizeBits));
  uint64_t tySize = sizeBits / 8;

  auto moduleOp = op->getParentOfType<mlir::ModuleOp>();
  auto tripleAttr =
      moduleOp ? moduleOp->getAttrOfType<mlir::StringAttr>("cir.triple")
               : nullptr;
  llvm::Triple triple(tripleAttr ? tripleAttr.getValue() : "");
  // As ARMABIInfo::isIllegalVectorType. Half-precision elements count as
  // illegal as on a target without a fast half type, which armv7-a is.
  mlir::Type eltTy = vecTy.getElementType();
  bool isIllegal;
  if (mlir::isa<cir::FP16Type>(eltTy) ||
      (mlir::isa<cir::BF16Type>(eltTy) && !triple.isHardFloatABI()))
    isIllegal = true;
  else if (triple.isAndroid())
    isIllegal = !llvm::isPowerOf2_64(numElements) && numElements != 3;
  else
    isIllegal = !llvm::isPowerOf2_64(numElements) || sizeBits <= 32;

  uint64_t tyAlign;
  if (auto alignAttr = op.getAlignmentAttr())
    tyAlign = alignAttr.getInt();
  else
    tyAlign = datalayout.getABITypeAlign(vecTy).value();

  builder.setInsertionPoint(op);
  if (tySize > 16 && isIllegal) {
    // The slot holds a pointer to the caller's copy.
    auto i8Ty = cir::IntType::get(builder.getContext(), 8, /*isSigned=*/true);
    auto i8PtrTy = cir::PointerType::get(i8Ty);
    auto i8PtrPtrTy = cir::PointerType::get(i8PtrTy);
    mlir::Value valistPtr = builder.createBitcast(op.getOperand(), i8PtrPtrTy);
    mlir::Value curPtr = builder.createLoad(loc, valistPtr);
    auto nextPtr = cir::PtrStrideOp::create(builder, loc, i8PtrTy, curPtr,
                                            builder.getSignedInt(loc, 4, 32),
                                            cir::GEPNoWrapFlags::inbounds);
    builder.createStore(loc, nextPtr, valistPtr);
    mlir::Value slot =
        builder.createBitcast(curPtr, cir::PointerType::get(i8PtrTy));
    mlir::Value valuePtr = builder.createLoad(loc, slot);
    return vaarg_stack::createVAArgResultLoad(
        builder, op, loc, builder.createPtrBitcast(valuePtr, vecTy), tyAlign);
  }

  uint64_t directAlign = std::min<uint64_t>(std::max<uint64_t>(tyAlign, 4), 8);
  return vaarg_stack::lowerAggregateStackVAArg(builder, op, tySize, directAlign,
                                               /*slotSize=*/4,
                                               /*ptrIntBits=*/32);
}

mlir::Value
LoweringPrepareARMCXXABI::lowerVAArg(cir::CIRBaseBuilderTy &builder,
                                     cir::VAArgOp op,
                                     const cir::CIRDataLayout &datalayout) {
  mlir::Type ty = op.getType();

  if (auto vecTy = mlir::dyn_cast<cir::VectorType>(ty))
    if (!vecTy.getIsScalable())
      return lowerVectorVAArg(builder, op, vecTy, datalayout);

  // Records, complex values, half-precision scalars and `_BitInt`s of a
  // width other than 8, 16, 32 or 64 are read from the slots directly. LLVM's
  // own `va_arg` cannot read a complex or a half value on ARM, and splits an
  // `i33` to `i127` into words it reads 8 bytes apart. Other scalars fall back
  // to the generic LLVM va_arg lowering, matching the pre-existing behavior.
  auto intTy = mlir::dyn_cast<cir::IntType>(ty);
  bool isOddInt =
      intTy && !llvm::is_contained({8u, 16u, 32u, 64u}, intTy.getWidth());
  if (!isOddInt && !mlir::isa<cir::RecordType, cir::ComplexType, cir::FP16Type,
                              cir::BF16Type>(ty))
    return {};

  builder.setInsertionPoint(op);

  // A `_BitInt` takes its padded size, as in memory: `_BitInt(33)` is 8 bytes.
  uint64_t tyStoreSize = isOddInt
                             ? datalayout.getTypeAllocSize(ty).getFixedValue()
                             : datalayout.getTypeStoreSize(ty).getFixedValue();

  // AAPCS bounds the ABI alignment of the slot to [4, 8]. The unadjusted type
  // alignment was recorded on the op at CIRGen time (getTypeUnadjustedAlign),
  // matching classic ARMABIInfo::EmitVAArg's TyAlignForABI computation. Fall
  // back to the data layout ABI alignment if the attribute is absent.
  uint64_t tyAlign;
  if (auto alignAttr = op.getAlignmentAttr())
    tyAlign = alignAttr.getInt();
  else
    tyAlign = datalayout.getABITypeAlign(ty).value();

  constexpr uint64_t slotSize = 4;
  uint64_t directAlign = std::min<uint64_t>(std::max<uint64_t>(tyAlign, 4), 8);

  // A `_BitInt` is read as its padded integer and truncated, as OGCG does:
  // the caller leaves the bits above the width unspecified.
  mlir::Type loadAsTy;
  if (isOddInt && !datalayout.isBigEndian())
    loadAsTy = cir::IntType::get(builder.getContext(), tyStoreSize * 8,
                                 intTy.isSigned());
  return vaarg_stack::lowerAggregateStackVAArg(builder, op, tyStoreSize,
                                               directAlign, slotSize,
                                               /*ptrIntBits=*/32, loadAsTy);
}

cir::LoweringPrepareCXXABI *cir::LoweringPrepareCXXABI::createARMABI() {
  return new LoweringPrepareARMCXXABI();
}
