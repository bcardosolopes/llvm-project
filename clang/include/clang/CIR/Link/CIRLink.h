//===- CIRLink.h - Merge several CIR modules into one ---------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The CIR link cir-link runs, for a program that links CIR in process. How it
// reports what the merge chose (--warn-odr-divergence, --odr-events, --odr,
// --odr-severity, --diagnostic-style, --diagnostic-path-prefix-map) are its own
// command-line options.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_LINK_CIRLINK_H
#define CLANG_CIR_LINK_CIRLINK_H

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/Support/LLVM.h"
#include "clang/CIR/LowerToLLVM.h"

#include "llvm/Support/MemoryBufferRef.h"

#include <optional>
#include <string>
#include <vector>

namespace mlir {
class DialectRegistry;
class MLIRContext;
} // namespace mlir

namespace cir {

/// One input to a link.
struct LinkInput {
  /// The input's file, or what diagnostics call it when `contents` is given.
  std::string name;
  /// The input's bytes, when they are not read from `name`: CIR, as text or
  /// bytecode, or an object file with a .cir section. They must outlive the
  /// link.
  std::optional<llvm::MemoryBufferRef> contents;
};

struct LinkOptions {
  /// Give internal linkage to every definition `keepSymbols` and the file
  /// `keepListFile` do not name (cir-link --internalize, --keep, --keep-list).
  bool internalize = false;
  std::vector<std::string> keepSymbols;
  std::string keepListFile;
  /// A file naming, one per line, the symbols the link's shared libraries
  /// define (--shared-library-symbols).
  std::string sharedLibrarySymbols;
  /// A file naming, one per line, the symbols the link exports by name
  /// (--exported-symbols). A linkonce global named there is not deferred to
  /// an owner.
  std::string exportedSymbols;
  /// How many inputs to prepare at once; 0 picks from the context's threads
  /// (-j). One makes the context single-threaded.
  unsigned jobs = 0;
  /// When the caller traces time, the granularity the link's threads trace
  /// with (-time-trace-granularity).
  unsigned timeTraceGranularity = 500;
  /// What diagnostics about the merged module name, and the path a merged
  /// module that does not verify is written next to, as
  /// `<outputName>.invalid.mlirbc`.
  std::string outputName = "-";
  /// Give each function an input built with debug information defines that
  /// input's own debug compile unit (cir::direct::buildDebugCompileUnit), as
  /// the attribute `cir.debug_compile_unit`. The merged module otherwise has
  /// one compile unit, its first input's.
  bool compileUnitPerInput = false;
  /// Where an input built without C++ exceptions and another built with them
  /// both define a hidden inline function, keep only the exception-enabled
  /// definition, under the function's own name, instead of keeping the other
  /// one apart as `<name>.cirlink.noexcept` (--merge-no-exceptions-inlines).
  bool mergeNoExceptionsInlines = false;
};

struct LinkResult {
  mlir::OwningOpRef<mlir::ModuleOp> module;
  /// Whether every input was bytecode.
  bool inputsWereBytecode = false;
  /// The inputs' optimization reports (`.cir_opportunity`), in input order,
  /// for the merged object to carry in their place.
  std::string inputReports;
};

/// Adds the dialects a link's inputs need: CIR, and the DLTI, LLVM and func
/// dialects CIRGen's output also uses.
void registerLinkDialects(mlir::DialectRegistry &registry);

/// Links `inputs`, in order, into one module in `context`, which must hold the
/// dialects `registry` registers; each input is parsed in a context of its own
/// built from `registry`. What goes wrong is reported on `context`.
mlir::FailureOr<LinkResult> linkModules(mlir::MLIRContext &context,
                                        const mlir::DialectRegistry &registry,
                                        llvm::ArrayRef<LinkInput> inputs,
                                        const LinkOptions &options);

/// --post-inline-passes: takes `merged` through the lowering's CIR
/// part with `inliner`, runs the pipeline, and returns the inliner options for
/// the conversion left. Without the option it returns `inliner` and changes
/// nothing.
mlir::FailureOr<InlinerOptions>
runLinkPostInlinePasses(mlir::ModuleOp merged, mlir::MLIRContext &context,
                        std::optional<llvm::StringRef> requestedTriple,
                        InlinerOptions inliner);

/// Whether --passes or --post-inline-passes asks the link for passes, whose
/// counters the merged object's optimization report then carries.
bool linkRunsPasses();

} // namespace cir

#endif // CLANG_CIR_LINK_CIRLINK_H
