//===- OptKnobs.h - Tunable limits for CIR optimization passes -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Every CIR optimization pass carries internal budgets -- points-to set
// sizes, solver work caps, per-function operation limits. They were
// `static constexpr`, which made them un-sweepable: answering "is 100 the right
// MaxPointsToSetSize for a codebase this size?" meant rebuilding clang once per
// candidate value, so nobody ever asked.
//
// That question is not academic. On SPEC CPU 2026's gem5 (1838 TUs), an
// evaluate-only census reported 15,998,056 NumPTAPointsToSetClamped -- 99.6% of
// ALL addressable rejects across every pass -- against 7 transforms applied in
// the whole benchmark. A clamp is not merely lost precision either: unionInto()
// calls escapeAll() on the dropped members, so overflowing one set marks up to
// MaxPointsToSetSize objects as escaped, and escaped storage reads as live
// everywhere. Every pass downstream of the analysis inherits that.
//
// So the knobs become data: a JSON file, `-fclangir-opt-knobs=<file>`, shaped
//
//   { "<pass>": { "<knob>": <value>, ... }, ... }
//
// where <pass> is the SAME string the census prints in its blocker table, so a
// name copies straight from a report into a knob file. Anything absent keeps
// its Default* value, so an empty file is exactly today's behavior.
//
// Two properties are deliberate:
//
//  * An unknown pass name, unknown knob name, wrong type or out-of-range value
//    is a hard ERROR, never a silent skip. A typo'd knob that is ignored gives
//    you a sweep that measured nothing and reported a clean null -- the same
//    failure shape as a flag the driver accepts but never forwards to -cc1.
//
//  * The EFFECTIVE set (defaults merged with overrides) is emitted into the
//    .cir_opportunity aggregate, because the whole point is producing many
//    censuses with different knobs, and two such censuses are indistinguishable
//    after the fact unless the values ride along in the artifact.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_CIR_DIALECT_TRANSFORMS_OPTKNOBS_H
#define LLVM_CLANG_CIR_DIALECT_TRANSFORMS_OPTKNOBS_H

#include "mlir/IR/Operation.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include <string>

namespace cir {

/// One tunable: its name, its compiled-in default, and the inclusive range a
/// user may set it to. The range exists so a nonsense value fails at the flag
/// rather than as a mysterious hang three hours into a build.
struct OptKnobSpec {
  llvm::StringRef name;
  unsigned defaultValue;
  unsigned minValue;
  unsigned maxValue;
  llvm::StringRef help;
};

/// The knobs one pass exposes. `pass` is the census/counter name.
struct OptKnobPassSpec {
  llvm::StringRef pass;
  llvm::ArrayRef<OptKnobSpec> knobs;
};

/// The full schema. Adding a knob means adding one row here and reading it
/// through OptKnobs::get() -- there is no second place to register it.
llvm::ArrayRef<OptKnobPassSpec> getOptKnobRegistry();

/// Resolved knob values for one compilation.
class OptKnobs {
public:
  /// Name of the MLIR module attribute the values travel in. Using the module
  /// rather than a pass-constructor parameter is what lets PointsToAnalysis --
  /// an *analysis*, whose constructor signature the AnalysisManager fixes at
  /// (Operation *) -- read them at construction, and lets a cir-opt lit test
  /// set them straight in the .cir file with no driver in the loop.
  static constexpr llvm::StringLiteral AttrName = "cir.opt_knobs";

  /// Parse a knob JSON document. Errors, never warns -- see the header comment.
  static llvm::Expected<OptKnobs> parse(llvm::StringRef json);

  /// Value for a knob, or its default when unset. A pass/knob pair absent from
  /// the registry is a programming error, not user input, so this asserts.
  unsigned get(llvm::StringRef pass, llvm::StringRef knob) const;

  /// Read whatever a previous attachTo() stored. An absent attribute yields
  /// all-defaults, which is what makes this safe to call unconditionally.
  static OptKnobs fromModule(mlir::Operation *op);

  /// Store on the module, but only when something was actually overridden --
  /// an all-defaults compilation must not gain an attribute, so IR output stays
  /// byte-identical when the flag is unused.
  void attachTo(mlir::Operation *module) const;

  bool empty() const { return overrides.empty(); }

  /// The effective set (defaults merged with overrides) as a JSON object, for
  /// the .cir_opportunity banner. Always complete, never just the overrides:
  /// a reader months later should not have to know what the defaults were.
  std::string effectiveJSON() const;

private:
  llvm::StringMap<llvm::StringMap<unsigned>> overrides;
};

} // namespace cir

#endif // LLVM_CLANG_CIR_DIALECT_TRANSFORMS_OPTKNOBS_H
