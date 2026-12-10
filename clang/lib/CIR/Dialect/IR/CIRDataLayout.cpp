#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "clang/CIR/MissingFeatures.h"

using namespace cir;

//===----------------------------------------------------------------------===//
//                       DataLayout Class Implementation
//===----------------------------------------------------------------------===//

CIRDataLayout::CIRDataLayout(mlir::ModuleOp modOp) : layout(modOp) {
  reset(modOp.getDataLayoutSpec());
}

void CIRDataLayout::reset(mlir::DataLayoutSpecInterface spec) {
  bigEndian = false;
  if (spec) {
    mlir::StringAttr key = mlir::StringAttr::get(
        spec.getContext(), mlir::DLTIDialect::kDataLayoutEndiannessKey);
    if (mlir::DataLayoutEntryInterface entry = spec.getSpecForIdentifier(key))
      if (auto str = llvm::dyn_cast<mlir::StringAttr>(entry.getValue()))
        bigEndian = str == mlir::DLTIDialect::kDataLayoutEndiannessBig;
  }

  RecordAlignment =
      llvm::DataLayout::PrimitiveSpec{0, llvm::Align(1), llvm::Align(8)};
}

llvm::Align CIRDataLayout::getAlignment(mlir::Type ty, bool useABIAlign) const {
  if (auto stTy = llvm::dyn_cast<cir::RecordType>(ty)) {
    // Packed record types always have an ABI alignment of one.
    if (stTy.getPacked() && useABIAlign)
      return llvm::Align(1);

    // For record types, compute alignment from the members' alignments
    // (via MLIR's data layout) and apply the aggregate alignment floor.
    unsigned memberAlign = useABIAlign ? layout.getTypeABIAlignment(ty)
                                       : layout.getTypePreferredAlignment(ty);
    llvm::Align align =
        useABIAlign ? RecordAlignment.ABIAlign : RecordAlignment.PrefAlign;
    return std::max(align, llvm::Align(memberAlign));
  }

  // FIXME(cir): This does not account for differnt address spaces, and relies
  // on CIR's data layout to give the proper alignment.
  // Fetch type alignment from MLIR's data layout.
  unsigned align = useABIAlign ? layout.getTypeABIAlignment(ty)
                               : layout.getTypePreferredAlignment(ty);
  return llvm::Align(align);
}

// The implementation of this method is provided inline as it is particularly
// well suited to constant folding when called on a specific Type subclass.
llvm::TypeSize CIRDataLayout::getTypeSizeInBits(mlir::Type ty) const {
  assert(cir::isSized(ty) && "Cannot getTypeInfo() on a type that is unsized!");

  if (auto recordTy = llvm::dyn_cast<cir::RecordType>(ty)) {
    // FIXME(cir): CIR record's data layout implementation doesn't do a good job
    // of handling unions particularities. We should have a separate union type.
    return recordTy.getTypeSizeInBits(layout, {});
  }

  // FIXME(cir): This does not account for different address spaces, and relies
  // on CIR's data layout to give the proper ABI-specific type width.
  // This is calling mlir::DataLayout::getTypeSizeInBits().
  return llvm::TypeSize::getFixed(layout.getTypeSizeInBits(ty));
}

mlir::DataLayoutSpecInterface
cir::addVectorAlignments(mlir::DataLayoutSpecInterface spec,
                         llvm::StringRef llvmLayout) {
  mlir::MLIRContext *context = spec.getContext();
  llvm::SmallVector<mlir::DataLayoutEntryInterface> entries(
      spec.getEntries().begin(), spec.getEntries().end());
  size_t imported = entries.size();
  llvm::SmallVector<llvm::StringRef> specs;
  llvmLayout.split(specs, '-');
  for (llvm::StringRef field : specs) {
    if (!field.consume_front("v"))
      continue;
    llvm::SmallVector<llvm::StringRef, 3> fields;
    field.split(fields, ':');
    uint64_t size = 0, abi = 0, pref = 0;
    if (fields.size() < 2 || fields[0].getAsInteger(10, size) ||
        fields[1].getAsInteger(10, abi) || !size || size % 8 || !abi)
      continue;
    pref = abi;
    if (fields.size() > 2 && fields[2].getAsInteger(10, pref))
      continue;
    auto key = cir::VectorType::get(
        cir::IntType::get(context, 8, /*isSigned=*/false), size / 8);
    auto value = mlir::DenseIntElementsAttr::get(
        mlir::VectorType::get({2}, mlir::IntegerType::get(context, 64)),
        llvm::ArrayRef<uint64_t>{abi, pref});
    entries.push_back(mlir::DataLayoutEntryAttr::get(key, value));
  }
  if (entries.size() == imported)
    return spec;
  return mlir::DataLayoutSpecAttr::get(context, entries);
}
