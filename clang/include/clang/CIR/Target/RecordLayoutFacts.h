//===- RecordLayoutFacts.h - Record layout facts for serialized CIR -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Target lowering sizes, aligns and classifies a record from its clang AST.
// CIR's own record layout does not know about alignment attributes: it gives
// an `alignas(16)` record the alignment of its members, and a union of chars
// alignment 1. Serialization takes the AST away, so whoever lowers the ClangIR
// of a fat object (cir-link, a cross-library optimizer) would pass and align
// such records differently from the compile that wrote it, and from code built
// without ClangIR: an ABI break wherever the two meet.
//
// With -cir-record-layout-facts (off by default),
// recordLayoutFactsForSerialization() writes what the AST says into the
// module's cir.record_layout table, before the AST goes, and target lowering
// reads the table for a record that has no AST. Without the option nothing is
// written, and a serialized record is lowered from CIR's own layout, as
// before.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_TARGET_RECORDLAYOUTFACTS_H
#define CLANG_CIR_TARGET_RECORDLAYOUTFACTS_H

#include "mlir/IR/Attributes.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/Support/LogicalResult.h"
#include "clang/CIR/Dialect/IR/CIRTypes.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace cir {

/// Key used to index a record in `cir.record_layout`, `cir.record_facts`, and
/// `cir.copy_tbaa`. Uses `"mangled."` (or `"mangled.union."` for unions) plus
/// `cir::getRecordIdentity(record)` when the record carries a non-local mangled
/// name (`ODR` or `C`), preserving any trailing CIRGen `.<N>` counter and
/// `cir-link` `.m<N>` split suffixes from `record.getName()` so colliding C
/// tag/typedef pairs and split variants keep distinct keys. Local records
/// (`isMangledNameLocal()`) and records without mangled names stay keyed by
/// `record.getName()`.
mlir::StringAttr recordFactKey(cir::RecordType record);

/// Same as `recordFactKey(record)`, computing the key `record` will have after
/// `cir-link` renames its printed name to `newName`.
mlir::StringAttr recordFactKeyForName(cir::RecordType record,
                                      llvm::StringRef newName);

/// Look up `record` in a serialized fact table (`cir.record_layout`,
/// `cir.record_facts`, or `cir.copy_tbaa`), probing `recordFactKey(record)`
/// first and falling back to `record.getName()` when a mangled incomplete
/// declaration unified with an unmangled complete definition across inputs.
mlir::Attribute lookupRecordFact(mlir::DictionaryAttr table,
                                 cir::RecordType record);

/// What the AST says about a record, as target lowering asks for it.
struct RecordLayoutFacts {
  uint64_t sizeInBits = 0;
  uint64_t alignInBits = 0;
  uint64_t unadjustedAlignInBits = 0;
  /// A clang::AlignRequirementKind.
  unsigned alignRequirement = 0;
  /// isEmptyRecord() with arrays of empty records counted as empty, and
  /// without.
  bool emptyAllowingArrays = false;
  bool emptyWithoutArrays = false;
};

/// Structured ABI facts stored under `cir.record_facts` for lowering records
/// from serialized ClangIR without the clang AST.
struct RecordFacts {
  bool hasFlexibleArrayMember = false;
  bool isTransparentUnion = false;
  bool cannotPassInRegistersC = false;
  bool isDynamicClass = false;
  /// Whether the x86-64 classification fields below are populated.
  bool hasX86Facts = false;
  bool emptyForX86Classify = false;
  bool hasUserDataMask = false;
  unsigned numRealMembers = 0;
  uint64_t userDataLo = 0;
  uint64_t userDataHi = 0;
  /// Non-empty named field bit offsets, excluding unnamed bitfields.
  std::vector<uint64_t> fieldOffsets;
  /// Non-empty non-virtual base class bit offsets (x86-64).
  std::vector<uint64_t> baseClassOffsets;
  /// Named bitfield bit offsets (x86-64).
  std::vector<uint64_t> bitfieldStorageOffsets;
};

/// Records, in the module's cir.record_layout and cir.record_facts tables, the
/// facts of every named, complete record that the module's operations,
/// functions and globals hold by value, and of the records those hold in turn.
/// Records without an AST are left out. The tables are written even when empty:
/// cir.record_layout marks a module whose records lost their AST to
/// serialization.
void recordLayoutFactsForSerialization(mlir::ModuleOp module);

/// Whether -cir-record-layout-facts is on.
bool recordLayoutFactsEnabled();

/// The module attribute a serialization without -cir-record-layout-facts
/// writes, as an array of recordFactKey()s: the records the module holds by
/// value (as recordLayoutFactsForSerialization() walks them) whose AST size or
/// alignment differs from CIR's own layout, which lowering uses without the
/// facts: a record CIRGen gave explicit tail padding is packed, alignment 1,
/// as is a union of chars, and an `aligned` attribute is lost. On x86-64,
/// whose classification also reads field offsets, every such record. Written
/// only when some record is listed.
inline constexpr llvm::StringLiteral RecordLayoutLostAttrName =
    "cir.record_layout_lost";

/// Writes RecordLayoutLostAttrName on `module` when some record differs.
void recordLayoutLossForSerialization(mlir::ModuleOp module);

/// The first record RecordLayoutLostAttrName lists in `module` when the module
/// has no cir.record_layout table (an empty table counts as present), or null.
mlir::StringAttr findRecordWithoutLayoutFacts(mlir::ModuleOp module);

/// With -cir-record-layout-facts-check=error (the default), refuses `module`
/// when findRecordWithoutLayoutFacts() finds a record: lowering it without the
/// facts would pass and align that record differently from the compile that
/// wrote it, an ABI break with code built without ClangIR. `=warn` warns and
/// succeeds, `=off` checks nothing. `unit` names the module in the diagnostic
/// (an input file), or is empty.
mlir::LogicalResult checkRecordLayoutFacts(mlir::ModuleOp module,
                                           llvm::StringRef unit = {});

/// Decodes one entry of a cir.record_layout table.
std::optional<RecordLayoutFacts> decodeRecordLayoutFacts(mlir::Attribute entry);

/// Decodes one entry of a cir.record_facts table. Returns std::nullopt if the
/// entry is malformed or missing required fields.
std::optional<RecordFacts> decodeRecordFacts(mlir::Attribute entry);

/// What target lowering reads off a function's AST, for a module about to
/// lose it (with -cir-record-layout-facts): on each parameter that classic
/// CodeGen marks nonnull at a call, a reference or the implicit object of a
/// member function, cir.reference_param; on a C++ instance method,
/// cir.instance_method.
void functionABIFactsForSerialization(mlir::ModuleOp module);

/// With -cir-record-layout-facts, after recordLayoutFactsForSerialization():
/// adds to the cir.record_facts entry of a padded AArch64 record that holds an
/// SVE type its named field offsets,
/// and puts on each function, as cir.copy_tbaa, what target lowering reads off
/// the AST of a record that the function passes or receives by value: the
/// TBAA of a copy of it and of a pointer to it.
void recordCopyFactsForSerialization(mlir::ModuleOp module);

/// The function attribute that recordCopyFactsForSerialization() writes:
/// record key to a dictionary of `tbaa_struct` and `indirect_tbaa`.
inline constexpr llvm::StringLiteral CopyTBAAAttrName = "cir.copy_tbaa";

} // namespace cir

#endif // CLANG_CIR_TARGET_RECORDLAYOUTFACTS_H
