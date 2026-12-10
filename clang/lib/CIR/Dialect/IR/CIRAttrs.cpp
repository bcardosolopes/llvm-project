//===- CIRAttrs.cpp - MLIR CIR Attributes ---------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the attributes in the CIR dialect.
//
//===----------------------------------------------------------------------===//

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

#include "mlir/Dialect/LLVMIR/LLVMTypes.h"
#include "mlir/IR/DialectImplementation.h"
#include "clang/AST/DeclCXX.h"
#include "llvm/ADT/TypeSwitch.h"

//===-----------------------------------------------------------------===//
// RecordMembers
//===-----------------------------------------------------------------===//

static void printRecordMembers(mlir::AsmPrinter &p, mlir::ArrayAttr members);
static mlir::ParseResult parseRecordMembers(mlir::AsmParser &parser,
                                            mlir::ArrayAttr &members);

//===-----------------------------------------------------------------===//
// IntLiteral
//===-----------------------------------------------------------------===//

static void printIntLiteral(mlir::AsmPrinter &p, llvm::APInt value,
                            cir::IntTypeInterface ty);
static mlir::ParseResult parseIntLiteral(mlir::AsmParser &parser,
                                         llvm::APInt &value,
                                         cir::IntTypeInterface ty);
//===-----------------------------------------------------------------===//
// FloatLiteral
//===-----------------------------------------------------------------===//

static void printFloatLiteral(mlir::AsmPrinter &p, llvm::APFloat value,
                              mlir::Type ty);
static mlir::ParseResult
parseFloatLiteral(mlir::AsmParser &parser,
                  mlir::FailureOr<llvm::APFloat> &value,
                  cir::FPTypeInterface fpType);

//===----------------------------------------------------------------------===//
// AddressSpaceAttr
//===----------------------------------------------------------------------===//

mlir::ParseResult parseTargetAddressSpace(mlir::AsmParser &p,
                                          cir::TargetAddressSpaceAttr &attr);

void printTargetAddressSpace(mlir::AsmPrinter &p,
                             cir::TargetAddressSpaceAttr attr);

static mlir::ParseResult parseConstPtr(mlir::AsmParser &parser,
                                       mlir::IntegerAttr &value);

static void printConstPtr(mlir::AsmPrinter &p, mlir::IntegerAttr value);

#define GET_ATTRDEF_CLASSES
#include "clang/CIR/Dialect/IR/CIROpsAttributes.cpp.inc"

using namespace mlir;
using namespace cir;

//===----------------------------------------------------------------------===//
// MemorySpaceAttrInterface implementations for Lang and Target address space
// attributes
//===----------------------------------------------------------------------===//
namespace cir {

bool LangAddressSpaceAttr::isValidLoad(
    mlir::Type type, mlir::ptr::AtomicOrdering ordering,
    std::optional<int64_t> alignment, const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool LangAddressSpaceAttr::isValidStore(
    mlir::Type type, mlir::ptr::AtomicOrdering ordering,
    std::optional<int64_t> alignment, const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool LangAddressSpaceAttr::isValidAtomicOp(
    mlir::ptr::AtomicBinOp op, mlir::Type type,
    mlir::ptr::AtomicOrdering ordering, std::optional<int64_t> alignment,
    const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool LangAddressSpaceAttr::isValidAtomicXchg(
    mlir::Type type, mlir::ptr::AtomicOrdering successOrdering,
    mlir::ptr::AtomicOrdering failureOrdering, std::optional<int64_t> alignment,
    const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool LangAddressSpaceAttr::isValidAddrSpaceCast(
    mlir::Type tgt, mlir::Type src,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool LangAddressSpaceAttr::isValidPtrIntCast(
    mlir::Type intLikeTy, mlir::Type ptrLikeTy,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool TargetAddressSpaceAttr::isValidLoad(
    mlir::Type type, mlir::ptr::AtomicOrdering ordering,
    std::optional<int64_t> alignment, const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool TargetAddressSpaceAttr::isValidStore(
    mlir::Type type, mlir::ptr::AtomicOrdering ordering,
    std::optional<int64_t> alignment, const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool TargetAddressSpaceAttr::isValidAtomicOp(
    mlir::ptr::AtomicBinOp op, mlir::Type type,
    mlir::ptr::AtomicOrdering ordering, std::optional<int64_t> alignment,
    const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool TargetAddressSpaceAttr::isValidAtomicXchg(
    mlir::Type type, mlir::ptr::AtomicOrdering successOrdering,
    mlir::ptr::AtomicOrdering failureOrdering, std::optional<int64_t> alignment,
    const mlir::DataLayout *dataLayout,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool TargetAddressSpaceAttr::isValidAddrSpaceCast(
    mlir::Type tgt, mlir::Type src,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

bool TargetAddressSpaceAttr::isValidPtrIntCast(
    mlir::Type intLikeTy, mlir::Type ptrLikeTy,
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError) const {
  // NYI: address space validation not yet implemented.
  return false;
}

} // namespace cir

//===----------------------------------------------------------------------===//
// General CIR parsing / printing
//===----------------------------------------------------------------------===//

Attribute CIRDialect::parseAttribute(DialectAsmParser &parser,
                                     Type type) const {
  llvm::SMLoc typeLoc = parser.getCurrentLocation();
  llvm::StringRef mnemonic;
  Attribute genAttr;

  // First, try to parse the #cir<mnemonic ...> format where the mnemonic
  // is inside angle brackets.
  if (succeeded(parser.parseOptionalLess())) {
    // We're in the #cir<...> format. Parse the mnemonic keyword.
    if (failed(parser.parseKeyword(&mnemonic)))
      return Attribute();

    // Use the mnemonic to dispatch to the appropriate attribute parser.
    OptionalParseResult parseResult =
        generatedAttributeParser(parser, &mnemonic, type, genAttr);
    if (parseResult.has_value()) {
      // Parse the closing '>'
      if (failed(parser.parseGreater()))
        return Attribute();
      return genAttr;
    }
    parser.emitError(typeLoc, "unknown attribute `")
        << mnemonic << "` in dialect `cir`";
    return Attribute();
  }

  // Standard #cir.mnemonic<...> format
  OptionalParseResult parseResult =
      generatedAttributeParser(parser, &mnemonic, type, genAttr);
  if (parseResult.has_value())
    return genAttr;
  parser.emitError(typeLoc, "unknown attribute in CIR dialect");
  return Attribute();
}

void CIRDialect::printAttribute(Attribute attr, DialectAsmPrinter &os) const {
  if (failed(generatedAttributePrinter(attr, os)))
    llvm_unreachable("unexpected CIR attribute kind");
}

static void printRecordMembers(mlir::AsmPrinter &printer,
                               mlir::ArrayAttr members) {
  printer << '{';
  llvm::interleaveComma(members, printer);
  printer << '}';
}

static ParseResult parseRecordMembers(mlir::AsmParser &parser,
                                      mlir::ArrayAttr &members) {
  llvm::SmallVector<mlir::Attribute, 4> elts;

  auto delimiter = AsmParser::Delimiter::Braces;
  auto result = parser.parseCommaSeparatedList(delimiter, [&]() {
    mlir::TypedAttr attr;
    if (parser.parseAttribute(attr).failed())
      return mlir::failure();
    elts.push_back(attr);
    return mlir::success();
  });

  if (result.failed())
    return mlir::failure();

  members = mlir::ArrayAttr::get(parser.getContext(), elts);
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// ConstRecordAttr definitions
//===----------------------------------------------------------------------===//

LogicalResult
ConstRecordAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                        mlir::Type type, ArrayAttr members) {
  auto sTy = mlir::dyn_cast_if_present<cir::RecordType>(type);
  if (!sTy)
    return emitError() << "expected !cir.record type";

  // An identified record may be referred to before it is completed, and
  // reading a module back does exactly that: the attribute is materialized
  // while its record is still a declaration. There is no body to check
  // against yet, and the checks below hold once there is one.
  if (sTy.isIncomplete())
    return success();

  if (sTy.getMembers().size() != members.size())
    return emitError() << "number of elements must match";

  unsigned attrIdx = 0;
  for (auto &member : sTy.getMembers()) {
    auto m = mlir::cast<mlir::TypedAttr>(members[attrIdx]);
    if (member != m.getType())
      return emitError() << "element at index " << attrIdx << " has type "
                         << m.getType()
                         << " but the expected type for this element is "
                         << member;
    attrIdx++;
  }

  return success();
}

//===----------------------------------------------------------------------===//
// ConstUnionAttr definitions
//===----------------------------------------------------------------------===//

/// The number of fields of a union: its members, less the trailing padding
/// member of a padded union.
static unsigned getUnionFieldCount(cir::RecordType ty) {
  unsigned n = ty.getMembers().size();
  return ty.getPadded() && n > 0 ? n - 1 : n;
}

Attribute ConstUnionAttr::parse(AsmParser &parser, Type odsType) {
  llvm::SMLoc loc = parser.getCurrentLocation();
  auto unionTy = mlir::dyn_cast_if_present<cir::RecordType>(odsType);
  if (!unionTy) {
    parser.emitError(loc, "expected a !cir.record type for #cir.const_union");
    return {};
  }
  unsigned member = 0;
  mlir::TypedAttr value;
  bool zeroPadding = false;
  if (parser.parseLess() || parser.parseInteger(member) ||
      parser.parseEqual() || parser.parseAttribute(value))
    return {};
  if (succeeded(parser.parseOptionalComma())) {
    if (parser.parseKeyword("zero_padding"))
      return {};
    zeroPadding = true;
  }
  if (parser.parseGreater())
    return {};
  return getChecked([&] { return parser.emitError(loc); }, parser.getContext(),
                    unionTy, member, value, zeroPadding);
}

void ConstUnionAttr::print(AsmPrinter &printer) const {
  printer << '<' << getMember() << " = ";
  printer.printAttribute(getValue());
  if (getZeroPadding())
    printer << ", zero_padding";
  printer << '>';
}

LogicalResult
ConstUnionAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                       cir::RecordType type, unsigned member,
                       mlir::TypedAttr value, bool zeroPadding) {
  if (!type)
    return emitError() << "expected !cir.record type";
  if (!type.isUnion())
    return emitError() << "expected a union type, got " << type;
  if (!value)
    return emitError() << "expected a value for the active member";
  // As for ConstRecordAttr, a union read back from bytecode may still be a
  // declaration; the checks below hold once it has a body.
  if (type.isIncomplete())
    return success();
  unsigned numFields = getUnionFieldCount(type);
  if (member >= numFields)
    return emitError() << "member index " << member
                       << " is out of range for a union of " << numFields
                       << " fields";
  mlir::Type memberTy = type.getMembers()[member];
  if (value.getType() != memberTy)
    return emitError() << "value has type " << value.getType() << " but member "
                       << member << " has type " << memberTy;
  if (auto memberRec = mlir::dyn_cast<cir::RecordType>(memberTy);
      memberRec && memberRec.isUnion() &&
      mlir::isa<cir::ConstRecordAttr>(value))
    return emitError() << "the value of a union member must be a "
                          "#cir.const_union, #cir.zero or #cir.undef";
  return success();
}

mlir::Type ConstUnionAttr::getMemberType() const {
  return getType().getMembers()[getMember()];
}

mlir::TypedAttr cir::getUnionMemberValue(mlir::TypedAttr unionConst,
                                         unsigned member) {
  auto unionTy = mlir::dyn_cast_if_present<cir::RecordType>(
      unionConst ? unionConst.getType() : mlir::Type());
  if (!unionTy || !unionTy.isUnion() || unionTy.isIncomplete() ||
      member >= getUnionFieldCount(unionTy))
    return {};
  mlir::Type memberTy = unionTy.getMembers()[member];
  if (mlir::isa<cir::ZeroAttr>(unionConst))
    return cir::ZeroAttr::get(memberTy);
  if (mlir::isa<cir::UndefAttr>(unionConst))
    return cir::UndefAttr::get(memberTy);
  if (auto u = mlir::dyn_cast<cir::ConstUnionAttr>(unionConst))
    return u.getMember() == member ? u.getValue() : mlir::TypedAttr();
  return {};
}

mlir::TypedAttr cir::setUnionMember(mlir::TypedAttr prev, unsigned member,
                                    mlir::TypedAttr value,
                                    const CIRDataLayout &dl) {
  auto unionTy = mlir::dyn_cast_if_present<cir::RecordType>(
      prev ? prev.getType() : mlir::Type());
  if (!unionTy || !unionTy.isUnion() || unionTy.isIncomplete() || !value ||
      member >= getUnionFieldCount(unionTy))
    return {};
  mlir::Type memberTy = unionTy.getMembers()[member];
  if (value.getType() != memberTy)
    return {};
  uint64_t unionSize = dl.getTypeAllocSize(unionTy).getFixedValue();
  uint64_t memberSize = dl.getTypeAllocSize(memberTy).getFixedValue();
  bool hasPadding = memberSize < unionSize;

  bool paddingIsZero;
  if (mlir::isa<cir::ZeroAttr>(prev)) {
    paddingIsZero = true;
  } else if (mlir::isa<cir::UndefAttr>(prev)) {
    paddingIsZero = false;
  } else if (auto u = mlir::dyn_cast<cir::ConstUnionAttr>(prev)) {
    // A store writes only the member's bytes. When another, larger member
    // was active, its tail bytes stay, and no #cir.const_union holds them.
    if (u.getMember() != member &&
        dl.getTypeAllocSize(u.getMemberType()).getFixedValue() > memberSize)
      return {};
    paddingIsZero = u.getZeroPadding();
  } else {
    return {};
  }
  return cir::ConstUnionAttr::get(unionTy, member, value,
                                  hasPadding && paddingIsZero);
}

bool cir::containsConstUnion(mlir::Attribute attr) {
  if (!attr)
    return false;
  if (mlir::isa<cir::ConstUnionAttr>(attr))
    return true;
  if (auto rec = mlir::dyn_cast<cir::ConstRecordAttr>(attr))
    return llvm::any_of(rec.getMembers(), containsConstUnion);
  if (auto arr = mlir::dyn_cast<cir::ConstArrayAttr>(attr))
    if (auto elts = mlir::dyn_cast<mlir::ArrayAttr>(arr.getElts()))
      return llvm::any_of(elts, containsConstUnion);
  return false;
}

namespace {
/// Builds the constants that hold legalized union constants, with the rules
/// of CIRGen's ConstantAggregateBuilder (CIRGenExprConstant.cpp), so that a
/// #cir.const_union lowers to the constant CIRGen emits for the same union.
class UnionConstantLegalizer {
public:
  UnionConstantLegalizer(const cir::CIRDataLayout &dl, bool zeroGapPadding)
      : dl(dl), zeroGapPadding(zeroGapPadding) {}

  mlir::TypedAttr legalize(mlir::TypedAttr attr) {
    if (!cir::containsConstUnion(attr))
      return attr;
    if (auto u = mlir::dyn_cast<cir::ConstUnionAttr>(attr))
      return legalizeUnion(u);
    if (auto rec = mlir::dyn_cast<cir::ConstRecordAttr>(attr))
      return legalizeRecord(rec);
    if (auto arr = mlir::dyn_cast<cir::ConstArrayAttr>(attr))
      return legalizeArray(arr);
    return attr;
  }

private:
  const cir::CIRDataLayout &dl;
  bool zeroGapPadding;

  struct Element {
    mlir::TypedAttr value;
    uint64_t offset;
  };

  mlir::MLIRContext *ctx(mlir::Attribute a) const { return a.getContext(); }

  uint64_t size(mlir::Type ty) const {
    return dl.getTypeAllocSize(ty).getFixedValue();
  }
  uint64_t align(mlir::Type ty) const { return dl.getABITypeAlign(ty).value(); }

  /// CIRGen's isNullValue (CIRGenBuilder.h).
  static bool isNull(mlir::Attribute attr) {
    if (mlir::isa<cir::ZeroAttr>(attr))
      return true;
    if (auto p = mlir::dyn_cast<cir::ConstPtrAttr>(attr))
      return p.isNullValue();
    if (auto i = mlir::dyn_cast<cir::IntAttr>(attr))
      return i.isNullValue();
    if (auto b = mlir::dyn_cast<cir::BoolAttr>(attr))
      return !b.getValue();
    if (auto f = mlir::dyn_cast<cir::FPAttr>(attr)) {
      llvm::APFloat fv(+0.0);
      bool ignored;
      fv.convert(f.getValue().getSemantics(),
                 llvm::APFloat::rmNearestTiesToEven, &ignored);
      return fv.bitwiseIsEqual(f.getValue());
    }
    if (auto rec = mlir::dyn_cast<cir::ConstRecordAttr>(attr))
      return llvm::all_of(rec.getMembers(), [](mlir::Attribute m) {
        return mlir::isa<mlir::StringAttr>(m) || isNull(m);
      });
    if (auto arr = mlir::dyn_cast<cir::ConstArrayAttr>(attr)) {
      auto elts = mlir::dyn_cast<mlir::ArrayAttr>(arr.getElts());
      return elts && llvm::all_of(elts, isNull);
    }
    if (auto vec = mlir::dyn_cast<cir::ConstVectorAttr>(attr))
      return llvm::all_of(vec.getElts(), isNull);
    return false;
  }

  /// CIRGen's computePadding: undef bytes, or zeros for zero padding.
  mlir::TypedAttr padding(mlir::MLIRContext *c, uint64_t n, bool zero) const {
    auto u8 = cir::IntType::get(c, 8, /*isSigned=*/false);
    if (n > 1) {
      auto arrTy = cir::ArrayType::get(u8, n);
      if (zero) {
        llvm::SmallVector<mlir::Attribute> elts(n, cir::ZeroAttr::get(u8));
        return cir::ConstArrayAttr::get(arrTy, mlir::ArrayAttr::get(c, elts));
      }
      return cir::UndefAttr::get(arrTy);
    }
    return zero ? mlir::TypedAttr(cir::ZeroAttr::get(u8))
                : mlir::TypedAttr(cir::UndefAttr::get(u8));
  }

  /// CIRGen's ConstantAggregateBuilder for a record: add() of each element
  /// at its offset, then buildFrom(), which keeps a natural layout when one
  /// fits and packs the record otherwise.
  mlir::TypedAttr buildRecord(mlir::MLIRContext *c,
                              llvm::ArrayRef<Element> elems,
                              uint64_t desiredSize, cir::RecordType desired,
                              bool zeroPadding) {
    if (elems.empty())
      return cir::UndefAttr::get(desired);

    // add(): explicit padding before an element that a natural layout would
    // place too early; an element it would place too late, or misaligned,
    // ends the natural layout.
    llvm::SmallVector<Element> list;
    uint64_t sz = 0;
    bool naturalLayout = true;
    for (const Element &e : elems) {
      uint64_t a = align(e.value.getType());
      uint64_t alignedSize = llvm::alignTo(sz, a);
      if (alignedSize > e.offset || llvm::alignTo(e.offset, a) != e.offset)
        naturalLayout = false;
      else if (alignedSize < e.offset)
        list.push_back({padding(c, e.offset - sz, zeroPadding), sz});
      list.push_back(e);
      sz = e.offset + size(e.value.getType());
    }

    // buildFrom().
    uint64_t maxAlign = 1;
    for (const Element &e : list)
      maxAlign = std::max(maxAlign, align(e.value.getType()));
    uint64_t alignedSize = llvm::alignTo(sz, maxAlign);
    bool packed = false;
    llvm::SmallVector<mlir::Attribute> unpacked, packedElts;
    if (desiredSize < alignedSize ||
        llvm::alignTo(desiredSize, maxAlign) != desiredSize) {
      naturalLayout = false;
      packed = true;
    } else {
      for (const Element &e : list)
        unpacked.push_back(e.value);
      if (desiredSize > alignedSize)
        unpacked.push_back(padding(c, desiredSize - sz, zeroPadding));
    }
    if (!naturalLayout) {
      uint64_t sizeSoFar = 0;
      for (const Element &e : list) {
        uint64_t naturalOffset =
            llvm::alignTo(sizeSoFar, align(e.value.getType()));
        if (e.offset != naturalOffset)
          packed = true;
        if (e.offset != sizeSoFar)
          packedElts.push_back(padding(c, e.offset - sizeSoFar, zeroPadding));
        packedElts.push_back(e.value);
        sizeSoFar = e.offset + size(e.value.getType());
      }
      if (packed && sizeSoFar < desiredSize)
        packedElts.push_back(padding(c, desiredSize - sizeSoFar, zeroPadding));
    }

    // getCompleteRecordType() and getConstRecordOrZeroAttr().
    llvm::ArrayRef<mlir::Attribute> fields = packed ? packedElts : unpacked;
    llvm::SmallVector<mlir::Type> types;
    for (mlir::Attribute f : fields)
      types.push_back(mlir::cast<mlir::TypedAttr>(f).getType());
    auto recTy = cir::RecordType::get(c, types, packed, /*padded=*/false,
                                      cir::RecordType::Struct);
    if (desired && desired.isLayoutIdentical(recTy))
      recTy = desired;
    if (llvm::all_of(fields, isNull))
      return cir::ZeroAttr::get(recTy);
    return cir::ConstRecordAttr::get(recTy, mlir::ArrayAttr::get(c, fields));
  }

  mlir::TypedAttr legalizeUnion(cir::ConstUnionAttr u) {
    cir::RecordType unionTy = u.getType();
    // The verifier accepts a union that is still a declaration; its size is
    // not known, so neither is its padding.
    if (unionTy.isIncomplete())
      return {};
    mlir::TypedAttr value = legalize(u.getValue());
    if (!value)
      return {};
    Element e{value, 0};
    return buildRecord(u.getContext(), e, size(unionTy), unionTy,
                       u.getZeroPadding());
  }

  mlir::TypedAttr legalizeRecord(cir::ConstRecordAttr rec) {
    auto recTy = mlir::cast<cir::RecordType>(rec.getType());
    if (recTy.isUnion()) {
      // The all-members form: its storage member is the one lowering reads.
      mlir::Type storage = recTy.getStorageMember(dl.layout);
      auto members = rec.getMembers();
      unsigned numFields = getUnionFieldCount(recTy);
      for (unsigned i = 0; i < numFields; ++i)
        if (recTy.getMembers()[i] == storage) {
          bool zero = recTy.getPadded() && !members.empty() &&
                      isNull(members[members.size() - 1]);
          return legalize(cir::ConstUnionAttr::get(
              recTy, i, mlir::cast<mlir::TypedAttr>(members[i]), zero));
        }
      return {};
    }
    llvm::SmallVector<Element> elems;
    for (auto [i, m] : llvm::enumerate(rec.getMembers())) {
      mlir::TypedAttr v = legalize(mlir::cast<mlir::TypedAttr>(m));
      if (!v)
        return {};
      elems.push_back({v, recTy.getElementOffset(dl.layout, i)});
    }
    return buildRecord(rec.getContext(), elems, size(recTy), recTy,
                       zeroGapPadding);
  }

  mlir::TypedAttr legalizeArray(cir::ConstArrayAttr arr) {
    auto arrTy = mlir::cast<cir::ArrayType>(arr.getType());
    auto elts = mlir::cast<mlir::ArrayAttr>(arr.getElts());
    llvm::SmallVector<mlir::Attribute> legal;
    mlir::Type common;
    bool homogeneous = true;
    for (mlir::Attribute e : elts) {
      mlir::TypedAttr v = legalize(mlir::cast<mlir::TypedAttr>(e));
      if (!v)
        return {};
      if (!common)
        common = v.getType();
      else if (v.getType() != common)
        homogeneous = false;
      legal.push_back(v);
    }
    mlir::MLIRContext *c = arr.getContext();
    uint64_t bound = arrTy.getSize();
    // CIRGen's emitArrayConstant: an array whose elements are all null is a
    // #cir.zero of the array's own type.
    if (llvm::all_of(legal, isNull))
      return cir::ZeroAttr::get(arrTy);
    if (homogeneous && common)
      return cir::ConstArrayAttr::get(cir::ArrayType::get(common, bound),
                                      mlir::ArrayAttr::get(c, legal),
                                      arr.getTrailingZerosNum());
    // CIRGen's emitArrayConstant: elements of different types make a packed
    // record of all of them, the trailing zeros included.
    while (legal.size() < bound)
      legal.push_back(cir::ZeroAttr::get(arrTy.getElementType()));
    llvm::SmallVector<mlir::Type> types;
    for (mlir::Attribute f : legal)
      types.push_back(mlir::cast<mlir::TypedAttr>(f).getType());
    auto recTy =
        cir::RecordType::get(c, types, /*packed=*/true,
                             /*padded=*/false, cir::RecordType::Struct);
    return cir::ConstRecordAttr::get(recTy, mlir::ArrayAttr::get(c, legal));
  }
};
} // namespace

mlir::TypedAttr cir::legalizeUnionConstants(mlir::TypedAttr attr,
                                            const CIRDataLayout &dl,
                                            bool zeroGapPadding) {
  if (!attr)
    return {};
  return UnionConstantLegalizer(dl, zeroGapPadding).legalize(attr);
}

//===----------------------------------------------------------------------===//
// OptInfoAttr definitions
//===----------------------------------------------------------------------===//

LogicalResult OptInfoAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                                  unsigned level, unsigned size) {
  if (level > 3)
    return emitError()
           << "optimization level must be between 0 and 3 inclusive";
  if (size > 2)
    return emitError()
           << "size optimization level must be between 0 and 2 inclusive";
  return success();
}

//===----------------------------------------------------------------------===//
// ConstPtrAttr definitions
//===----------------------------------------------------------------------===//

// TODO(CIR): Consider encoding the null value differently and use conditional
// assembly format instead of custom parsing/printing.
static ParseResult parseConstPtr(AsmParser &parser, mlir::IntegerAttr &value) {

  if (parser.parseOptionalKeyword("null").succeeded()) {
    value = parser.getBuilder().getI64IntegerAttr(0);
    return success();
  }

  return parser.parseAttribute(value);
}

static void printConstPtr(AsmPrinter &p, mlir::IntegerAttr value) {
  if (!value.getInt())
    p << "null";
  else
    p << value;
}

//===----------------------------------------------------------------------===//
// IntAttr definitions
//===----------------------------------------------------------------------===//

template <typename IntT>
static bool isTooLargeForType(const mlir::APInt &value, IntT expectedValue) {
  if constexpr (std::is_signed_v<IntT>) {
    return value.getSExtValue() != expectedValue;
  } else {
    return value.getZExtValue() != expectedValue;
  }
}

template <typename IntT>
static mlir::ParseResult parseIntLiteralImpl(mlir::AsmParser &p,
                                             llvm::APInt &value,
                                             cir::IntTypeInterface ty) {
  IntT ivalue;
  const bool isSigned = ty.isSigned();
  if (p.parseInteger(ivalue))
    return p.emitError(p.getCurrentLocation(), "expected integer value");

  value = mlir::APInt(ty.getWidth(), ivalue, isSigned, /*implicitTrunc=*/true);
  if (isTooLargeForType(value, ivalue))
    return p.emitError(p.getCurrentLocation(),
                       "integer value too large for the given type");

  return success();
}

mlir::ParseResult parseIntLiteral(mlir::AsmParser &parser, llvm::APInt &value,
                                  cir::IntTypeInterface ty) {
  // For integer types wider than 64 bits, use APInt-based parsing to avoid
  // narrowing to int64_t/uint64_t.
  if (ty.getWidth() > 64) {
    bool isNegative = succeeded(parser.parseOptionalMinus());
    APInt absValue;
    auto result = parser.parseOptionalInteger(absValue);
    if (!result.has_value())
      return parser.emitError(parser.getCurrentLocation(),
                              "expected integer value");
    if (result.value())
      return failure();
    // Extend or truncate to the target width.
    if (absValue.getBitWidth() < ty.getWidth())
      absValue = absValue.zext(ty.getWidth());
    else if (absValue.getBitWidth() > ty.getWidth())
      absValue = absValue.trunc(ty.getWidth());
    value = isNegative ? -absValue : absValue;
    return success();
  }
  if (ty.isSigned())
    return parseIntLiteralImpl<int64_t>(parser, value, ty);
  return parseIntLiteralImpl<uint64_t>(parser, value, ty);
}

void printIntLiteral(mlir::AsmPrinter &p, llvm::APInt value,
                     cir::IntTypeInterface ty) {
  llvm::SmallString<32> str;
  value.toString(str, /*radix=*/10, ty.isSigned());
  p << str;
}

LogicalResult IntAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                              cir::IntTypeInterface type, llvm::APInt value) {
  if (value.getBitWidth() != type.getWidth())
    return emitError() << "type and value bitwidth mismatch: "
                       << type.getWidth() << " != " << value.getBitWidth();
  return success();
}

//===----------------------------------------------------------------------===//
// FPAttr definitions
//===----------------------------------------------------------------------===//

static void printFloatLiteral(AsmPrinter &p, APFloat value, Type ty) {
  // The parser reads a decimal literal as a double and converts it, so a value
  // that a double does not hold exactly, as most long double and __float128
  // values are not, would come back as another value. Those are printed as
  // their bit pattern in hexadecimal, which the parser reads exactly.
  APFloat asDouble = value;
  bool losesInfo = false;
  asDouble.convert(APFloat::IEEEdouble(), APFloat::rmNearestTiesToEven,
                   &losesInfo);
  if (!losesInfo) {
    p << value;
    return;
  }
  llvm::SmallString<40> hex;
  value.bitcastToAPInt().toString(hex, /*Radix=*/16, /*Signed=*/false,
                                  /*formatAsCLiteral=*/true);
  p << hex;
}

static ParseResult parseFloatLiteral(AsmParser &parser,
                                     FailureOr<APFloat> &value,
                                     cir::FPTypeInterface fpType) {

  APFloat parsedValue(0.0);
  if (parser.parseFloat(fpType.getFloatSemantics(), parsedValue))
    return failure();

  value.emplace(parsedValue);
  return success();
}

FPAttr FPAttr::getZero(Type type) {
  return get(type,
             APFloat::getZero(
                 mlir::cast<cir::FPTypeInterface>(type).getFloatSemantics()));
}

LogicalResult FPAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                             cir::FPTypeInterface fpType, APFloat value) {
  if (APFloat::SemanticsToEnum(fpType.getFloatSemantics()) !=
      APFloat::SemanticsToEnum(value.getSemantics()))
    return emitError() << "floating-point semantics mismatch";

  return success();
}

//===----------------------------------------------------------------------===//
// ConstComplexAttr definitions
//===----------------------------------------------------------------------===//

LogicalResult
ConstComplexAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                         cir::ComplexType type, mlir::TypedAttr real,
                         mlir::TypedAttr imag) {
  mlir::Type elemType = type.getElementType();
  if (real.getType() != elemType)
    return emitError()
           << "type of the real part does not match the complex type";

  if (imag.getType() != elemType)
    return emitError()
           << "type of the imaginary part does not match the complex type";

  return success();
}

//===----------------------------------------------------------------------===//
// CUDAVarRegistrationInfoAttr definitions
//===----------------------------------------------------------------------===//

void CUDAVarRegistrationInfoAttr::print(AsmPrinter &p) const {
  p << "<" << stringifyEnum(getKind());
  if (getIsExtern())
    p << ", extern";
  if (getIsConstant())
    p << ", constant";
  if (getIsManaged())
    p << ", managed";
  if (getIsNormalized())
    p << ", normalized";
  // The surface/texture kind is only meaningful for surfaces and textures, so
  // do not clutter the far more common variable case with it.
  if (getKind() != CUDADeviceVarKind::Variable)
    p << ", type = " << getSurfTexType();
  p << ">";
}

Attribute CUDAVarRegistrationInfoAttr::parse(AsmParser &parser, Type odsType) {
  if (parser.parseLess())
    return {};

  // Parse the device variable kind (Variable, Surface, Texture)
  StringRef kindStr;
  if (parser.parseKeyword(&kindStr))
    return {};

  auto kind = symbolizeCUDADeviceVarKind(kindStr);
  if (!kind) {
    parser.emitError(parser.getCurrentLocation(),
                     "unknown device variable kind: ")
        << kindStr;
    return {};
  }

  // Parse optional flags: extern, constant, managed, normalized, type = N
  bool isExtern = false;
  bool isConstant = false;
  bool isManaged = false;
  bool isNormalized = false;
  int surfTexType = 0;

  while (parser.parseOptionalGreater().failed()) {
    if (parser.parseComma())
      return {};

    StringRef flag;
    if (parser.parseKeyword(&flag))
      return {};

    if (flag == "extern")
      isExtern = true;
    else if (flag == "constant")
      isConstant = true;
    else if (flag == "managed")
      isManaged = true;
    else if (flag == "normalized")
      isNormalized = true;
    else if (flag == "type") {
      if (parser.parseEqual() || parser.parseInteger(surfTexType))
        return {};
    } else {
      parser.emitError(parser.getCurrentLocation(), "unknown flag: ") << flag;
      return {};
    }
  }

  return get(parser.getContext(), *kind, isExtern, isConstant, isManaged,
             surfTexType, isNormalized);
}

//===----------------------------------------------------------------------===//
// DataMemberAttr definitions
//===----------------------------------------------------------------------===//

LogicalResult DataMemberAttr::verify(
    function_ref<InFlightDiagnostic()> emitError, cir::DataMemberType ty,
    std::optional<unsigned> memberIndex, std::optional<unsigned> offsetBytes) {
  // DataMemberAttr without a given index or offset represents a null value.
  if (!memberIndex.has_value() && !offsetBytes.has_value())
    return success();

  // Can't have both member_index and offset_bytes.
  if (memberIndex.has_value() && offsetBytes.has_value())
    return emitError()
           << "cannot specify both member_index and offset_bytes in "
              "#cir.data_member";

  // offset_bytes mode: no further validation needed (byte offset is opaque).
  if (offsetBytes.has_value())
    return success();

  cir::RecordType recTy = ty.getClassTy();
  if (recTy.isIncomplete())
    return emitError()
           << "incomplete 'cir.record' cannot be used to build a non-null "
              "data member pointer";

  unsigned memberIndexValue = memberIndex.value();
  if (memberIndexValue >= recTy.getNumElements())
    return emitError()
           << "member index of a #cir.data_member attribute is out of range";

  mlir::Type memberTy = recTy.getMembers()[memberIndexValue];
  if (memberTy != ty.getMemberTy()) {
    // Allow anonymous union/struct members: the field at the given index may
    // be a union/struct RecordType containing the actual member type. This
    // happens with IndirectFieldDecl (e.g., pointer to member of anonymous
    // union or anonymous struct member). Check recursively for nested
    // anonymous struct/union (e.g., union { struct { int x; }; }).
    bool validIndirect = false;
    llvm::SmallVector<cir::RecordType, 4> worklist;
    if (auto innerRec = mlir::dyn_cast<cir::RecordType>(memberTy))
      worklist.push_back(innerRec);
    while (!worklist.empty() && !validIndirect) {
      auto rec = worklist.pop_back_val();
      for (mlir::Type t : rec.getMembers()) {
        if (t == ty.getMemberTy()) {
          validIndirect = true;
          break;
        }
        if (auto nestedRec = mlir::dyn_cast<cir::RecordType>(t))
          worklist.push_back(nestedRec);
      }
    }
    if (!validIndirect)
      return emitError()
             << "member type of a #cir.data_member attribute must match the "
                "attribute type";
  }

  return success();
}

Attribute DataMemberAttr::parse(AsmParser &parser, Type odsType) {
  auto ty = mlir::dyn_cast<cir::DataMemberType>(odsType);
  if (!ty) {
    parser.emitError(parser.getCurrentLocation(),
                     "invalid kind of type specified");
    return {};
  }
  auto loc = parser.getCurrentLocation();

  if (parser.parseLess())
    return {};

  // Try "null"
  if (succeeded(parser.parseOptionalKeyword("null"))) {
    if (parser.parseGreater())
      return {};
    return parser.getChecked<DataMemberAttr>(
        loc, parser.getContext(), ty, std::optional<unsigned>(std::nullopt),
        std::optional<unsigned>(std::nullopt));
  }

  // Try "offset_bytes = N"
  if (succeeded(parser.parseOptionalKeyword("offset_bytes"))) {
    if (parser.parseEqual())
      return {};
    unsigned offsetBytes;
    if (parser.parseInteger(offsetBytes))
      return {};
    if (parser.parseGreater())
      return {};
    return parser.getChecked<DataMemberAttr>(
        loc, parser.getContext(), ty, std::optional<unsigned>(std::nullopt),
        std::optional<unsigned>(offsetBytes));
  }

  // Otherwise, parse a member index.
  unsigned memberIndex;
  if (parser.parseInteger(memberIndex))
    return {};
  if (parser.parseGreater())
    return {};
  return parser.getChecked<DataMemberAttr>(
      loc, parser.getContext(), ty, std::optional<unsigned>(memberIndex),
      std::optional<unsigned>(std::nullopt));
}

void DataMemberAttr::print(AsmPrinter &printer) const {
  printer << "<";
  if (getOffsetBytes().has_value()) {
    printer << "offset_bytes = " << getOffsetBytes().value();
  } else if (getMemberIndex().has_value()) {
    printer << getMemberIndex().value();
  } else {
    printer << "null";
  }
  printer << ">";
}

//===----------------------------------------------------------------------===//
// MethodAttr definitions
//===----------------------------------------------------------------------===//

LogicalResult MethodAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                                 cir::MethodType type,
                                 std::optional<FlatSymbolRefAttr> symbol,
                                 std::optional<uint64_t> vtable_offset,
                                 int64_t this_adjustment,
                                 std::optional<uint64_t> ptrauth_discriminator,
                                 bool noCFI) {
  if (symbol.has_value() && vtable_offset.has_value())
    return emitError()
           << "at most one of symbol and vtable_offset can be present "
              "in #cir.method";
  if (ptrauth_discriminator && !symbol)
    return emitError() << "ptrauth_discriminator requires a non-virtual symbol "
                          "in #cir.method";
  if (noCFI && !symbol)
    return emitError() << "no_cfi requires a non-virtual symbol in #cir.method";

  return success();
}

Attribute MethodAttr::parse(AsmParser &parser, Type odsType) {
  auto ty = mlir::cast<cir::MethodType>(odsType);

  if (parser.parseLess().failed())
    return {};

  // Try to parse the null pointer constant.
  if (parser.parseOptionalKeyword("null").succeeded()) {
    if (parser.parseGreater().failed())
      return {};
    return get(ty);
  }

  // Try to parse a flat symbol ref for a pointer to non-virtual member
  // function.
  FlatSymbolRefAttr symbol;
  mlir::OptionalParseResult parseSymbolRefResult =
      parser.parseOptionalAttribute(symbol);
  if (parseSymbolRefResult.has_value()) {
    if (parseSymbolRefResult.value().failed())
      return {};
    // Parse optional ", adj = <int>" for this-adjustment.
    int64_t thisAdj = 0;
    std::optional<uint64_t> ptrauthDisc;
    bool noCFI = false;
    while (parser.parseOptionalComma().succeeded()) {
      if (parser.parseOptionalKeyword("adj").succeeded()) {
        if (parser.parseEqual() || parser.parseInteger(thisAdj))
          return {};
        continue;
      }
      if (parser.parseOptionalKeyword("ptrauth_discriminator").succeeded()) {
        if (parser.parseEqual())
          return {};
        uint64_t disc = 0;
        if (parser.parseInteger(disc))
          return {};
        ptrauthDisc = disc;
        continue;
      }
      if (parser.parseKeyword("no_cfi") || parser.parseEqual())
        return {};
      if (parser.parseOptionalKeyword("true").succeeded()) {
        noCFI = true;
        continue;
      }
      if (parser.parseKeyword("false"))
        return {};
    }
    if (parser.parseGreater().failed())
      return {};
    if (ptrauthDisc)
      return get(ty, symbol, thisAdj, *ptrauthDisc, noCFI);
    return get(ty, symbol, thisAdj, noCFI);
  }

  // Parse a uint64 that represents the vtable offset.
  std::uint64_t vtableOffset = 0;
  if (parser.parseKeyword("vtable_offset"))
    return {};
  if (parser.parseEqual())
    return {};
  if (parser.parseInteger(vtableOffset))
    return {};

  // Parse optional ", adj = <int>" for this-adjustment.
  int64_t thisAdj = 0;
  if (parser.parseOptionalComma().succeeded()) {
    if (parser.parseKeyword("adj") || parser.parseEqual() ||
        parser.parseInteger(thisAdj))
      return {};
  }

  if (parser.parseGreater().failed())
    return {};

  return get(ty, vtableOffset, thisAdj);
}

void MethodAttr::print(AsmPrinter &printer) const {
  auto symbol = getSymbol();
  auto vtableOffset = getVtableOffset();
  auto thisAdj = getThisAdjustment();
  auto ptrauthDisc = getPtrauthDiscriminator();
  bool noCFI = getNoCFI();

  printer << '<';
  if (symbol.has_value()) {
    printer << *symbol;
    if (thisAdj != 0)
      printer << ", adj = " << thisAdj;
    if (ptrauthDisc)
      printer << ", ptrauth_discriminator = " << *ptrauthDisc;
    if (noCFI)
      printer << ", no_cfi = true";
  } else if (vtableOffset.has_value()) {
    printer << "vtable_offset = " << *vtableOffset;
    if (thisAdj != 0)
      printer << ", adj = " << thisAdj;
  } else {
    printer << "null";
  }
  printer << '>';
}

//===----------------------------------------------------------------------===//
// GlobalViewAttr definitions
//===----------------------------------------------------------------------===//

Attribute GlobalViewAttr::parse(AsmParser &parser, Type odsType) {
  llvm::SMLoc loc = parser.getCurrentLocation();
  if (parser.parseLess())
    return {};

  FlatSymbolRefAttr symbol;
  if (parser.parseAttribute(symbol))
    return {};

  // The remaining members are all optional and independently skippable. Each is
  // keyed on a distinct leading token so any present/absent subset reparses.
  ArrayAttr indices;
  IntegerAttr rawByteOffset;
  IntegerAttr addrAdjustment;
  DenseI32ArrayAttr inRange;
  bool noCFI = false;
  bool inbounds = false;
  while (parser.parseOptionalComma().succeeded()) {
    if (parser.parseOptionalKeyword("byte_offset").succeeded()) {
      if (parser.parseEqual() || parser.parseAttribute(rawByteOffset))
        return {};
      continue;
    }
    if (parser.parseOptionalKeyword("addr_adjustment").succeeded()) {
      if (parser.parseEqual() || parser.parseAttribute(addrAdjustment))
        return {};
      continue;
    }
    if (parser.parseOptionalKeyword("inrange").succeeded()) {
      if (parser.parseEqual() || parser.parseAttribute(inRange))
        return {};
      continue;
    }
    if (parser.parseOptionalKeyword("no_cfi").succeeded()) {
      if (parser.parseEqual())
        return {};
      if (parser.parseOptionalKeyword("true").succeeded())
        noCFI = true;
      else if (parser.parseKeyword("false"))
        return {};
      continue;
    }
    if (parser.parseOptionalKeyword("inbounds").succeeded()) {
      if (parser.parseEqual())
        return {};
      if (parser.parseOptionalKeyword("true").succeeded())
        inbounds = true;
      else if (parser.parseKeyword("false"))
        return {};
      continue;
    }
    // The only comma-led member without a keyword is $indices, an array.
    if (parser.parseAttribute(indices))
      return {};
  }

  if (parser.parseGreater())
    return {};

  return parser.getChecked<GlobalViewAttr>(
      loc, parser.getContext(), odsType, symbol, indices, rawByteOffset,
      addrAdjustment, inRange, noCFI, inbounds);
}

void GlobalViewAttr::print(AsmPrinter &printer) const {
  printer << '<' << getSymbol();
  if (ArrayAttr indices = getIndices())
    printer << ", " << indices;
  if (IntegerAttr rawByteOffset = getRawByteOffset())
    printer << ", byte_offset = " << rawByteOffset;
  if (IntegerAttr addrAdjustment = getAddrAdjustment())
    printer << ", addr_adjustment = " << addrAdjustment;
  if (DenseI32ArrayAttr inRange = getInRange())
    printer << ", inrange = " << inRange;
  if (getNoCFI())
    printer << ", no_cfi = true";
  if (getInbounds())
    printer << ", inbounds = true";
  printer << '>';
}

//===----------------------------------------------------------------------===//
// CIR GlobalViewDiffAttr
//===----------------------------------------------------------------------===//

// The operands' own types are printed and parsed here rather than left to
// MLIR.
//
// GlobalViewAttr::print never emits its type -- standalone, the type comes
// from MLIR's self-type mechanism afterwards. Nested inside this attribute
// there is no such afterwards, so the type was simply dropped and re-parsing
// produced an operand whose type is null. That null then reached MLIR's alias
// walk and its bytecode numbering, both of which dereference it.
//
// Round-tripping the operand types removes the null at its source, which is
// CIR's own printer, rather than asking MLIR to tolerate it. They are required
// on the way in, so text written before this change -- whose operands carry no
// type -- does not parse. That is deliberate: accepting it would reintroduce
// the null this exists to eliminate.
//===----------------------------------------------------------------------===//
// CIR GlobalViewDiffAttr
//===----------------------------------------------------------------------===//

// The assembly format keeps the operand types alive, so text can no longer
// produce an untyped operand. get() still can, and printing one would crash
// the AsmPrinter's alias walk, so it is rejected here.
//
// Nulls are checked before types: getType() on a null attribute dereferences,
// so the verifier would otherwise crash on exactly the input it rejects.
LogicalResult
GlobalViewDiffAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                           Type type, GlobalViewAttr lhs, GlobalViewAttr rhs) {
  if (!lhs || !rhs)
    return emitError() << "global_view_diff requires both operands";
  if (!type)
    return emitError() << "global_view_diff requires a type";
  if (!lhs.getType() || !rhs.getType())
    return emitError() << "global_view_diff operands must each carry a type; "
                          "an untyped operand cannot be printed and read back";
  return success();
}

//===----------------------------------------------------------------------===//
// CIR ConstArrayAttr
//===----------------------------------------------------------------------===//

LogicalResult
ConstArrayAttr::verify(function_ref<InFlightDiagnostic()> emitError, Type type,
                       Attribute elts, int64_t trailingZerosNum) {

  if (!(mlir::isa<ArrayAttr, StringAttr>(elts)))
    return emitError() << "constant array expects ArrayAttr or StringAttr";

  if (auto strAttr = mlir::dyn_cast<StringAttr>(elts)) {
    const auto arrayTy = mlir::cast<ArrayType>(type);
    const auto intTy = mlir::dyn_cast<IntType>(arrayTy.getElementType());

    // TODO: add CIR type for char.
    if (!intTy || intTy.getWidth() != 8)
      return emitError()
             << "constant array element for string literals expects "
                "!cir.int<u, 8> element type";
    return success();
  }

  assert(mlir::isa<ArrayAttr>(elts));
  const auto arrayAttr = mlir::cast<mlir::ArrayAttr>(elts);
  const auto arrayTy = mlir::cast<ArrayType>(type);

  // Make sure both number of elements and subelement types match type.
  if (arrayTy.getSize() != arrayAttr.size() + trailingZerosNum)
    return emitError() << "constant array size should match type size";
  return success();
}

Attribute ConstArrayAttr::parse(AsmParser &parser, Type type) {
  mlir::FailureOr<Type> resultTy;
  mlir::FailureOr<Attribute> resultVal;

  // Parse literal '<'
  if (parser.parseLess())
    return {};

  // Parse variable 'value'
  resultVal = FieldParser<Attribute>::parse(parser);
  if (failed(resultVal)) {
    parser.emitError(
        parser.getCurrentLocation(),
        "failed to parse ConstArrayAttr parameter 'value' which is "
        "to be a `Attribute`");
    return {};
  }

  // An explicit `: <type>` may follow either spelling of the value. It is
  // optional for an ArrayAttr, whose type comes from the enclosing context,
  // and for a typed attribute, which carries its own -- but a bare string
  // literal has neither, so for that one it is the only thing that says what
  // the array is.
  if (parser.parseOptionalColon().succeeded()) {
    resultTy = FieldParser<Type>::parse(parser);
    if (failed(resultTy)) {
      parser.emitError(parser.getCurrentLocation(),
                       "failed to parse ConstArrayAttr parameter 'type' which "
                       "is to be a `::mlir::Type`");
      return {};
    }
  } else if (mlir::isa<ArrayAttr>(*resultVal)) {
    // ArrayAttrs have per-element type, not the type of the array...
    resultTy = type;
  } else {
    auto ta = mlir::dyn_cast<TypedAttr>(*resultVal);
    if (!ta) {
      parser.emitError(parser.getCurrentLocation(),
                       "expected typed attribute or explicit type for "
                       "constant array elements");
      return {};
    }
    resultTy = ta.getType();
    if (mlir::isa<mlir::NoneType>(*resultTy)) {
      parser.emitError(parser.getCurrentLocation(),
                       "expected type declaration for string literal");
      return {};
    }
    // A typed string is typed by its own characters; with trailing zeros the
    // array is longer. The type that follows the attribute says how long.
    if (auto arrayTy = mlir::dyn_cast_if_present<cir::ArrayType>(type)) {
      auto stringTy = mlir::dyn_cast<cir::ArrayType>(*resultTy);
      if (!stringTy || stringTy.getElementType() != arrayTy.getElementType() ||
          arrayTy.getSize() < stringTy.getSize()) {
        parser.emitError(parser.getCurrentLocation(),
                         "constant array type does not hold its string");
        return {};
      }
      resultTy = type;
    }
  }

  unsigned zeros = 0;
  if (parser.parseOptionalComma().succeeded()) {
    if (parser.parseOptionalKeyword("trailing_zeros").succeeded()) {
      unsigned typeSize =
          mlir::cast<cir::ArrayType>(resultTy.value()).getSize();
      mlir::Attribute elts = resultVal.value();
      if (auto str = mlir::dyn_cast<mlir::StringAttr>(elts))
        zeros = typeSize - str.size();
      else
        zeros = typeSize - mlir::cast<mlir::ArrayAttr>(elts).size();
    } else {
      return {};
    }
  }

  // Parse literal '>'
  if (parser.parseGreater())
    return {};

  return parser.getChecked<ConstArrayAttr>(
      parser.getCurrentLocation(), parser.getContext(), resultTy.value(),
      resultVal.value(), zeros);
}

void ConstArrayAttr::print(AsmPrinter &printer) const {
  printer << "<";
  printer.printStrippedAttrOrType(getElts());
  // A string literal prints as just the literal when its attribute carries no
  // type of its own, and the parser has no way to guess one. Printing the
  // array type keeps that case readable back in.
  if (!mlir::isa<mlir::ArrayAttr>(getElts())) {
    auto typed = mlir::dyn_cast<mlir::TypedAttr>(getElts());
    if (!typed || mlir::isa<mlir::NoneType>(typed.getType()))
      printer << " : " << getType();
  }
  if (getTrailingZerosNum())
    printer << ", trailing_zeros";
  printer << ">";
}

//===----------------------------------------------------------------------===//
// CIR ConstVectorAttr
//===----------------------------------------------------------------------===//

LogicalResult
cir::ConstVectorAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                             Type type, ArrayAttr elts) {

  if (!mlir::isa<cir::VectorType>(type))
    return emitError() << "type of cir::ConstVectorAttr is not a "
                          "cir::VectorType: "
                       << type;

  const auto vecType = mlir::cast<cir::VectorType>(type);

  if (vecType.getSize() != elts.size())
    return emitError()
           << "number of constant elements should match vector size";

  // Check if the types of the elements match
  LogicalResult elementTypeCheck = success();
  elts.walkImmediateSubElements(
      [&](Attribute element) {
        if (elementTypeCheck.failed()) {
          // An earlier element didn't match
          return;
        }
        auto typedElement = mlir::dyn_cast<TypedAttr>(element);
        if (!typedElement ||
            typedElement.getType() != vecType.getElementType()) {
          elementTypeCheck = failure();
          emitError() << "constant type should match vector element type";
        }
      },
      [&](Type) {});

  return elementTypeCheck;
}

//===----------------------------------------------------------------------===//
// CIR VTableAttr
//===----------------------------------------------------------------------===//

LogicalResult cir::VTableAttr::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError, mlir::Type type,
    mlir::ArrayAttr data) {
  auto sTy = mlir::dyn_cast_if_present<cir::RecordType>(type);
  if (!sTy)
    return emitError() << "expected !cir.record type result";
  if (sTy.getMembers().empty() || data.empty())
    return emitError() << "expected record type with one or more subtype";

  if (cir::ConstRecordAttr::verify(emitError, type, data).failed())
    return failure();

  for (const auto &element : data.getAsRange<mlir::Attribute>()) {
    const auto &constArrayAttr = mlir::dyn_cast<cir::ConstArrayAttr>(element);
    if (!constArrayAttr)
      return emitError() << "expected constant array subtype";

    LogicalResult eltTypeCheck = success();
    auto arrayElts = mlir::cast<ArrayAttr>(constArrayAttr.getElts());
    arrayElts.walkImmediateSubElements(
        [&](mlir::Attribute attr) {
          if (mlir::isa<ConstPtrAttr, GlobalViewAttr, GlobalViewDiffAttr,
                        IntAttr>(attr))
            return;

          eltTypeCheck = emitError()
                         << "expected GlobalViewAttr, GlobalViewDiffAttr, "
                            "ConstPtrAttr, or IntAttr";
        },
        [&](mlir::Type type) {});
    if (eltTypeCheck.failed())
      return eltTypeCheck;
  }
  return success();
}

//===----------------------------------------------------------------------===//
// CmpThreeWayInfoAttr definitions
//===----------------------------------------------------------------------===//

std::string CmpThreeWayInfoAttr::getAlias() const {
  std::string alias = "cmp3way_info";

  if (getOrdering() == CmpOrdering::Strong)
    alias.append("_strong_");
  else
    alias.append("_partial_");

  auto appendInt = [&](int64_t value) {
    if (value < 0) {
      alias.push_back('n');
      value = -value;
    }
    alias.append(std::to_string(value));
  };

  alias.append("lt");
  appendInt(getLt());
  alias.append("eq");
  appendInt(getEq());
  alias.append("gt");
  appendInt(getGt());

  if (auto unordered = getUnordered()) {
    alias.append("un");
    appendInt(unordered.value());
  }

  return alias;
}

LogicalResult
CmpThreeWayInfoAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                            CmpOrdering ordering, int64_t lt, int64_t eq,
                            int64_t gt, std::optional<int64_t> unordered) {
  // The presense of unordered must match the value of ordering.
  if (ordering == CmpOrdering::Strong && unordered)
    return emitError() << "strong ordering does not include unordered ordering";

  if (ordering == CmpOrdering::Partial && !unordered)
    return emitError() << "partial ordering lacks unordered ordering";

  return success();
}

//===----------------------------------------------------------------------===//
// DynamicCastInfoAtttr definitions
//===----------------------------------------------------------------------===//

std::string DynamicCastInfoAttr::getAlias() const {
  // The alias looks like: `dyn_cast_info_<src>_<dest>`

  std::string alias = "dyn_cast_info_";

  alias.append(getSrcRtti().getSymbol().getValue());
  alias.push_back('_');
  alias.append(getDestRtti().getSymbol().getValue());

  return alias;
}

LogicalResult DynamicCastInfoAttr::verify(
    function_ref<InFlightDiagnostic()> emitError, cir::GlobalViewAttr srcRtti,
    cir::GlobalViewAttr destRtti, mlir::FlatSymbolRefAttr runtimeFunc,
    mlir::FlatSymbolRefAttr badCastFunc, cir::IntAttr offsetHint) {
  auto isRttiPtr = [](mlir::Type ty) {
    // RTTI pointers are !cir.ptr<!u8i>.

    auto ptrTy = mlir::dyn_cast<cir::PointerType>(ty);
    if (!ptrTy)
      return false;

    auto pointeeIntTy = mlir::dyn_cast<cir::IntType>(ptrTy.getPointee());
    if (!pointeeIntTy)
      return false;

    return pointeeIntTy.isUnsigned() && pointeeIntTy.getWidth() == 8;
  };

  if (!isRttiPtr(srcRtti.getType()))
    return emitError() << "srcRtti must be an RTTI pointer";

  if (!isRttiPtr(destRtti.getType()))
    return emitError() << "destRtti must be an RTTI pointer";

  return success();
}

//===----------------------------------------------------------------------===//
// GlobalAnnotationValuesAttr
//===----------------------------------------------------------------------===//

LogicalResult
GlobalAnnotationValuesAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                                   mlir::ArrayAttr annotations) {
  if (annotations.empty())
    return emitError() << "GlobalAnnotationValuesAttr should at least have "
                          "one annotation";

  for (auto &entry : annotations) {
    auto annoEntry = mlir::dyn_cast<mlir::ArrayAttr>(entry);
    if (!annoEntry)
      return emitError()
             << "Element of GlobalAnnotationValuesAttr annotations array"
                " must be an array";

    if (annoEntry.size() != 2)
      return emitError()
             << "Element of GlobalAnnotationValuesAttr annotations array"
             << " must be a 2-element array and you have " << annoEntry.size();

    if (!mlir::isa<mlir::StringAttr>(annoEntry[0]))
      return emitError()
             << "Element of GlobalAnnotationValuesAttr annotations"
                "array must start with a string, which is the name of "
                "global op or func it annotates";

    if (!mlir::isa<cir::AnnotationAttr>(annoEntry[1]))
      return emitError() << "The second element of GlobalAnnotationValuesAttr"
                            "annotations array element must be of "
                            "type AnnotationAttr";
  }
  return success();
}

//===----------------------------------------------------------------------===//
// OpenCLKernelMetadataAttr
//===----------------------------------------------------------------------===//

LogicalResult OpenCLKernelMetadataAttr::verify(
    function_ref<InFlightDiagnostic()> emitError, ArrayAttr workGroupSizeHint,
    ArrayAttr reqdWorkGroupSize, TypeAttr vecTypeHint,
    std::optional<bool> vecTypeHintSignedness,
    IntegerAttr intelReqdSubGroupSize) {
  // If no field is present, the attribute is considered invalid.
  if (!workGroupSizeHint && !reqdWorkGroupSize && !vecTypeHint &&
      !vecTypeHintSignedness && !intelReqdSubGroupSize) {
    return emitError()
           << "metadata attribute without any field present is invalid";
  }

  // Check for 3-dim integer tuples
  auto is3dimIntTuple = [](ArrayAttr arr) {
    auto isInt = [](Attribute dim) { return mlir::isa<IntegerAttr>(dim); };
    return arr.size() == 3 && llvm::all_of(arr, isInt);
  };
  if (workGroupSizeHint && !is3dimIntTuple(workGroupSizeHint)) {
    return emitError()
           << "work_group_size_hint must have exactly 3 integer elements";
  }
  if (reqdWorkGroupSize && !is3dimIntTuple(reqdWorkGroupSize)) {
    return emitError()
           << "reqd_work_group_size must have exactly 3 integer elements";
  }

  // Check that vec_type_hint is from the CIR or LLVM dialect.
  if (vecTypeHint) {
    mlir::Type vecTypeHintValue = vecTypeHint.getValue();
    if (mlir::isa<cir::CIRDialect>(vecTypeHintValue.getDialect())) {
      // Check for signedness alignment in CIR
      if (isSignedHint(vecTypeHintValue) != vecTypeHintSignedness) {
        return emitError() << "vec_type_hint_signedness must match the "
                              "signedness of the vec_type_hint type";
      }
    } else if (!mlir::LLVM::isCompatibleType(vecTypeHintValue)) {
      return emitError()
             << "vec_type_hint must be a type from the CIR or LLVM dialect";
    }
  }

  // Check for co-presence of vecTypeHintSignedness
  if (!!vecTypeHint != vecTypeHintSignedness.has_value()) {
    return emitError() << "vec_type_hint_signedness should be present if and "
                          "only if vec_type_hint is set";
  }

  return success();
}

//===----------------------------------------------------------------------===//
// OpenCLKernelArgMetadataAttr
//===----------------------------------------------------------------------===//

LogicalResult OpenCLKernelArgMetadataAttr::verify(
    function_ref<InFlightDiagnostic()> emitError, ArrayAttr addrSpaces,
    ArrayAttr accessQuals, ArrayAttr types, ArrayAttr baseTypes,
    ArrayAttr typeQuals, ArrayAttr argNames) {
  auto isIntArray = [](ArrayAttr elt) {
    return llvm::all_of(
        elt, [](Attribute elt) { return mlir::isa<IntegerAttr>(elt); });
  };
  auto isStrArray = [](ArrayAttr elt) {
    return llvm::all_of(
        elt, [](Attribute elt) { return mlir::isa<StringAttr>(elt); });
  };

  if (!isIntArray(addrSpaces))
    return emitError() << "addr_space must be integer arrays";
  if (!llvm::all_of<ArrayRef<ArrayAttr>>(
          {accessQuals, types, baseTypes, typeQuals}, isStrArray))
    return emitError()
           << "access_qual, type, base_type, type_qual must be string arrays";
  if (argNames && !isStrArray(argNames)) {
    return emitError() << "name must be a string array";
  }

  if (!llvm::all_of<ArrayRef<ArrayAttr>>(
          {addrSpaces, accessQuals, types, baseTypes, typeQuals, argNames},
          [&](ArrayAttr arr) {
            return !arr || arr.size() == addrSpaces.size();
          })) {
    return emitError() << "all arrays must have the same number of elements";
  }
  return success();
}

//===----------------------------------------------------------------------===//
// TBAAAttr
//===----------------------------------------------------------------------===//

bool cir::TBAAAttr::classof(mlir::Attribute attr) {
  return llvm::isa<cir::TBAAOmnipotentCharAttr, cir::TBAAVTablePointerAttr,
                   cir::TBAAScalarAttr, cir::TBAAStructAttr, cir::TBAATagAttr>(
      attr);
}

//===----------------------------------------------------------------------===//
// CIR Dialect
//===----------------------------------------------------------------------===//

void CIRDialect::registerAttributes() {
  addAttributes<
#define GET_ATTRDEF_LIST
#include "clang/CIR/Dialect/IR/CIROpsAttributes.cpp.inc"
      >();
}

//===----------------------------------------------------------------------===//
// makeFuncDeclAttr
//===----------------------------------------------------------------------===//

namespace cir {
mlir::Attribute makeFuncDeclAttr(const clang::Decl *decl,
                                 mlir::MLIRContext *ctx) {
  return llvm::TypeSwitch<const clang::Decl *, mlir::Attribute>(decl)
      .Case([ctx](const clang::CXXConstructorDecl *ast) {
        return ASTCXXConstructorDeclAttr::get(ctx, ast);
      })
      .Case([ctx](const clang::CXXConversionDecl *ast) {
        return ASTCXXConversionDeclAttr::get(ctx, ast);
      })
      .Case([ctx](const clang::CXXDestructorDecl *ast) {
        return ASTCXXDestructorDeclAttr::get(ctx, ast);
      })
      .Case([ctx](const clang::CXXMethodDecl *ast) {
        return ASTCXXMethodDeclAttr::get(ctx, ast);
      })
      .Case([ctx](const clang::FunctionDecl *ast) {
        return ASTFunctionDeclAttr::get(ctx, ast);
      })
      .Case([ctx](const clang::RecordDecl *ast) {
        return ASTRecordDeclAttr::get(ctx, ast);
      })
      .Default([](auto) {
        llvm_unreachable("unexpected Decl kind");
        return mlir::Attribute();
      });
}
} // namespace cir
