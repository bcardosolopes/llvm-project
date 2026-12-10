//===- RecordLayoutFacts.cpp - Record layout facts for serialized CIR -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Target/RecordLayoutFacts.h"
#include "ABIInfoImpl.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/Interfaces/DataLayoutInterfaces.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/RecordLayout.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/TargetParser/Triple.h"

using namespace cir;

namespace {
enum RecordLayoutFlags : int64_t {
  EmptyAllowingArrays = 1 << 0,
  EmptyWithoutArrays = 1 << 1,
};
/// Size, alignment, unadjusted alignment, alignment requirement, flags.
constexpr size_t NumFields = 5;

enum RecordFactFlags : int64_t {
  FlexibleArrayMember = 1 << 0,
  TransparentUnion = 1 << 1,
  CannotPassInRegistersC = 1 << 2,
  DynamicClass = 1 << 3,
  HasX86Facts = 1 << 4,
  EmptyForX86Classify = 1 << 5,
  HasUserDataMask = 1 << 6,
};

static bool
isEmptyForX86Classify(const clang::RecordDecl *RD,
                      llvm::DenseMap<const clang::RecordDecl *, bool> &memo);

static bool
isEmptyForX86Classify(clang::QualType T,
                      llvm::DenseMap<const clang::RecordDecl *, bool> &memo) {
  const auto *RD = T->getAsRecordDecl();
  return RD && isEmptyForX86Classify(RD, memo);
}

static bool
isEmptyForX86Classify(const clang::RecordDecl *RD,
                      llvm::DenseMap<const clang::RecordDecl *, bool> &memo) {
  if (!RD)
    return false;
  if (auto it = memo.find(RD); it != memo.end())
    return it->second;
  if (RD->hasFlexibleArrayMember())
    return memo[RD] = false;
  bool empty = true;
  if (const auto *CXXRD = llvm::dyn_cast<clang::CXXRecordDecl>(RD)) {
    if (CXXRD->isDynamicClass())
      return memo[RD] = false;
    for (const auto &Base : CXXRD->bases()) {
      if (Base.isVirtual() || !isEmptyForX86Classify(Base.getType(), memo)) {
        empty = false;
        break;
      }
    }
  }
  if (empty) {
    for (const auto *FD : RD->fields()) {
      if (FD->isUnnamedBitField())
        continue;
      if (!isEmptyForX86Classify(FD->getType(), memo)) {
        empty = false;
        break;
      }
    }
  }
  return memo[RD] = empty;
}

static void markBitRange(uint64_t &lo, uint64_t &hi, uint64_t startBit,
                         uint64_t endBit) {
  if (endBit > 128)
    endBit = 128;
  for (uint64_t b = startBit; b < endBit; ++b) {
    if (b < 64)
      lo |= (uint64_t(1) << b);
    else
      hi |= (uint64_t(1) << (b - 64));
  }
}

static void collectUserDataMask(clang::QualType Ty, uint64_t baseBit,
                                const clang::ASTContext &ASTCtx, uint64_t &lo,
                                uint64_t &hi) {
  if (baseBit >= 128 || Ty->isIncompleteType() || Ty->isDependentType())
    return;
  if (const auto *AT = ASTCtx.getAsConstantArrayType(Ty)) {
    uint64_t eltSize = ASTCtx.getTypeSize(AT->getElementType());
    uint64_t numElts = AT->getZExtSize();
    for (uint64_t i = 0; i != numElts; ++i) {
      uint64_t eltOff = baseBit + i * eltSize;
      if (eltOff >= 128)
        break;
      collectUserDataMask(AT->getElementType(), eltOff, ASTCtx, lo, hi);
    }
    return;
  }
  if (const auto *RD = Ty->getAsRecordDecl()) {
    const clang::RecordDecl *def = RD->getDefinition();
    if (!def || def->isInvalidDecl())
      return;
    const clang::ASTRecordLayout &Layout = ASTCtx.getASTRecordLayout(def);
    if (const auto *CXXRD = llvm::dyn_cast<clang::CXXRecordDecl>(def)) {
      for (const auto &Base : CXXRD->bases()) {
        if (Base.isVirtual() || Base.getType()->isDependentType())
          continue;
        const auto *BaseRD = Base.getType()->getAsCXXRecordDecl();
        if (!BaseRD)
          continue;
        uint64_t bOff =
            baseBit + ASTCtx.toBits(Layout.getBaseClassOffset(BaseRD));
        if (bOff < 128)
          collectUserDataMask(Base.getType(), bOff, ASTCtx, lo, hi);
      }
    }
    for (const auto *FD : def->fields()) {
      uint64_t fOff = baseBit + Layout.getFieldOffset(FD->getFieldIndex());
      if (fOff >= 128)
        continue;
      collectUserDataMask(FD->getType(), fOff, ASTCtx, lo, hi);
    }
    return;
  }
  uint64_t sz = ASTCtx.getTypeSize(Ty);
  markBitRange(lo, hi, baseBit, baseBit + sz);
}
} // namespace

static llvm::cl::opt<bool> ClRecordLayoutFacts(
    "cir-record-layout-facts",
    llvm::cl::desc("Record the AST's size, alignment and emptiness of records "
                   "in a fat object's ClangIR, for lowering without the AST "
                   "(see clang/CIR/Target/RecordLayoutFacts.h)"),
    llvm::cl::init(false), llvm::cl::Hidden);

bool cir::recordLayoutFactsEnabled() { return ClRecordLayoutFacts; }

namespace {
enum class LayoutFactsCheck { Off, Warn, Error };
} // namespace

static llvm::cl::opt<LayoutFactsCheck> ClRecordLayoutFactsCheck(
    "cir-record-layout-facts-check",
    llvm::cl::desc("What lowering and cir-link do with serialized ClangIR "
                   "that holds records but no cir.record_layout table (its "
                   "compile lacked -cir-record-layout-facts)"),
    llvm::cl::values(
        clEnumValN(LayoutFactsCheck::Error, "error", "refuse it (default)"),
        clEnumValN(LayoutFactsCheck::Warn, "warn", "warn, and lower it"),
        clEnumValN(LayoutFactsCheck::Off, "off", "lower it")),
    llvm::cl::init(LayoutFactsCheck::Error), llvm::cl::Hidden);

void cir::recordLayoutLossForSerialization(mlir::ModuleOp module) {
  mlir::DataLayout dataLayout(module);
  // x86-64 classifies a record from its fields' offsets and bit-field storage,
  // which only the facts carry, so every record it lowers needs them.
  bool x86_64 = false;
  if (auto tripleAttr = module->getAttrOfType<mlir::StringAttr>(
          CIRDialect::getTripleAttrName()))
    x86_64 =
        llvm::Triple(tripleAttr.getValue()).getArch() == llvm::Triple::x86_64;
  llvm::SetVector<mlir::Attribute> lost;
  llvm::DenseSet<mlir::Type> seen;
  llvm::SmallVector<mlir::Type> worklist;
  auto push = [&](mlir::Type type) {
    if (type && seen.insert(type).second)
      worklist.push_back(type);
  };
  // As recordLayoutFactsForSerialization() walks them.
  module.walk([&](mlir::Operation *op) {
    for (mlir::Type type : op->getResultTypes())
      push(type);
    for (mlir::Region &region : op->getRegions())
      for (mlir::Block &block : region)
        for (mlir::BlockArgument arg : block.getArguments())
          push(arg.getType());
    for (mlir::NamedAttribute attr : op->getAttrs())
      if (auto typeAttr = mlir::dyn_cast<mlir::TypeAttr>(attr.getValue()))
        push(typeAttr.getValue());
  });
  while (!worklist.empty()) {
    mlir::Type type = worklist.pop_back_val();
    if (auto array = mlir::dyn_cast<cir::ArrayType>(type)) {
      push(array.getElementType());
      continue;
    }
    if (auto ptr = mlir::dyn_cast<cir::PointerType>(type)) {
      if (mlir::isa<cir::FuncType>(ptr.getPointee()))
        push(ptr.getPointee());
      continue;
    }
    if (auto method = mlir::dyn_cast<cir::MethodType>(type)) {
      push(method.getMemberFuncTy());
      continue;
    }
    if (auto fnType = mlir::dyn_cast<cir::FuncType>(type)) {
      for (mlir::Type input : fnType.getInputs())
        push(input);
      push(fnType.getReturnType());
      continue;
    }
    auto record = mlir::dyn_cast<cir::RecordType>(type);
    if (!record || !record.isComplete())
      continue;
    for (mlir::Type member : record.getMembers())
      push(member);
    mlir::StringAttr key = recordFactKey(record);
    auto ast = record.getAst();
    if (!key || !ast || !ast.getRawDecl())
      continue;
    const clang::RecordDecl *def = ast.getRawDecl()->getDefinition();
    if (!def || def->isInvalidDecl())
      continue;
    const clang::ASTContext &astContext = def->getASTContext();
    const clang::ASTRecordLayout &layout = astContext.getASTRecordLayout(def);
    if (x86_64 ||
        uint64_t(astContext.toBits(layout.getSize())) !=
            dataLayout.getTypeSizeInBits(record).getFixedValue() ||
        uint64_t(layout.getAlignment().getQuantity()) !=
            dataLayout.getTypeABIAlignment(record))
      lost.insert(key);
  }
  if (!lost.empty())
    module->setAttr(
        RecordLayoutLostAttrName,
        mlir::ArrayAttr::get(module.getContext(), lost.getArrayRef()));
}

mlir::StringAttr cir::findRecordWithoutLayoutFacts(mlir::ModuleOp module) {
  if (module->hasAttr(CIRDialect::getRecordLayoutFactsAttrName()))
    return {};
  auto lost = module->getAttrOfType<mlir::ArrayAttr>(RecordLayoutLostAttrName);
  if (!lost || lost.empty())
    return {};
  return mlir::dyn_cast<mlir::StringAttr>(lost[0]);
}

mlir::LogicalResult cir::checkRecordLayoutFacts(mlir::ModuleOp module,
                                                llvm::StringRef unit) {
  if (ClRecordLayoutFactsCheck == LayoutFactsCheck::Off)
    return mlir::success();
  mlir::StringAttr record = findRecordWithoutLayoutFacts(module);
  if (!record)
    return mlir::success();
  bool refuse = ClRecordLayoutFactsCheck == LayoutFactsCheck::Error;
  mlir::InFlightDiagnostic diag = refuse ? mlir::emitError(module.getLoc())
                                         : mlir::emitWarning(module.getLoc());
  diag << (unit.empty() ? llvm::StringRef("serialized ClangIR") : unit)
       << " holds records, such as '" << record.getValue()
       << "', that need the record layout facts to be passed and aligned as "
          "clang does, but has no cir.record_layout table: the compile that "
          "wrote it lacked -mllvm -cir-record-layout-facts "
          "(-cir-record-layout-facts-check=warn or =off lowers it anyway)";
  return mlir::failure(refuse);
}

/// Trailing disambiguator suffixes on an identified record name: CIRGen's
/// `.<digits>` counter (e.g. `.0` when `typedef struct {} S;` collides with
/// `struct S`) and `cir-link`'s `.m<digits>` split suffix (e.g. `.m1`,
/// `.0.m1`, `.m0`). Preserving both keeps `recordFactKey` injective over
/// printed record names within and across translation units.
static llvm::StringRef disambiguatorSuffix(llvm::StringRef name) {
  llvm::StringRef rest = name;
  size_t splitPos = name.size();
  while (true) {
    size_t dot = rest.rfind('.');
    if (dot == llvm::StringRef::npos || dot + 1 >= rest.size())
      break;
    llvm::StringRef tail = rest.substr(dot + 1);
    if (tail.starts_with("m"))
      tail = tail.drop_front(1);
    if (tail.empty() ||
        !llvm::all_of(tail, [](char c) { return c >= '0' && c <= '9'; }))
      break;
    splitPos = dot;
    rest = rest.substr(0, dot);
  }
  return name.substr(splitPos);
}

mlir::StringAttr cir::recordFactKeyForName(cir::RecordType record,
                                           llvm::StringRef newName) {
  if (newName.empty())
    return {};
  // Local mangled names are unit-scoped (two units can share the same local
  // mangled name for unrelated types), so keep the printed or renamed name.
  if (!record.getMangledName() || record.isMangledNameLocal())
    return mlir::StringAttr::get(record.getContext(), newName);
  llvm::StringRef prefix = record.isUnion() ? "mangled.union." : "mangled.";
  llvm::StringRef identity = cir::getRecordIdentity(record);
  llvm::StringRef suffix = disambiguatorSuffix(newName);
  return mlir::StringAttr::get(record.getContext(),
                               (prefix + identity + suffix).str());
}

mlir::StringAttr cir::recordFactKey(cir::RecordType record) {
  mlir::StringAttr name = record.getName();
  if (!name)
    return {};
  if (!record.getMangledName() || record.isMangledNameLocal())
    return name;
  return recordFactKeyForName(record, name.getValue());
}

mlir::Attribute cir::lookupRecordFact(mlir::DictionaryAttr table,
                                      cir::RecordType record) {
  if (!table)
    return {};
  mlir::StringAttr key = recordFactKey(record);
  if (!key)
    return {};
  if (mlir::Attribute attr = table.get(key))
    return attr;
  if (mlir::StringAttr name = record.getName(); name && name != key)
    return table.get(name);
  return {};
}

void cir::recordLayoutFactsForSerialization(mlir::ModuleOp module) {
  bool emitX86_64Facts = false;
  if (auto tripleAttr = module->getAttrOfType<mlir::StringAttr>(
          CIRDialect::getTripleAttrName())) {
    llvm::Triple T(tripleAttr.getValue());
    emitX86_64Facts = T.getArch() == llvm::Triple::x86_64;
  }
  mlir::MLIRContext *context = module.getContext();
  auto i64Ty = mlir::IntegerType::get(context, 64);
  llvm::MapVector<mlir::StringAttr, llvm::SmallVector<int64_t, NumFields>>
      facts;
  llvm::MapVector<mlir::StringAttr, mlir::DictionaryAttr> recordFacts;
  llvm::DenseMap<const clang::RecordDecl *, bool> emptyX86Memo;
  llvm::DenseSet<mlir::Type> seen;
  llvm::SmallVector<mlir::Type> worklist;
  auto push = [&](mlir::Type type) {
    if (type && seen.insert(type).second)
      worklist.push_back(type);
  };
  module.walk([&](mlir::Operation *op) {
    for (mlir::Type type : op->getResultTypes())
      push(type);
    for (mlir::Region &region : op->getRegions())
      for (mlir::Block &block : region)
        for (mlir::BlockArgument arg : block.getArguments())
          push(arg.getType());
    // Function types, alloca and global types, and the like.
    for (mlir::NamedAttribute attr : op->getAttrs())
      if (auto typeAttr = mlir::dyn_cast<mlir::TypeAttr>(attr.getValue()))
        push(typeAttr.getValue());
  });

  while (!worklist.empty()) {
    mlir::Type type = worklist.pop_back_val();
    if (auto array = mlir::dyn_cast<cir::ArrayType>(type)) {
      push(array.getElementType());
      continue;
    }
    if (auto ptr = mlir::dyn_cast<cir::PointerType>(type)) {
      if (mlir::isa<cir::FuncType>(ptr.getPointee()))
        push(ptr.getPointee());
      continue;
    }
    if (auto method = mlir::dyn_cast<cir::MethodType>(type)) {
      push(method.getMemberFuncTy());
      continue;
    }
    if (auto fnType = mlir::dyn_cast<cir::FuncType>(type)) {
      for (mlir::Type input : fnType.getInputs())
        push(input);
      push(fnType.getReturnType());
      continue;
    }
    auto record = mlir::dyn_cast<cir::RecordType>(type);
    if (!record || !record.isComplete())
      continue;
    for (mlir::Type member : record.getMembers())
      push(member);
    mlir::StringAttr key = recordFactKey(record);
    if (!key)
      continue;
    auto ast = record.getAst();
    if (!ast || !ast.getRawDecl())
      continue;
    const clang::RecordDecl *def = ast.getRawDecl()->getDefinition();
    if (!def || def->isInvalidDecl())
      continue;
    const clang::ASTContext &astContext = def->getASTContext();
    const clang::ASTRecordLayout &layout = astContext.getASTRecordLayout(def);
    // As target lowering reads them off the AST (CIRLowerContext).
    int64_t flags = 0;
    if (isEmptyRecordDecl(def, /*allowArrays=*/true))
      flags |= EmptyAllowingArrays;
    if (isEmptyRecordDecl(def, /*allowArrays=*/false))
      flags |= EmptyWithoutArrays;
    auto alignRequirement = def->hasAttr<clang::AlignedAttr>()
                                ? clang::AlignRequirementKind::RequiredByRecord
                                : clang::AlignRequirementKind::None;
    uint64_t sizeBits = astContext.toBits(layout.getSize());
    facts[key] = {
        static_cast<int64_t>(sizeBits),
        astContext.toBits(layout.getAlignment()),
        astContext.toBits(layout.getUnadjustedAlignment()),
        static_cast<int64_t>(alignRequirement),
        flags,
    };

    const auto *cxxDef = llvm::dyn_cast<clang::CXXRecordDecl>(def);
    int64_t factFlags = 0;
    if (def->hasFlexibleArrayMember())
      factFlags |= FlexibleArrayMember;
    if (def->hasAttr<clang::TransparentUnionAttr>())
      factFlags |= TransparentUnion;
    if (!cxxDef && !def->canPassInRegisters())
      factFlags |= CannotPassInRegistersC;
    if (cxxDef && cxxDef->isDynamicClass())
      factFlags |= DynamicClass;

    llvm::SmallVector<int64_t, 8> fieldOffsets;
    llvm::SmallVector<int64_t, 8> bitfieldOffsets;
    bool needFieldOffsets = record.getPadded();
    for (const auto *FD : def->fields()) {
      if (FD->isUnnamedBitField())
        continue;
      int64_t fOff =
          static_cast<int64_t>(layout.getFieldOffset(FD->getFieldIndex()));
      if (needFieldOffsets &&
          !isEmptyForX86Classify(FD->getType(), emptyX86Memo))
        fieldOffsets.push_back(fOff);
      if (emitX86_64Facts && FD->isBitField())
        bitfieldOffsets.push_back(fOff);
    }

    llvm::SmallVector<mlir::NamedAttribute, 8> dictEntries;
    auto addInt = [&](llvm::StringRef name, int64_t v) {
      dictEntries.emplace_back(mlir::StringAttr::get(context, name),
                               mlir::IntegerAttr::get(i64Ty, v));
    };
    auto addArr = [&](llvm::StringRef name, llvm::ArrayRef<int64_t> vals) {
      if (!vals.empty())
        dictEntries.emplace_back(mlir::StringAttr::get(context, name),
                                 mlir::DenseI64ArrayAttr::get(context, vals));
    };

    if (emitX86_64Facts) {
      factFlags |= HasX86Facts;
      if (isEmptyForX86Classify(def, emptyX86Memo))
        factFlags |= EmptyForX86Classify;

      uint64_t userDataLo = 0, userDataHi = 0;
      bool hasVirtualBase = false;
      if (cxxDef)
        for (const auto &Base : cxxDef->bases())
          if (Base.isVirtual())
            hasVirtualBase = true;
      if (sizeBits <= 128 && !hasVirtualBase) {
        factFlags |= HasUserDataMask;
        if (cxxDef) {
          for (const auto &Base : cxxDef->bases()) {
            if (Base.isVirtual() || Base.getType()->isDependentType())
              continue;
            const auto *BaseRD = Base.getType()->getAsCXXRecordDecl();
            if (!BaseRD)
              continue;
            uint64_t bOff =
                astContext.toBits(layout.getBaseClassOffset(BaseRD));
            if (bOff < 128)
              collectUserDataMask(Base.getType(), bOff, astContext, userDataLo,
                                  userDataHi);
          }
        }
        for (const auto *FD : def->fields()) {
          if (FD->isUnnamedBitField())
            continue;
          uint64_t fOff = layout.getFieldOffset(FD->getFieldIndex());
          if (fOff < 128)
            collectUserDataMask(FD->getType(), fOff, astContext, userDataLo,
                                userDataHi);
        }
        addInt("user_data_lo", static_cast<int64_t>(userDataLo));
        addInt("user_data_hi", static_cast<int64_t>(userDataHi));
      }

      llvm::SmallVector<int64_t, 4> baseOffsets;
      unsigned numBases = 0;
      if (cxxDef && !hasVirtualBase) {
        numBases = cxxDef->getNumBases();
        for (const auto &Base : cxxDef->bases()) {
          if (Base.isVirtual() || Base.getType()->isDependentType())
            continue;
          if (isEmptyForX86Classify(Base.getType(), emptyX86Memo))
            continue;
          const auto *BaseRD = Base.getType()->getAsCXXRecordDecl();
          if (!BaseRD)
            continue;
          baseOffsets.push_back(static_cast<int64_t>(
              layout.getBaseClassOffset(BaseRD).getQuantity() * 8));
        }
      }
      unsigned numRealMembers = record.getPadded()
                                    ? record.getNumElements()
                                    : (numBases + def->getNumFields());
      addInt("num_real_members", static_cast<int64_t>(numRealMembers));
      addArr("base_offsets", baseOffsets);
      addArr("bitfield_offsets", bitfieldOffsets);
    }

    if (factFlags != 0)
      addInt("flags", factFlags);
    addArr("field_offsets", fieldOffsets);
    if (!dictEntries.empty())
      recordFacts[key] = mlir::DictionaryAttr::get(context, dictEntries);
  }
  llvm::SmallVector<mlir::NamedAttribute> entries;
  entries.reserve(facts.size());
  for (auto &[name, values] : facts)
    entries.emplace_back(name, mlir::DenseI64ArrayAttr::get(context, values));
  module->setAttr(CIRDialect::getRecordLayoutFactsAttrName(),
                  mlir::DictionaryAttr::get(context, entries));

  llvm::SmallVector<mlir::NamedAttribute> factEntries;
  factEntries.reserve(recordFacts.size());
  for (auto &[name, dict] : recordFacts)
    factEntries.emplace_back(name, dict);
  module->setAttr(CIRDialect::getRecordFactsAttrName(),
                  mlir::DictionaryAttr::get(context, factEntries));
}

std::optional<RecordLayoutFacts>
cir::decodeRecordLayoutFacts(mlir::Attribute entry) {
  auto values = mlir::dyn_cast_or_null<mlir::DenseI64ArrayAttr>(entry);
  if (!values || values.size() != NumFields)
    return std::nullopt;
  RecordLayoutFacts facts;
  facts.sizeInBits = values[0];
  facts.alignInBits = values[1];
  facts.unadjustedAlignInBits = values[2];
  facts.alignRequirement = values[3];
  facts.emptyAllowingArrays = (values[4] & EmptyAllowingArrays) != 0;
  facts.emptyWithoutArrays = (values[4] & EmptyWithoutArrays) != 0;
  return facts;
}

std::optional<RecordFacts> cir::decodeRecordFacts(mlir::Attribute entry) {
  auto dict = mlir::dyn_cast_or_null<mlir::DictionaryAttr>(entry);
  if (!dict)
    return std::nullopt;
  RecordFacts facts;
  int64_t flags = 0;
  if (mlir::Attribute a = dict.get("flags")) {
    auto intAttr = mlir::dyn_cast<mlir::IntegerAttr>(a);
    if (!intAttr)
      return std::nullopt;
    flags = intAttr.getInt();
  }
  facts.hasFlexibleArrayMember = (flags & FlexibleArrayMember) != 0;
  facts.isTransparentUnion = (flags & TransparentUnion) != 0;
  facts.cannotPassInRegistersC = (flags & CannotPassInRegistersC) != 0;
  facts.isDynamicClass = (flags & DynamicClass) != 0;
  facts.hasX86Facts = (flags & HasX86Facts) != 0;
  facts.emptyForX86Classify = (flags & EmptyForX86Classify) != 0;
  facts.hasUserDataMask = (flags & HasUserDataMask) != 0;

  auto readArray = [&](llvm::StringRef key,
                       std::vector<uint64_t> &out) -> bool {
    mlir::Attribute a = dict.get(key);
    if (!a)
      return true;
    auto arr = mlir::dyn_cast<mlir::DenseI64ArrayAttr>(a);
    if (!arr)
      return false;
    out.reserve(arr.size());
    for (int64_t v : arr.asArrayRef())
      out.push_back(static_cast<uint64_t>(v));
    return true;
  };
  if (!readArray("field_offsets", facts.fieldOffsets) ||
      !readArray("base_offsets", facts.baseClassOffsets) ||
      !readArray("bitfield_offsets", facts.bitfieldStorageOffsets))
    return std::nullopt;

  if (facts.hasX86Facts) {
    auto numAttr =
        mlir::dyn_cast_or_null<mlir::IntegerAttr>(dict.get("num_real_members"));
    constexpr int64_t MaxRealMembers = 1LL << 20;
    if (!numAttr || numAttr.getInt() < 0 || numAttr.getInt() > MaxRealMembers)
      return std::nullopt;
    facts.numRealMembers = static_cast<unsigned>(numAttr.getInt());
    if (facts.hasUserDataMask) {
      auto loAttr =
          mlir::dyn_cast_or_null<mlir::IntegerAttr>(dict.get("user_data_lo"));
      auto hiAttr =
          mlir::dyn_cast_or_null<mlir::IntegerAttr>(dict.get("user_data_hi"));
      if (!loAttr || !hiAttr)
        return std::nullopt;
      facts.userDataLo = static_cast<uint64_t>(loAttr.getInt());
      facts.userDataHi = static_cast<uint64_t>(hiAttr.getInt());
    }
  }
  return facts;
}
